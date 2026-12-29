/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Checks every value of pictures converted on the "GPU" against the formulas of BT.709.
 * Mesa does it on the processor here (LIBGL_ALWAYS_SOFTWARE), and any machine can. */
#include "platform/linux/nv12.h"
#include "platform/linux/white.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failed;

static double luma(const double *c)
{
    return .2126 * c[0] + .7152 * c[1] + .0722 * c[2];
}

static void at(const uint8_t *rgb, int w, int h, int x, int y, double *c)
{
    x = x < 0 ? 0 : x >= w ? w - 1
                           : x;
    y = y >= h ? h - 1 : y;
    for (int i = 0; i < 3; i++)
        c[i] = rgb[(y * w + x) * 4 + i] / 255.;
}

static void check(int w, int h, bool noise)
{
    uint8_t *rgb = malloc((size_t)w * h * 4), *out = calloc(1, cb_nv12_size(w, h));
    static const uint8_t bars[8][3] = { { 255, 255, 255 }, { 0, 0, 0 }, { 255, 0, 0 }, { 0, 255, 0 }, { 0, 0, 255 }, { 255, 255, 0 }, { 0, 255, 255 }, { 255, 0, 255 } };
    for (int i = 0; i < w * h; i++)
        for (int k = 0; k < 4; k++)
            rgb[i * 4 + k] = k == 3 ? 255 : noise ? (uint8_t)(rand() >> 7)
                                                  : bars[i % w * 8 / w][k];
    GLuint tex;
    cb_nv12 n = { 0 };
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgb);
    int stride = cb_nv12_stride(w), bad = cb_nv12_resize(&n, w, h) ? 1 : 0;
    cb_nv12_draw(&n, tex, 0, 0);
    glReadPixels(0, 0, stride / 4, cb_nv12_rows(h), GL_RGBA, GL_UNSIGNED_BYTE, out);
    bad += glGetError() != GL_NO_ERROR;

    /* what stays on the graphics card has to be the same */
    if (!(w & 1 || h & 1))
    {
        GLuint t[2], fbo[2];
        uint8_t *part = malloc((size_t)w * h * 4);
        int most = 0;
        glGenTextures(2, t);
        glGenFramebuffers(2, fbo);
        for (int i = 0; i < 2; i++)
        {
            glBindTexture(GL_TEXTURE_2D, t[i]);
            glTexStorage2D(GL_TEXTURE_2D, 1, i ? GL_RG8 : GL_R8, w >> i, h >> i);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo[i]);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t[i], 0);
        }
        cb_nv12_draw_parts(&n, tex, 0, 0, fbo);
        for (int i = 0; i < 2; i++)
        {
            glBindFramebuffer(GL_FRAMEBUFFER, fbo[i]);
            glReadPixels(0, 0, w >> i, h >> i, GL_RGBA, GL_UNSIGNED_BYTE, part);
            for (int y = 0; y < h >> i; y++)
                for (int x = 0; x < w; x++)
                {
                    int got = i ? part[(y * (w / 2) + x / 2) * 4 + x % 2] : part[(y * w + x) * 4];
                    int off = abs(got - out[(size_t)(y + i * h) * stride + x]);
                    most = off > most ? off : most;
                }
        }
        if (most || glGetError() != GL_NO_ERROR)
            printf("  in two parts: off by up to %d  FAILED\n", most), bad++;
        glDeleteTextures(2, t);
        glDeleteFramebuffers(2, fbo);
        free(part);
    }

    double worst = 0, colour = 0, c[3];
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
        {
            at(rgb, w, h, x, y, c);
            worst = fmax(worst, fabs(out[y * stride + x] - (16 + 219 * luma(c))));
        }
    for (int y = 0; y < h; y += 2)
        for (int x = 0; x < w; x += 2)
        {
            double m[3] = { 0 };
            for (int dy = 0; dy < 2; dy++)
                for (int dx = -1; dx < 2; dx++)
                {
                    at(rgb, w, h, x + dx, y + dy, c);
                    for (int i = 0; i < 3; i++)
                        m[i] += c[i] * (dx ? 1 : 2) / 8;
                }
            const uint8_t *uv = out + (size_t)(h + y / 2) * stride + x;
            colour = fmax(colour, fabs(uv[0] - (128 + 224 * (m[2] - luma(m)) / 1.8556)));
            colour = fmax(colour, fabs(uv[1] - (128 + 224 * (m[0] - luma(m)) / 1.5748)));
        }
    /* Half a step is rounding. Colours are averages, which Mesa's software rounds too,
     * and the formula makes that larger. */
    bad += worst > 0.6 || colour > 1.6;
    printf("%dx%d %s: brightness off by at most %.2f of 255, colour by %.2f%s\n", w, h, noise ? "noise" : "bars", worst, colour, bad ? "  FAILED" : "");
    failed += bad;
    glDeleteTextures(1, &tex);
    free(rgb);
    free(out);
}

/* ---- HDR ---- */

static double pq(double nits)
{
    double y = pow(nits / 10000, .1593017578125);
    return pow((.8359375 + 18.8515625 * y) / (1 + 18.6875 * y), 78.84375);
}

/* What a desktop in HDR makes of a normal colour (0 to 1 each) at the given brightness of
 * white, shown on a screen that reaches `peak`, and what the clip has: Y, U and V */
static void through_hdr(const double *rgb, double white, double white_told, double peak, double *yuv)
{
    static const double to2020[3][3] = { { .627404, .329283, .043313 }, { .069097, .919540, .011362 }, { .016391, .088013, .895595 } };
    double l[3], v[3];
    for (int i = 0; i < 3; i++)
        l[i] = pow(rgb[i], 2.2) * white;
    for (int i = 0; i < 3; i++)
        v[i] = pq(to2020[i][0] * l[0] + to2020[i][1] * l[1] + to2020[i][2] * l[2]);
    uint32_t px = (uint32_t)lround(v[0] * 1023) | (uint32_t)lround(v[1] * 1023) << 10 | (uint32_t)lround(v[2] * 1023) << 20 | 3u << 30;
    uint32_t in[64];
    uint8_t out[8 * 12];
    for (int i = 0; i < 64; i++)
        in[i] = px;
    GLuint tex;
    cb_nv12 n = { 0 };
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGB10_A2, 8, 8);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 8, 8, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, in);
    if (cb_nv12_resize(&n, 8, 8))
        failed++;
    cb_nv12_draw(&n, tex, (float)peak, (float)white_told);
    glReadPixels(0, 0, 2, 12, GL_RGBA, GL_UNSIGNED_BYTE, out);
    yuv[0] = out[27];
    yuv[1] = out[8 * 9 + 2];
    yuv[2] = out[8 * 9 + 3];
    glDeleteTextures(1, &tex);
}

static void check_hdr(void)
{
    static const double colours[][3] = { { 0, 0, 0 }, { .2, .2, .2 }, { .5, .5, .5 }, { .85, .85, .85 }, { .8, .1, .1 }, { .1, .7, .2 }, { .2, .3, .8 }, { .8, .6, .4 } };
    double got[3], worst = 0;
    for (size_t i = 0; i < sizeof colours / sizeof *colours; i++)
    {
        const double *c = colours[i];
        through_hdr(c, CB_HDR_WHITE, 0, 1000, got);
        worst = fmax(worst, fabs(got[0] - (16 + 219 * luma(c))));
        worst = fmax(worst, fabs(got[1] - (128 + 224 * (c[2] - luma(c)) / 1.8556)));
        worst = fmax(worst, fabs(got[2] - (128 + 224 * (c[0] - luma(c)) / 1.5748)));
    }
    printf("HDR, normal colours: off by at most %.2f of 255%s\n", worst, worst > 2 ? "  FAILED" : "");
    failed += worst > 2;

    /* brighter stays brighter up to the screen's best, which is white, and white has room above */
    static const double nits[] = { 100, 150, 203, 300, 450, 700, 1000 }, grey[3] = { 1, 1, 1 };
    double last = 0;
    printf("HDR, brightness:");
    for (int i = 0; i < 7; i++)
    {
        through_hdr(grey, nits[i], 0, 1000, got);
        printf(" %.0f cd/m2 -> %.0f", nits[i], got[0]);
        bool bad = got[0] <= last || fabs(got[1] - 128) > 1 || fabs(got[2] - 128) > 1 ||
                   (nits[i] == 203 && (got[0] < 215 || got[0] > 230)) || (nits[i] == 1000 && got[0] < 234);
        failed += bad;
        last = got[0];
        if (bad)
            printf("  FAILED");
    }
    puts("");

    /* However bright somebody has their screen, the clip is the same. */
    double same[3];
    for (size_t i = 0; i < sizeof colours / sizeof *colours; i++)
    {
        through_hdr(colours[i], CB_HDR_WHITE, CB_HDR_WHITE, 1000, same);
        through_hdr(colours[i], 80, 80, 1000 * 80 / CB_HDR_WHITE, got);
        for (int k = 0; k < 3; k++)
            if (fabs(got[k] - same[k]) > 3) /* 10 bits are not much for dark colours */
            {
                printf("HDR, darker screen: %.0f, not %.0f  FAILED\n", got[k], same[k]);
                failed++;
            }
    }
}

/* KDE at 50%: white was 188 of 255 in what it had put together. */
static void check_gain(void)
{
    float g = cb_white_gain_of(200, 102.5);
    bool bad = fabs(188 * g - 255) > 1 || cb_white_gain_of(200, 200) != 1 || cb_white_gain_of(0, 0) != 1 ||
               cb_white_gain_of(200, 300) != 1 || cb_white_gain_of(200, 0) != 1 || cb_white_gain_of(1e9, 1) > 8;
    printf("darkened by the desktop: times %.3f%s\n", g, bad ? "  FAILED" : "");
    failed += bad;
}

int main(void)
{
    static const EGLint attribs[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE };
    EGLDisplay d = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
    EGLContext c = EGL_NO_CONTEXT;
    if (d && eglInitialize(d, NULL, NULL) && eglBindAPI(EGL_OPENGL_ES_API))
        c = eglCreateContext(d, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, attribs);
    if (!c || !eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, c))
    {
        puts("no Mesa here to test with");
        return 77;
    }
    printf("%s\n", (const char *)glGetString(GL_RENDERER));
    check(1920, 1080, false);
    check(640, 360, true);
    check(1366, 768, true);
    check(101, 57, true);
    check(3, 3, true);
    check_hdr();
    check_gain();
    eglTerminate(d);
    return failed != 0;
}
