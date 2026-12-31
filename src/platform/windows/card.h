/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Frames that stay in the graphics card's memory: NV12 textures to draw on, which the
 * encoder then reads where they are. Nothing waits for the card, and nothing is copied. */
#ifndef CB_WINDOWS_CARD_H
#define CB_WINDOWS_CARD_H

#include <d3d11.h>
#include <libavutil/frame.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct cb_card cb_card;

/* w and h have to be even. NULL if this card or its driver cannot do it, with the reason in err.
 * From here on the device may be used by several threads; see cb_card_lock.
 * keep_all: no texture is given back while an encoder may know it. FFmpeg's NVENC registers each and tells them apart
 * by their address only, so a new one in the place of an old one would be taken for that. */
cb_card *cb_card_open(ID3D11Device *dev, int w, int h, bool keep_all, char *err, size_t errn);
/* Frames that are still in use stay valid, and the device with them. */
void cb_card_close(cb_card **c);
bool cb_card_fits(const cb_card *c, int w, int h);

/* A frame to draw on, in two parts: brightness, and colours at half the size. Belongs to the caller; the texture is
 * used again once no reference to the frame is left. */
int cb_card_frame(cb_card *c, AVFrame **f, ID3D11RenderTargetView **luma, ID3D11RenderTargetView **chroma);

/* Around everything that belongs together, as the encoder uses the same device from its own thread. */
void cb_card_lock(cb_card *c);
void cb_card_unlock(cb_card *c);

/* For tests: the textures there are, and how many of them nobody uses. */
void cb_card_count(cb_card *c, int *all, int *idle);

#endif
