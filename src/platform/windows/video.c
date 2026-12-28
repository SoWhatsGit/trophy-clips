/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Records the primary monitor with Desktop Duplication: no border around the
 * screen, no question to the user, and it works with full-screen games. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>

#include "core/os.h"
#include "platform/windows/internal.h"

#include <libavutil/frame.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RELEASE(p) \
    do \
    { \
        if (p) \
            IUnknown_Release((IUnknown *)(p)); \
        (p) = NULL; \
    } while (0)
#define RETRY_MS 200

struct cb_win_video
{
    const cb_config *cfg;
    cb_recorder *rec;
    cb_thread thread;
    HANDLE started, timer;
    atomic_bool stop;
    bool ok;
    char err[256];
    AVFrame *frame;
    int64_t due; /* do not take another picture before this */

    ID3D11Device *dev;
    ID3D11DeviceContext *ctx;
    IDXGIOutputDuplication *dup;
    ID3D11Texture2D *copy; /* readable by the CPU */
    int w, h;              /* of the copy; the screen may be rotated against it */
    DXGI_MODE_ROTATION rotation;
    bool have_picture;
    uint8_t *turned; /* upright picture, if the screen is rotated */
    size_t turned_size;

    cb_cursor cursor;
    uint8_t *shape, *under;
    UINT shape_size;
    size_t under_size;
    int cx, cy;
    bool cursor_on;

    /* without Desktop Duplication */
    HDC screen, mem;
    HBITMAP bitmap;
    HGDIOBJ old;
    uint8_t *bits;
};

/* Sleep() is as coarse as 16 ms. */
static void sleep_until(cb_win_video *v, int64_t t)
{
    int64_t left = t - cb_now_ns();
    if (left <= 0)
        return;
    LARGE_INTEGER rel = { .QuadPart = -(left / 100) };
    if (v->timer && SetWaitableTimer(v->timer, &rel, 0, NULL, NULL, FALSE))
        WaitForSingleObject(v->timer, 1000);
    else
        cb_sleep_ms((int)(left / 1000000));
}

static void deliver(cb_win_video *v, uint8_t *px, int stride, int w, int h, int64_t ts)
{
    AVFrame *f = v->frame;
    f->width = w;
    f->height = h;
    f->format = AV_PIX_FMT_BGR0;
    f->colorspace = AVCOL_SPC_RGB;
    f->color_range = AVCOL_RANGE_JPEG;
    f->data[0] = px;
    f->linesize[0] = stride;
    cb_recorder_video(v->rec, f, ts);
    f->data[0] = NULL;
}

/* ---- Desktop Duplication ---- */

static void dup_close(cb_win_video *v)
{
    RELEASE(v->dup);
    RELEASE(v->copy);
    RELEASE(v->ctx);
    RELEASE(v->dev);
    v->have_picture = false;
}

/* The adapter and output showing the primary monitor, whose corner is 0, 0. */
static HRESULT find_primary(IDXGIAdapter1 **adapter, IDXGIOutput1 **output)
{
    IDXGIFactory1 *fac;
    HRESULT r = CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&fac);
    if (FAILED(r))
        return r;
    r = DXGI_ERROR_NOT_FOUND;
    IDXGIAdapter1 *a;
    for (UINT i = 0; FAILED(r) && IDXGIFactory1_EnumAdapters1(fac, i, &a) == S_OK; i++)
    {
        IDXGIOutput *o;
        for (UINT k = 0; FAILED(r) && IDXGIAdapter1_EnumOutputs(a, k, &o) == S_OK; k++)
        {
            DXGI_OUTPUT_DESC d;
            if (SUCCEEDED(IDXGIOutput_GetDesc(o, &d)) && d.AttachedToDesktop &&
                !d.DesktopCoordinates.left && !d.DesktopCoordinates.top)
                r = IDXGIOutput_QueryInterface(o, &IID_IDXGIOutput1, (void **)output);
            RELEASE(o);
        }
        if (SUCCEEDED(r))
            *adapter = a;
        else
            RELEASE(a);
    }
    RELEASE(fac);
    return r;
}

static HRESULT dup_open(cb_win_video *v)
{
    IDXGIAdapter1 *adapter = NULL;
    IDXGIOutput1 *output = NULL;
    HRESULT r = find_primary(&adapter, &output);
    /* It must be the GPU that drives the monitor, not merely the fastest. */
    if (SUCCEEDED(r))
        r = D3D11CreateDevice((IDXGIAdapter *)adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, NULL, 0,
                              D3D11_SDK_VERSION, &v->dev, NULL, &v->ctx);
    if (SUCCEEDED(r))
        r = IDXGIOutput1_DuplicateOutput(output, (IUnknown *)v->dev, &v->dup);
    if (SUCCEEDED(r))
    {
        DXGI_OUTDUPL_DESC d;
        IDXGIOutputDuplication_GetDesc(v->dup, &d);
        v->rotation = d.Rotation;
    }
    RELEASE(output);
    RELEASE(adapter);
    if (FAILED(r))
        dup_close(v);
    return r;
}

static HRESULT keep_picture(cb_win_video *v, IDXGIResource *res)
{
    ID3D11Texture2D *tex;
    HRESULT r = IDXGIResource_QueryInterface(res, &IID_ID3D11Texture2D, (void **)&tex);
    if (FAILED(r))
        return r;
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc(tex, &d);
    if (!v->copy)
    {
        if (d.Format != DXGI_FORMAT_B8G8R8A8_UNORM)
        {
            LOGE("unexpected screen format %d", d.Format);
            r = E_NOTIMPL;
        }
        else
        {
            d.MipLevels = d.ArraySize = 1;
            d.SampleDesc = (DXGI_SAMPLE_DESC){ 1, 0 };
            d.Usage = D3D11_USAGE_STAGING;
            d.BindFlags = d.MiscFlags = 0;
            d.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
            r = ID3D11Device_CreateTexture2D(v->dev, &d, NULL, &v->copy);
            v->w = (int)d.Width;
            v->h = (int)d.Height;
        }
    }
    if (SUCCEEDED(r))
    {
        ID3D11DeviceContext_CopyResource(v->ctx, (ID3D11Resource *)v->copy, (ID3D11Resource *)tex);
        v->have_picture = true;
    }
    RELEASE(tex);
    return r;
}

static void update_cursor(cb_win_video *v, const DXGI_OUTDUPL_FRAME_INFO *info)
{
    if (info->LastMouseUpdateTime.QuadPart)
    {
        v->cursor_on = info->PointerPosition.Visible;
        v->cx = info->PointerPosition.Position.x;
        v->cy = info->PointerPosition.Position.y;
    }
    if (!info->PointerShapeBufferSize)
        return;
    if (info->PointerShapeBufferSize > v->shape_size)
    {
        uint8_t *p = realloc(v->shape, info->PointerShapeBufferSize);
        if (!p)
            return;
        v->shape = p;
        v->shape_size = info->PointerShapeBufferSize;
    }
    DXGI_OUTDUPL_POINTER_SHAPE_INFO s;
    UINT got;
    v->cursor.data = NULL;
    if (FAILED(IDXGIOutputDuplication_GetFramePointerShape(v->dup, v->shape_size, v->shape, &got,
                                                           &s)))
        return;
    int h = (int)s.Height;
    if (s.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME)
        h /= 2; /* two masks */
    size_t need = (size_t)s.Width * h * 4;
    if (need > v->under_size)
    {
        uint8_t *p = realloc(v->under, need);
        if (!p)
            return;
        v->under = p;
        v->under_size = need;
    }
    v->cursor = (cb_cursor){ (int)s.Type, (int)s.Width, h, (int)s.Pitch, v->shape };
}

/* Monitors on their side: the picture arrives as the panel scans it out. */
static uint8_t *turn(cb_win_video *v, const uint8_t *px, int stride, int *w, int *h)
{
    bool swap = v->rotation != DXGI_MODE_ROTATION_ROTATE180;
    int dw = swap ? v->h : v->w, dh = swap ? v->w : v->h;
    size_t need = (size_t)dw * dh * 4;
    if (need > v->turned_size)
    {
        uint8_t *p = realloc(v->turned, need);
        if (!p)
            return NULL;
        v->turned = p;
        v->turned_size = need;
    }
    uint32_t *d = (uint32_t *)v->turned;
    for (int y = 0; y < v->h; y++)
    {
        const uint32_t *s = (const uint32_t *)(px + (size_t)y * stride);
        for (int x = 0; x < v->w; x++)
        {
            int tx = v->w - 1 - x, ty = v->h - 1 - y; /* 180 degrees */
            if (v->rotation == DXGI_MODE_ROTATION_ROTATE90)
                tx = v->h - 1 - y, ty = x;
            else if (v->rotation == DXGI_MODE_ROTATION_ROTATE270)
                tx = y, ty = v->w - 1 - x;
            d[(size_t)ty * dw + tx] = s[x];
        }
    }
    *w = dw;
    *h = dh;
    return v->turned;
}

static HRESULT send_picture(cb_win_video *v, int64_t ts)
{
    D3D11_MAPPED_SUBRESOURCE m;
    HRESULT r = ID3D11DeviceContext_Map(v->ctx, (ID3D11Resource *)v->copy, 0, D3D11_MAP_READ_WRITE,
                                        0, &m);
    if (FAILED(r))
        return r;
    uint8_t *px = m.pData;
    int stride = (int)m.RowPitch, w = v->w, h = v->h;
    bool turned = v->rotation > DXGI_MODE_ROTATION_IDENTITY;
    if (turned)
    {
        px = turn(v, px, stride, &w, &h);
        stride = w * 4;
    }
    if (px)
    {
        bool draw = v->cfg->cursor && v->cursor_on && v->cursor.data;
        if (draw)
            cb_cursor_draw(&v->cursor, px, stride, w, h, v->cx, v->cy, v->under);
        deliver(v, px, stride, w, h, ts);
        if (draw && !turned) /* the picture may be needed again */
            cb_cursor_undraw(&v->cursor, px, stride, w, h, v->cx, v->cy, v->under);
    }
    ID3D11DeviceContext_Unmap(v->ctx, (ID3D11Resource *)v->copy, 0);
    return S_OK;
}

static HRESULT dup_next(cb_win_video *v)
{
    DXGI_OUTDUPL_FRAME_INFO info;
    IDXGIResource *res = NULL;
    HRESULT r = IDXGIOutputDuplication_AcquireNextFrame(v->dup, 100, &info, &res);
    if (r == DXGI_ERROR_WAIT_TIMEOUT)
        return S_OK; /* nothing moved */
    if (FAILED(r))
        return r;
    int64_t now = cb_now_ns(), ts = now;
    bool drawn = info.LastPresentTime.QuadPart != 0;
    update_cursor(v, &info);
    if (drawn || !v->have_picture)
        r = keep_picture(v, res);
    RELEASE(res);
    IDXGIOutputDuplication_ReleaseFrame(v->dup);
    if (FAILED(r))
        return r;
    if (!drawn && !(v->cfg->cursor && info.LastMouseUpdateTime.QuadPart))
        return S_OK;

    LARGE_INTEGER freq;
    int64_t at = drawn ? info.LastPresentTime.QuadPart : info.LastMouseUpdateTime.QuadPart;
    QueryPerformanceFrequency(&freq);
    at = at / freq.QuadPart * CB_NS + at % freq.QuadPart * CB_NS / freq.QuadPart;
    if (at > now - CB_NS && at <= now)
        ts = at;
    /* Less than a whole frame, so as not to miss the next one by a hair. */
    v->due = ts + CB_NS * 3 / 4 / v->cfg->fps;
    return send_picture(v, ts);
}

/* ---- GDI: slow, but works in remote sessions and virtual machines ---- */

static void gdi_close(cb_win_video *v)
{
    if (v->mem)
    {
        if (v->old)
            SelectObject(v->mem, v->old);
        DeleteDC(v->mem);
    }
    if (v->bitmap)
        DeleteObject(v->bitmap);
    if (v->screen)
        ReleaseDC(NULL, v->screen);
    v->mem = NULL;
    v->bitmap = NULL;
    v->old = NULL;
    v->screen = NULL;
}

static bool gdi_open(cb_win_video *v)
{
    v->w = GetSystemMetrics(SM_CXSCREEN);
    v->h = GetSystemMetrics(SM_CYSCREEN);
    BITMAPINFO bi = { .bmiHeader = { sizeof bi.bmiHeader, v->w, -v->h, 1, 32, BI_RGB } };
    v->screen = GetDC(NULL);
    v->mem = v->screen ? CreateCompatibleDC(v->screen) : NULL;
    v->bitmap = v->mem ? CreateDIBSection(v->mem, &bi, DIB_RGB_COLORS, (void **)&v->bits, NULL, 0)
                       : NULL;
    if (!v->bitmap)
    {
        gdi_close(v);
        return false;
    }
    v->old = SelectObject(v->mem, v->bitmap);
    return true;
}

static bool gdi_next(cb_win_video *v)
{
    if (v->w != GetSystemMetrics(SM_CXSCREEN) || v->h != GetSystemMetrics(SM_CYSCREEN))
    {
        gdi_close(v);
        if (!gdi_open(v))
            return false;
    }
    int64_t ts = cb_now_ns();
    v->due = FFMAX(v->due + CB_NS / v->cfg->fps, ts - CB_NS / v->cfg->fps);
    if (!BitBlt(v->mem, 0, 0, v->w, v->h, v->screen, 0, 0, SRCCOPY | CAPTUREBLT))
        return true; /* the lock screen is up */
    CURSORINFO ci = { .cbSize = sizeof ci };
    ICONINFO ii;
    if (v->cfg->cursor && GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING) &&
        GetIconInfo(ci.hCursor, &ii))
    {
        DrawIconEx(v->mem, ci.ptScreenPos.x - (int)ii.xHotspot,
                   ci.ptScreenPos.y - (int)ii.yHotspot, ci.hCursor, 0, 0, 0, NULL, DI_NORMAL);
        DeleteObject(ii.hbmMask);
        if (ii.hbmColor)
            DeleteObject(ii.hbmColor);
    }
    GdiFlush();
    deliver(v, v->bits, v->w * 4, v->w, v->h, ts);
    return true;
}

/* ---- */

/* Worth waiting out: another mode is being set, the lock screen or a UAC
 * prompt is showing, or the graphics driver restarted. */
static bool transient(HRESULT r)
{
    return r == DXGI_ERROR_ACCESS_LOST || r == E_ACCESSDENIED || r == DXGI_ERROR_SESSION_DISCONNECTED ||
           r == DXGI_ERROR_MODE_CHANGE_IN_PROGRESS || r == DXGI_ERROR_DEVICE_REMOVED ||
           r == DXGI_ERROR_DEVICE_RESET || r == DXGI_ERROR_NOT_FOUND || r == DXGI_ERROR_INVALID_CALL;
}

static void *video_thread(void *arg)
{
    cb_win_video *v = arg;
    cb_thread_urgent();
    HRESULT r = dup_open(v);
    bool gdi = FAILED(r) && !transient(r);
    v->ok = !gdi || gdi_open(v);
    if (!v->ok)
        snprintf(v->err, sizeof v->err, "cannot capture the screen (error 0x%08lx)", r);
    else if (gdi)
        LOGW("fast screen capture is not available here (error 0x%08lx); using a slow way", r);
    bool ok = v->ok;
    SetEvent(v->started); /* from here on, err belongs to the other thread */

    while (ok && !v->stop)
    {
        sleep_until(v, v->due);
        if (gdi)
        {
            if (!(ok = gdi_next(v)))
                cb_recorder_fail(v->rec, "screen capture ended");
            continue;
        }
        r = v->dup ? dup_next(v) : dup_open(v);
        if (SUCCEEDED(r))
            continue;
        LOGD("screen capture interrupted: 0x%08lx", r);
        dup_close(v);
        if (transient(r))
        {
            cb_sleep_ms(RETRY_MS);
        }
        else
        {
            char msg[80];
            snprintf(msg, sizeof msg, "screen capture failed (error 0x%08lx)", r);
            cb_recorder_fail(v->rec, msg);
            ok = false;
        }
    }
    dup_close(v);
    gdi_close(v);
    return NULL;
}

cb_win_video *cb_win_video_start(const cb_config *cfg, cb_recorder *rec, char *err, size_t errn)
{
    cb_win_video *v = calloc(1, sizeof *v);
    if (!v)
        return NULL;
    v->cfg = cfg;
    v->rec = rec;
    v->frame = av_frame_alloc();
    v->started = CreateEventW(NULL, TRUE, FALSE, NULL);
    v->timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                      TIMER_ALL_ACCESS);
    if (!v->frame || !v->started || cb_thread_start(&v->thread, video_thread, v, "screen"))
    {
        snprintf(err, errn, "out of memory");
        av_frame_free(&v->frame);
        if (v->started)
            CloseHandle(v->started);
        free(v);
        return NULL;
    }
    WaitForSingleObject(v->started, INFINITE);
    if (!v->ok)
    {
        snprintf(err, errn, "%s", v->err);
        cb_win_video_stop(&v);
    }
    return v;
}

void cb_win_video_stop(cb_win_video **pv)
{
    cb_win_video *v = *pv;
    if (!v)
        return;
    v->stop = true;
    cb_thread_join(v->thread);
    CloseHandle(v->started);
    if (v->timer)
        CloseHandle(v->timer);
    av_frame_free(&v->frame);
    free(v->turned);
    free(v->shape);
    free(v->under);
    free(v);
    *pv = NULL;
}
