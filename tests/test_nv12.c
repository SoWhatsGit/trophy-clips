/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Checks every value of pictures converted on the "GPU" against the formulas of BT.709.
 * Mesa does it on the processor here (LIBGL_ALWAYS_SOFTWARE), and any machine can. */
#include "platform/linux/nv12.h"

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
    cb_nv12_draw(&n, tex);
    glReadPixels(0, 0, stride / 4, cb_nv12_rows(h), GL_RGBA, GL_UNSIGNED_BYTE, out);
    bad += glGetError() != GL_NO_ERROR;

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
    eglTerminate(d);
    return failed != 0;
}
