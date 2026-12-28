/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What the GPU makes of the screen on Windows, against the same worked out here. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "platform/windows/picture.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static ID3D11Device *dev;
static int failed;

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
    cb_picture_done(p);
    bool bad = worst > .6 || colour > 1.6;
    printf("%s, %dx%d: brightness off by at most %.2f of 255, colour by %.2f%s\n", what, w, h, worst, colour, bad ? "  FAILED" : "");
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

int main(void)
{
    static const D3D_DRIVER_TYPE types[] = { D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP };
    for (int i = 0; i < 2 && !dev; i++)
        D3D11CreateDevice(NULL, types[i], NULL, 0, NULL, 0, D3D11_SDK_VERSION, &dev, NULL, NULL);
    if (!dev)
        return puts("no Direct3D 11 here"), 77;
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
