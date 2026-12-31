/* SPDX-License-Identifier: GPL-3.0-or-later */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d10.h>

#include "core/os.h"
#include "platform/windows/card.h"

#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <stdio.h>
#include <stdlib.h>

#define RELEASE(p) \
    do \
    { \
        if (p) \
            IUnknown_Release((IUnknown *)(p)); \
        (p) = NULL; \
    } while (0)

/* Textures kept for the next frames: what the encoder holds on to, and a few. More of them are only there while
 * frames wait for it. FFmpeg's own pool would keep the most there ever were. */
#define KEEP 8

typedef struct pool pool;

typedef struct slot
{
    AVD3D11FrameDescriptor about; /* what FFmpeg expects behind a frame's buffer */
    ID3D11RenderTargetView *luma, *chroma;
    struct slot *next; /* idle */
} slot;

struct pool
{
    cb_mutex lock;
    slot *idle;
    int n_idle, all;
    bool keep_all, closed;
};

struct cb_card
{
    ID3D11Device *dev;
    ID3D10Multithread *threads;
    AVBufferRef *frames;
    int w, h;
    pool *pool; /* outlives this while frames are in use */
};

static void slot_free(slot *s)
{
    if (!s)
        return;
    RELEASE(s->luma);
    RELEASE(s->chroma);
    RELEASE(s->about.texture);
    free(s);
}

static void pool_free(pool *p)
{
    cb_mutex_destroy(&p->lock);
    free(p);
}

/* No frame refers to it any more. */
static void give_back(void *opaque, uint8_t *data)
{
    slot *s = (slot *)data;
    pool *p = opaque;
    cb_lock(&p->lock);
    bool keep = !p->closed && (p->keep_all || p->n_idle < KEEP);
    if (keep)
    {
        s->next = p->idle;
        p->idle = s;
        p->n_idle++;
    }
    else
        p->all--;
    bool last = p->closed && !p->all;
    cb_unlock(&p->lock);
    if (!keep)
        slot_free(s);
    if (last)
        pool_free(p);
}

/* No more frames come from it. */
static void pool_close(pool *p)
{
    cb_lock(&p->lock);
    p->closed = true;
    slot *idle = p->idle;
    p->idle = NULL;
    p->all -= p->n_idle;
    p->n_idle = 0;
    bool last = !p->all;
    cb_unlock(&p->lock);
    while (idle)
    {
        slot *next = idle->next;
        slot_free(idle);
        idle = next;
    }
    if (last)
        pool_free(p);
}

/* Neither a frame nor an encoder knows it any more. */
static void frames_gone(AVHWFramesContext *f)
{
    pool_close(f->user_opaque);
}

static slot *slot_new(cb_card *c, HRESULT *r)
{
    slot *s = calloc(1, sizeof *s);
    if (!s)
        return *r = E_OUTOFMEMORY, NULL;
    D3D11_TEXTURE2D_DESC d = { .Width = (UINT)c->w, .Height = (UINT)c->h, .MipLevels = 1, .ArraySize = 1, .Format = DXGI_FORMAT_NV12, .SampleDesc = { 1, 0 }, .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET };
    D3D11_RENDER_TARGET_VIEW_DESC v = { .Format = DXGI_FORMAT_R8_UNORM, .ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D };
    *r = ID3D11Device_CreateTexture2D(c->dev, &d, NULL, &s->about.texture);
    if (SUCCEEDED(*r)) /* the format says which part is meant */
        *r = ID3D11Device_CreateRenderTargetView(c->dev, (ID3D11Resource *)s->about.texture, &v, &s->luma);
    v.Format = DXGI_FORMAT_R8G8_UNORM;
    if (SUCCEEDED(*r))
        *r = ID3D11Device_CreateRenderTargetView(c->dev, (ID3D11Resource *)s->about.texture, &v, &s->chroma);
    if (SUCCEEDED(*r))
        return s;
    slot_free(s);
    return NULL;
}

int cb_card_frame(cb_card *c, AVFrame **out, ID3D11RenderTargetView **luma, ID3D11RenderTargetView **chroma)
{
    pool *p = c->pool;
    slot *s = NULL;
    cb_lock(&p->lock);
    if ((s = p->idle))
    {
        p->idle = s->next;
        p->n_idle--;
    }
    else
        p->all++;
    cb_unlock(&p->lock);
    HRESULT r = S_OK;
    if (!s && !(s = slot_new(c, &r)))
    {
        cb_lock(&p->lock);
        p->all--;
        cb_unlock(&p->lock);
        LOGN("no texture for a frame: error 0x%08lx", r);
        return AVERROR(ENOMEM);
    }
    AVFrame *f = *out = av_frame_alloc();
    AVBufferRef *b = f ? av_buffer_create((uint8_t *)s, sizeof *s, give_back, p, 0) : NULL;
    if (!b)
    {
        give_back(p, (uint8_t *)s);
        av_frame_free(out);
        return AVERROR(ENOMEM);
    }
    f->buf[0] = b;
    f->data[0] = (uint8_t *)s->about.texture;
    f->data[1] = NULL; /* its place in an array of textures */
    f->format = AV_PIX_FMT_D3D11;
    f->width = c->w;
    f->height = c->h;
    f->colorspace = AVCOL_SPC_BT709;
    f->color_range = AVCOL_RANGE_MPEG;
    if (!(f->hw_frames_ctx = av_buffer_ref(c->frames)))
    {
        av_frame_free(out);
        return AVERROR(ENOMEM);
    }
    *luma = s->luma;
    *chroma = s->chroma;
    return 0;
}

static int describe(cb_card *c)
{
    AVBufferRef *dev = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
    if (!dev)
        return AVERROR(ENOMEM);
    AVD3D11VADeviceContext *d = ((AVHWDeviceContext *)dev->data)->hwctx;
    d->device = c->dev;
    ID3D11Device_AddRef(c->dev);
    int r = av_hwdevice_ctx_init(dev);
    if (r >= 0 && !(c->frames = av_hwframe_ctx_alloc(dev)))
        r = AVERROR(ENOMEM);
    av_buffer_unref(&dev);
    if (r < 0)
        return r;
    AVHWFramesContext *f = (AVHWFramesContext *)c->frames->data;
    f->format = AV_PIX_FMT_D3D11;
    f->sw_format = AV_PIX_FMT_NV12;
    f->width = c->w;
    f->height = c->h;
    if (c->pool->keep_all)
    {
        f->user_opaque = c->pool;
        f->free = frames_gone;
    }
    return av_hwframe_ctx_init(c->frames);
}

cb_card *cb_card_open(ID3D11Device *dev, int w, int h, bool keep_all, char *err, size_t errn)
{
    cb_card *c = calloc(1, sizeof *c);
    pool *p = calloc(1, sizeof *p);
    if (!c || !p)
    {
        free(c);
        free(p);
        snprintf(err, errn, "out of memory");
        return NULL;
    }
    cb_mutex_init(&p->lock);
    p->keep_all = keep_all;
    c->pool = p;
    c->dev = dev;
    ID3D11Device_AddRef(dev);
    c->w = w;
    c->h = h;

    UINT can = 0;
    HRESULT r = ID3D11Device_CheckFormatSupport(dev, DXGI_FORMAT_NV12, &can);
    int e = 0;
    AVFrame *f = NULL;
    ID3D11RenderTargetView *y, *uv;
    if (w < 2 || h < 2 || w & 1 || h & 1)
        snprintf(err, errn, "%dx%d is an odd size", w, h);
    else if (FAILED(r) || !(can & D3D11_FORMAT_SUPPORT_RENDER_TARGET))
        snprintf(err, errn, "this card cannot draw NV12 (0x%08lx, %x)", r, can);
    else if (FAILED(r = ID3D11Device_QueryInterface(dev, &IID_ID3D10Multithread, (void **)&c->threads)))
        snprintf(err, errn, "only one thread may use this card (0x%08lx)", r);
    else if ((e = describe(c)) < 0)
        snprintf(err, errn, "FFmpeg does not take this device: %s", av_err2str(e));
    else if (ID3D10Multithread_SetMultithreadProtected(c->threads, TRUE), cb_card_frame(c, &f, &y, &uv) < 0)
        snprintf(err, errn, "no NV12 texture can be made");
    else
    {
        av_frame_free(&f);
        return c;
    }
    cb_card_close(&c);
    return NULL;
}

void cb_card_close(cb_card **pc)
{
    cb_card *c = *pc;
    if (!c)
        return;
    if (!c->pool->keep_all || !c->frames)
        pool_close(c->pool);
    av_buffer_unref(&c->frames); /* else with the last one who has this */
    RELEASE(c->threads);
    RELEASE(c->dev);
    free(c);
    *pc = NULL;
}

bool cb_card_fits(const cb_card *c, int w, int h)
{
    return c->w == w && c->h == h;
}

void cb_card_lock(cb_card *c)
{
    ID3D10Multithread_Enter(c->threads);
}

void cb_card_unlock(cb_card *c)
{
    ID3D10Multithread_Leave(c->threads);
}

void cb_card_count(cb_card *c, int *all, int *idle)
{
    cb_lock(&c->pool->lock);
    *all = c->pool->all;
    *idle = c->pool->n_idle;
    cb_unlock(&c->pool->lock);
}
