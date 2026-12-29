/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Turns a picture into what video encoders take, NV12 in BT.709, on the GPU. That
 * spares the processor the work, and leaves 1.5 bytes a pixel to fetch, not 4. */
#ifndef CB_NV12_H
#define CB_NV12_H

#include <GLES3/gl3.h>
#include <stddef.h>

typedef struct
{
    GLuint prog, hdr_prog, target, fbo;
    GLint u_size, u_hdr_size, u_part, u_hdr_part, u_peak, u_white;
    int w, h;
} cb_nv12;

GLuint cb_gl_program(const char *vertex, const char *fragment); /* 0 if it does not compile */

int cb_nv12_resize(cb_nv12 *n, int w, int h);
/* From an RGB texture, whose first row is the picture's top. peak: 0, or for a screen in
 * HDR (PQ, BT.2020) the brightest it gets, and white how bright normal white is there, both in
 * cd/m2, or 0 if not known. Such a picture is brought down to
 * normal colours: up to most of white it stays as it was, and what is brighter shares
 * the rest. Clips in HDR look washed out in most players and editors. Afterwards the result is
 * bound for reading: glReadPixels(0, 0, cb_nv12_stride() / 4, cb_nv12_rows(), GL_RGBA, ...) */
void cb_nv12_draw(cb_nv12 *n, GLuint rgb, float peak, float white);
/* The same onto a surface that is NV12 itself: its brightness, and its colours at half the size. Even sizes only. */
void cb_nv12_draw_parts(cb_nv12 *n, GLuint rgb, float peak, float white, const GLuint fbo[2]);

#define CB_HDR_WHITE 203.0 /* cd/m2 of normal white on a screen in HDR, by BT.2408, if nobody says */

static inline int cb_nv12_stride(int w)
{
    return (w + 3) / 4 * 4;
}
static inline int cb_nv12_rows(int h)
{
    return h + (h + 1) / 2;
}
static inline size_t cb_nv12_size(int w, int h)
{
    return (size_t)cb_nv12_stride(w) * cb_nv12_rows(h);
}

#endif
