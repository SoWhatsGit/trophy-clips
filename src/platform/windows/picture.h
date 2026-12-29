/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Turns what Desktop Duplication hands out into upright NV12 pictures with the mouse
 * cursor in them, on the GPU. They stay there if the encoder can read them there, see card.h.
 * Else that leaves 1.5 bytes a pixel to fetch instead of 4, and the encoder nothing to convert. */
#ifndef CB_WINDOWS_PICTURE_H
#define CB_WINDOWS_PICTURE_H

#include <d3d11.h>
#include <dxgi1_2.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct cb_picture cb_picture;

/* w and h: of the textures to come. white: 0, or for a screen in HDR (scRGB) how bright
 * normal white is, and peak the brightest the screen gets, both in cd/m2. */
HRESULT cb_picture_open(cb_picture **p, ID3D11Device *dev, int w, int h, DXGI_MODE_ROTATION rotation,
                        float white, float peak);
void cb_picture_free(cb_picture **p);
/* Keeps what is in the texture, for any number of cb_picture_fetch. */
HRESULT cb_picture_take(cb_picture *p, ID3D11Texture2D *tex);
HRESULT cb_picture_shape(cb_picture *p, const DXGI_OUTDUPL_POINTER_SHAPE_INFO *s, const uint8_t *data);
/* The size is that of the upright picture. The colours are at px + stride * h.
 * cursor: with its corner at x, y, which may lie outside. */
HRESULT cb_picture_fetch(cb_picture *p, bool cursor, int x, int y, uint8_t **px, int *stride, int *w,
                         int *h);
void cb_picture_done(cb_picture *p); /* with px */
/* The same onto the two parts of an NV12 texture, without waiting until that has happened. */
void cb_picture_draw(cb_picture *p, bool cursor, int x, int y, ID3D11RenderTargetView *luma,
                     ID3D11RenderTargetView *chroma);
void cb_picture_size(const cb_picture *p, int *w, int *h); /* upright */

#endif
