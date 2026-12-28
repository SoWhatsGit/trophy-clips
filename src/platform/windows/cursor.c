/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Desktop Duplication leaves the mouse cursor out of the picture. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dxgi1_2.h>

#include "platform/windows/internal.h"

#include <string.h>

/* The part of the cursor that lies on the screen. */
static bool visible(const cb_cursor *c, int w, int h, int x, int y, int *x0, int *y0, int *x1,
                    int *y1)
{
    *x0 = x < 0 ? -x : 0;
    *y0 = y < 0 ? -y : 0;
    *x1 = c->w < w - x ? c->w : w - x;
    *y1 = c->h < h - y ? c->h : h - y;
    return *x0 < *x1 && *y0 < *y1;
}

void cb_cursor_draw(const cb_cursor *c, uint8_t *px, int stride, int w, int h, int x, int y,
                    uint8_t *under)
{
    int x0, y0, x1, y1;
    if (!visible(c, w, h, x, y, &x0, &y0, &x1, &y1))
        return;
    for (int j = y0; j < y1; j++)
    {
        uint8_t *d = px + (ptrdiff_t)(y + j) * stride + (ptrdiff_t)(x + x0) * 4;
        const uint8_t *row = c->data + (size_t)j * c->stride;
        memcpy(under + ((size_t)j * c->w + x0) * 4, d, (size_t)(x1 - x0) * 4);
        for (int i = x0; i < x1; i++, d += 4)
        {
            if (c->type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME)
            {
                /* an AND mask, and below it an XOR mask */
                int bit = 0x80 >> (i & 7);
                int keep = row[i >> 3] & bit;
                int flip = row[(size_t)c->h * c->stride + (i >> 3)] & bit;
                for (int k = 0; k < 3; k++)
                    d[k] = (uint8_t)((keep ? d[k] : 0) ^ (flip ? 0xff : 0));
                continue;
            }
            const uint8_t *s = row + (size_t)i * 4;
            if (c->type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR)
            {
                for (int k = 0; k < 3; k++)
                    d[k] = s[3] ? d[k] ^ s[k] : s[k];
            }
            else
            {
                for (int k = 0; k < 3; k++)
                    d[k] = (uint8_t)((s[k] * s[3] + d[k] * (255 - s[3]) + 127) / 255);
            }
        }
    }
}

void cb_cursor_undraw(const cb_cursor *c, uint8_t *px, int stride, int w, int h, int x, int y,
                      const uint8_t *under)
{
    int x0, y0, x1, y1;
    if (!visible(c, w, h, x, y, &x0, &y0, &x1, &y1))
        return;
    for (int j = y0; j < y1; j++)
        memcpy(px + (ptrdiff_t)(y + j) * stride + (ptrdiff_t)(x + x0) * 4,
               under + ((size_t)j * c->w + x0) * 4, (size_t)(x1 - x0) * 4);
}
