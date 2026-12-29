/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Fetches pictures that lie in a GPU's memory: puts them together there, makes them NV12
 * and hands them to the recorder. */
#ifndef CB_READER_H
#define CB_READER_H

#include "core/recorder.h"

#include <stdbool.h>
#include <stdint.h>

#define CB_READER_SLOTS 3 /* pictures on their way from the GPU, at most */

typedef struct
{
    uint32_t w, h, fourcc, n_planes;
    uint64_t modifier; /* or DRM_FORMAT_MOD_INVALID */
    uint32_t pitch[4], offset[4];
    int fd[4];
} cb_dmabuf;

typedef struct
{
    double sx, sy, sw, sh; /* the part of it that is shown */
    int x, y, dw, dh;      /* and where */
    uint32_t rotation;     /* DRM_MODE_ROTATE_*, DRM_MODE_REFLECT_* */
    float gain;            /* what to multiply its colours with: 1, or see white.h */
} cb_place;

typedef struct cb_reader cb_reader;

/* node: such as /dev/dri/renderD128. All of these need cb_reader_use first, which gives
 * the GPU to the calling thread until it is called again with false. direct: if the encoder can read them there, frames
 * stay in that GPU's memory. */
cb_reader *cb_reader_open(const char *node, cb_recorder *rec, bool direct);
void cb_reader_free(cb_reader **r);
bool cb_reader_use(cb_reader *r, bool on);
/* The modifiers it takes for a format; how many. */
int cb_reader_modifiers(cb_reader *r, uint32_t fourcc, uint64_t *mods, int max);
bool cb_reader_can(cb_reader *r, const cb_dmabuf *b);

/* A picture: begin, add what it consists of from the bottom up, end. */
int cb_reader_begin(cb_reader *r, int w, int h);
int cb_reader_add(cb_reader *r, const cb_dmabuf *b, const cb_place *p);
/* peak, white: see cb_nv12_draw. Hands on the oldest first if there is no room. */
int cb_reader_end(cb_reader *r, float peak, float white, int64_t ts);

int cb_reader_waiting(const cb_reader *r);
/* Gives the oldest one to the recorder. Without `wait` only if the GPU has finished it. */
bool cb_reader_hand_on(cb_reader *r, bool wait);

#endif
