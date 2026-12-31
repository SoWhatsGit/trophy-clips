/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What the GPU makes of the screen on Windows, against the same worked out here. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "core/os.h"
#include "core/recorder.h"
#include "platform/windows/card.h"
#include "platform/windows/picture.h"

#include <libavutil/hwcontext.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static ID3D11Device *dev;
static int failed;
static bool on_card; /* can draw NV12 textures */

static ID3D11Texture2D *texture(int w, int h, DXGI_FORMAT format, const void *px, int stride)
{
    D3D11_TEXTURE2D_DESC d = { .Width = (UINT)w, .Height = (UINT)h, .MipLevels = 1, .ArraySize = 1, .Format = format, .SampleDesc = { 1, 0 }, .BindFlags = D3D11_BIND_SHADER_RESOURCE };
    D3D11_SUBRESOURCE_DATA s = { .pSysMem = px, .SysMemPitch = (UINT)stride };
    ID3D11Texture2D *t = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, &s, &t)))
        exit((puts("no texture"), 1));
    return t;
}

static double luma(const double *c)
{
    return .2126 * c[0] + .7152 * c[1] + .0722 * c[2];
}

static int within(int v, int n)
{
    return v < 0 ? 0 : v < n ? v
                             : n - 1;
}

/* Whether a frame that stays on the card is the same as px, the one for the memory. */
static bool same_on_card(cb_picture *p, bool cursor, int cx, int cy, const uint8_t *px, int stride, int w, int h)
{
    char err[200];
    AVFrame *f = NULL, *got = av_frame_alloc();
    ID3D11RenderTargetView *y, *uv;
    cb_card *c = cb_card_open(dev, w, h, false, err, sizeof err);
    if (!c)
        return printf("  on the card: %s\n", err), false;
    int e = cb_card_frame(c, &f, &y, &uv);
    if (e >= 0)
    {
        cb_card_lock(c);
        cb_picture_draw(p, cursor, cx, cy, y, uv);
        cb_card_unlock(c);
    }
    cb_card_close(&c); /* the frame has to stay valid */
    if (e >= 0)
        e = av_hwframe_transfer_data(got, f, 0);
    bool same = e >= 0 && got->format == AV_PIX_FMT_NV12 && got->width == w && got->height == h;
    int most = 0, others = 0;
    for (int i = 0; same && i < h + h / 2; i++)
    {
        const uint8_t *row = i < h ? got->data[0] + (size_t)i * got->linesize[0] : got->data[1] + (size_t)(i - h) * got->linesize[1];
        for (int x = 0; x < w; x++)
        {
            int off = abs(row[x] - px[(size_t)i * stride + x]);
            most = off > most ? off : most;
            others += off > 0;
        }
    }
    /* A graphics card may round halves up in one kind of texture and down in another. */
    if (most > 1 || others > w * h / 100)
    {
        printf("  on the card: %d values are others, by up to %d\n", others, most);
        same = false;
    }
    av_frame_free(&f);
    av_frame_free(&got);
    return same;
}

/* rgb: the upright picture as it should be, 3 bytes a pixel */
static void compare(const char *what, cb_picture *p, bool cursor, int cx, int cy, const uint8_t *rgb, int w,
                    int h)
{
    uint8_t *px;
    int stride, gw, gh;
    HRESULT r = cb_picture_fetch(p, cursor, cx, cy, &px, &stride, &gw, &gh);
    if (FAILED(r) || gw != w || gh != h)
    {
        printf("%s: error 0x%08lx, %dx%d  FAILED\n", what, r, gw, gh);
        failed++;
        return;
    }
    double worst = 0, colour = 0;
    for (int y = 0; y < h; y++)
    {
        for (int x = 0; x < w; x++)
        {
            const uint8_t *s = rgb + ((size_t)y * w + x) * 3;
            double c[3] = { s[0] / 255., s[1] / 255., s[2] / 255. };
            worst = fmax(worst, fabs(px[(size_t)y * stride + x] - (16 + 219 * luma(c))));
            if (x & 1 || y & 1)
                continue;
            double m[3] = { 0 };
            for (int j = 0; j < 2; j++)
                for (int i = -1; i < 2; i++)
                    for (int k = 0; k < 3; k++)
                        m[k] += rgb[((size_t)within(y + j, h) * w + within(x + i, w)) * 3 + k] * (i ? 1 : 2) / (8 * 255.);
            const uint8_t *uv = px + (size_t)stride * (h + y / 2) + x;
            colour = fmax(colour, fabs(uv[0] - (128 + 224 * (m[2] - luma(m)) / 1.8556)));
            colour = fmax(colour, fabs(uv[1] - (128 + 224 * (m[0] - luma(m)) / 1.5748)));
        }
    }
    /* px goes with the next one that is drawn */
    uint8_t *kept = malloc((size_t)stride * (h + h / 2));
    memcpy(kept, px, (size_t)stride * (h + h / 2));
    cb_picture_done(p);
    /* the card rounds twice where it blends the cursor */
    bool bad = worst > (strstr(what, "type 2") ? 1.3 : .65) || colour > 1.6;
    printf("%s, %dx%d: brightness off by at most %.2f of 255, colour by %.2f%s\n", what, w, h, worst, colour, bad ? "  FAILED" : "");
    if (on_card && !(w & 1 || h & 1) && !same_on_card(p, cursor, cx, cy, kept, stride, w, h))
        bad = puts("  on the card  FAILED") >= 0;
    free(kept);
    failed += bad;
}

static void check(int w, int h, int rotation)
{
    static const char *const names[] = { "", "upright", "90 degrees", "180 degrees", "270 degrees" };
    uint8_t *bgr = malloc((size_t)w * h * 4), *rgb = malloc((size_t)w * h * 3);
    int uw = rotation & 1 ? w : h, uh = rotation & 1 ? h : w;
    for (int i = 0; i < w * h * 4; i++)
        bgr[i] = (uint8_t)(rand() >> 5);
    for (int y = 0; y < h; y++)
    {
        for (int x = 0; x < w; x++)
        {
            int tx = x, ty = y;
            if (rotation == 2)
                tx = h - 1 - y, ty = x;
            else if (rotation == 3)
                tx = w - 1 - x, ty = h - 1 - y;
            else if (rotation == 4)
                tx = y, ty = w - 1 - x;
            for (int k = 0; k < 3; k++)
                rgb[((size_t)ty * uw + tx) * 3 + k] = bgr[((size_t)y * w + x) * 4 + 2 - k];
        }
    }
    ID3D11Texture2D *t = texture(w, h, DXGI_FORMAT_B8G8R8A8_UNORM, bgr, w * 4);
    cb_picture *p;
    HRESULT r = cb_picture_open(&p, dev, w, h, (DXGI_MODE_ROTATION)rotation, 0, 0);
    if (FAILED(r) || FAILED(r = cb_picture_take(p, t)))
        exit((printf("cannot start: 0x%08lx\n", r), 1));
    compare(names[rotation], p, false, 0, 0, rgb, uw, uh);

    /* each kind of cursor, in the middle and over the corners */
    enum
    {
        CW = 32,
        CH = 24
    };
    static uint8_t shape[CW * CH * 4], mask[CW / 8 * CH * 2];
    uint8_t *with = malloc((size_t)w * h * 3);
    for (int type = 1; type <= 4 && rotation < 3; type *= 2)
    {
        for (int i = 0; i < CW * CH * 4; i++)
            shape[i] = (uint8_t)(rand() >> 5);
        for (int i = 3; i < CW * CH * 4 && type == 4; i += 4)
            shape[i] = shape[i] & 1 ? 255 : 0;
        for (size_t i = 0; i < sizeof mask; i++)
            mask[i] = (uint8_t)(rand() >> 5);
        bool mono = type == 1;
        DXGI_OUTDUPL_POINTER_SHAPE_INFO info = { .Type = (UINT)type, .Width = CW, .Height = mono ? CH * 2 : CH, .Pitch = mono ? CW / 8 : CW * 4 };
        if (FAILED(cb_picture_shape(p, &info, mono ? mask : shape)))
            failed++;
        const int at[3][2] = { { 7, 5 }, { -9, -3 }, { uw - 11, uh - 7 } };
        for (int n = 0; n < 3; n++)
        {
            memcpy(with, rgb, (size_t)w * h * 3);
            for (int y = 0; y < CH; y++)
            {
                for (int x = 0; x < CW; x++)
                {
                    int sx = at[n][0] + x, sy = at[n][1] + y;
                    if (sx < 0 || sy < 0 || sx >= uw || sy >= uh)
                        continue;
                    const uint8_t *s = shape + (y * CW + x) * 4;
                    int bit = 0x80 >> (x & 7), i = y * (CW / 8) + x / 8;
                    for (int k = 0; k < 3; k++)
                    {
                        uint8_t *d = with + ((size_t)sy * uw + sx) * 3 + k, c = s[2 - k];
                        if (mono)
                            *d = (uint8_t)((mask[i] & bit ? *d : 0) ^ (mask[i + CW / 8 * CH] & bit ? 255 : 0));
                        else if (type == 4)
                            *d = s[3] ? *d ^ c : c;
                        else
                            *d = (uint8_t)((c * s[3] + *d * (255 - s[3]) + 127) / 255);
                    }
                }
            }
            char what[40];
            snprintf(what, sizeof what, "  cursor of type %d, place %d", type, n);
            compare(what, p, true, at[n][0], at[n][1], with, uw, uh);
        }
        compare("  and gone again", p, false, 0, 0, rgb, uw, uh);
    }
    free(with);
    free(bgr);
    free(rgb);
    cb_picture_free(&p);
    ID3D11Texture2D_Release(t);
}

static uint16_t half(float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    return f < 6.2e-5f ? 0 : (uint16_t)(((u >> 23) - 112) << 10 | (u >> 13 & 0x3ff));
}

/* Y, U and V of light in scRGB on a screen with white at 240 and at most 1000 cd/m2 */
static void through_hdr(const double *light, double *yuv)
{
    uint16_t in[64][4];
    for (int i = 0; i < 64; i++)
        for (int k = 0; k < 4; k++)
            in[i][k] = half(k < 3 ? (float)light[k] : 1);
    ID3D11Texture2D *t = texture(8, 8, DXGI_FORMAT_R16G16B16A16_FLOAT, in, 64);
    cb_picture *p;
    uint8_t *px;
    int stride, w, h;
    if (FAILED(cb_picture_open(&p, dev, 8, 8, DXGI_MODE_ROTATION_IDENTITY, 240, 1000)) ||
        FAILED(cb_picture_take(p, t)) || FAILED(cb_picture_fetch(p, false, 0, 0, &px, &stride, &w, &h)))
        exit((puts("HDR does not work"), 1));
    yuv[0] = px[3 * stride + 3];
    yuv[1] = px[9 * stride + 2];
    yuv[2] = px[9 * stride + 3];
    cb_picture_done(p);
    cb_picture_free(&p);
    ID3D11Texture2D_Release(t);
}

static void check_hdr(void)
{
    static const double colours[][3] = { { 0, 0, 0 }, { .2, .2, .2 }, { .5, .5, .5 }, { .85, .85, .85 }, { .8, .1, .1 }, { .1, .7, .2 }, { .2, .3, .8 }, { .8, .6, .4 } };
    double got[3], l[3], worst = 0, last = 0;
    for (size_t i = 0; i < sizeof colours / sizeof *colours; i++)
    {
        const double *c = colours[i];
        for (int k = 0; k < 3; k++)
            l[k] = (c[k] <= .04045 ? c[k] / 12.92 : pow((c[k] + .055) / 1.055, 2.4)) * 240 / 80;
        through_hdr(l, got);
        worst = fmax(worst, fabs(got[0] - (16 + 219 * luma(c))));
        worst = fmax(worst, fabs(got[1] - (128 + 224 * (c[2] - luma(c)) / 1.8556)));
        worst = fmax(worst, fabs(got[2] - (128 + 224 * (c[0] - luma(c)) / 1.5748)));
    }
    printf("HDR, normal colours: off by at most %.2f of 255%s\nHDR, brightness:", worst, worst > 2 ? "  FAILED" : "");
    failed += worst > 2;
    static const double nits[] = { 100, 170, 240, 350, 500, 700, 1000 };
    for (int i = 0; i < 7; i++)
    {
        l[0] = l[1] = l[2] = nits[i] / 80;
        through_hdr(l, got);
        bool bad = got[0] <= last || fabs(got[1] - 128) > 1 || fabs(got[2] - 128) > 1 || (i == 2 && (got[0] < 215 || got[0] > 230)) || (i == 6 && got[0] < 234);
        printf(" %.0f cd/m2 -> %.0f%s", nits[i], got[0], bad ? "  FAILED" : "");
        failed += bad;
        last = got[0];
    }
    puts("");
}

static ULONG users(ID3D11Texture2D *t)
{
    ID3D11Texture2D_AddRef(t);
    return ID3D11Texture2D_Release(t);
}

/* For NVENC every texture has to stay as long as the encoder, which holds on to the frames' context. */
static void check_keep_all(void)
{
    enum
    {
        N = 40
    };
    char err[200];
    int all, idle;
    ID3D11RenderTargetView *y, *uv;
    ID3D11Texture2D *t[N];
    AVFrame *f[N];
    cb_card *c = cb_card_open(dev, 640, 360, true, err, sizeof err);
    if (!c)
        return;
    for (int i = 0; i < N; i++)
        if (cb_card_frame(c, &f[i], &y, &uv) < 0)
            exit((puts("no frame"), 1));
    for (int i = 0; i < N; i++)
    {
        t[i] = (ID3D11Texture2D *)f[i]->data[0];
        ID3D11Texture2D_AddRef(t[i]); /* only to look at it later */
    }
    AVBufferRef *encoder = av_buffer_ref(f[0]->hw_frames_ctx);
    for (int i = 1; i < N; i++)
        av_frame_free(&f[i]);
    cb_card_count(c, &all, &idle);
    bool bad = all != N || idle != N - 1;
    cb_card_close(&c);
    av_frame_free(&f[0]);
    for (int i = 0; i < N; i++)
        bad |= users(t[i]) < 2;
    av_buffer_unref(&encoder);
    int left = 0;
    for (int i = 0; i < N; i++)
        left += users(t[i]) != 1;
    for (int i = 0; i < N; i++)
        ID3D11Texture2D_Release(t[i]);
    bad |= left > 0;
    printf("for NVENC: %d of %d textures stay, and %d after the encoder%s\n", all, N, left, bad ? "  FAILED" : "");
    failed += bad;
}

/* Memory comes back once no frame needs it, and a recorder that cannot read textures fetches them. */
static void check_card(void)
{
    enum
    {
        W = 640,
        H = 360,
        N = 40
    };
    char err[200];
    int all, idle;
    ID3D11RenderTargetView *y, *uv;
    AVFrame *f[N];
    cb_card *c = cb_card_open(dev, W, H, false, err, sizeof err);
    if (!c)
    {
        printf("frames on the card cannot be tried: %s\n", err);
        return;
    }
    on_card = true;
    for (int i = 0; i < N; i++)
        if (cb_card_frame(c, &f[i], &y, &uv) < 0)
            exit((puts("no frame"), 1));
    cb_card_count(c, &all, &idle);
    bool bad = all != N || idle;
    for (int i = 0; i < N; i++)
        av_frame_free(&f[i]);
    cb_card_count(c, &all, &idle);
    bad = bad || all != idle || all > 12;
    printf("%d textures for %d frames, then %d%s\n", N, N, all, bad ? "  FAILED" : "");
    failed += bad;

    cb_config cfg;
    cb_config_defaults(&cfg);
    strcpy(cfg.encoder, "software");
    strcpy(cfg.codec, "h264");
    if (cb_config_resolve(&cfg, err, sizeof err))
        exit((puts(err), 1));
    ID3D11DeviceContext *ctx;
    ID3D11Device_GetImmediateContext(dev, &ctx);
    cb_recorder *r = cb_recorder_new(&cfg);
    for (int i = 0; i < 30; i++)
    {
        const float grey[4] = { .7f, 0, 0, 1 }, blue[4] = { .75f, .4f, 0, 1 };
        if (cb_card_frame(c, &f[0], &y, &uv) < 0)
            exit((puts("no frame"), 1));
        cb_card_lock(c);
        ID3D11DeviceContext_ClearRenderTargetView(ctx, y, grey);
        ID3D11DeviceContext_ClearRenderTargetView(ctx, uv, blue);
        cb_card_unlock(c);
        cb_recorder_video(r, f[0], cb_now_ns());
        av_frame_free(&f[0]);
        cb_sleep_ms(16);
    }
    cb_status s;
    cb_recorder_status(r, &s);
    int damaged = cb_recorder_check(r);
    bad = cb_recorder_failed(r) || cb_recorder_direct(r) || s.frames < 20 || damaged;
    printf("without an encoder that reads them: %lld frames, %d damaged%s\n", (long long)s.frames, damaged, bad ? "  FAILED" : "");
    failed += bad;
    cb_recorder_free(&r);
    ID3D11DeviceContext_Release(ctx);
    cb_card_close(&c);
}

int main(void)
{
    static const D3D_DRIVER_TYPE types[] = { D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP };
    for (int i = 0; i < 2 && !dev; i++)
        D3D11CreateDevice(NULL, types[i], NULL, 0, NULL, 0, D3D11_SDK_VERSION, &dev, NULL, NULL);
    if (!dev)
        return puts("no Direct3D 11 here"), 77;
    check_card();
    check_keep_all();
    check(1920, 1080, 1);
    check(640, 360, 2);
    check(640, 360, 3);
    check(640, 360, 4);
    check(1366, 768, 1);
    check(101, 57, 1);
    check_hdr();
    printf("%d failed\n", failed);
    return failed > 0;
}
