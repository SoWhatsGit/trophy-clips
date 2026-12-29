/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Frames that stay in the graphics card's memory: the encoder's own NV12 surfaces (VAAPI) to
 * draw on with OpenGL. Nothing is copied. As on Windows, see platform/windows/card.h. */
#ifndef CB_LINUX_CARD_H
#define CB_LINUX_CARD_H

#include <GLES3/gl3.h>
#include <libavutil/frame.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct cb_card cb_card;

/* node: such as /dev/dri/renderD128, the one that the calling thread's OpenGL is on. NULL if that does not work, with
 * the reason in err. All of these need that OpenGL. */
cb_card *cb_card_open(const char *node, int w, int h, char *err, size_t errn);
/* Frames that are still in use stay valid. */
void cb_card_close(cb_card **c);
bool cb_card_fits(const cb_card *c, int w, int h);
/* A frame, and what to draw its brightness and its colours on, for cb_nv12_draw_parts. The recorder may only get it
 * once the card has finished that. */
int cb_card_frame(cb_card *c, AVFrame **f, GLuint fbo[2]);

#endif
