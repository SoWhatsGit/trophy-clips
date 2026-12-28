/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A finished clip on disk: look at it, listen to it, and cut a copy out of it
 * that plays everywhere. Times are in seconds from the clip's start. */
#ifndef CB_CLIP_H
#define CB_CLIP_H

#include <stddef.h>
#include <stdint.h>

#define CB_CLIP_TRACKS 16
#define CB_CLIP_RATE 48000
#define CB_CLIP_MAX_SECONDS 1800 /* its sound is held in memory */

typedef struct
{
    double seconds, fps;
    int width, height;
    int n_tracks;
    char track[CB_CLIP_TRACKS][32];
} cb_clip_info;

typedef struct cb_clip cb_clip;

/* Returns NULL with a message in err. */
cb_clip *cb_clip_open(const char *path, char *err, size_t errn);
void cb_clip_close(cb_clip **c);
const cb_clip_info *cb_clip_get_info(const cb_clip *c);
int cb_clip_on_gpu(const cb_clip *c); /* whether that decodes it */

/* Continue at the last keyframe before t. */
int cb_clip_seek(cb_clip *c, double t);
/* Decodes the next picture: 1 and its time, 0 at the end, or an AVERROR. */
int cb_clip_next(cb_clip *c, double *t);
/* Draws that picture, scaled, as 32-bit BGRX. */
int cb_clip_draw(cb_clip *c, uint8_t *pixels, int w, int h, int stride);

/* The sound of every track: stereo, CB_CLIP_RATE, position 0 at time 0. */
typedef struct
{
    int n;
    int16_t *pcm[CB_CLIP_TRACKS];
    int64_t frames[CB_CLIP_TRACKS];
} cb_clip_sound;

int cb_clip_sound_load(cb_clip_sound *s, const char *path, char *err, size_t errn);
void cb_clip_sound_free(cb_clip_sound *s);
/* Adds up the tracks whose bit is set. Outside the clip there is silence.
 * volume: percent, for each of CB_CLIP_TRACKS; NULL: as recorded. */
void cb_clip_sound_mix(const cb_clip_sound *s, unsigned tracks, const int *volume, int64_t at,
                       int16_t *out, int frames);

typedef struct
{
    const char *from, *to; /* `to` appears only once it is complete */
    double start, end;
    unsigned tracks;                        /* bits; mixed into one. 0: no sound */
    const int *volume;                      /* as for cb_clip_sound_mix */
    int64_t max_bytes;                      /* 0: no limit */
    int (*progress)(void *ud, int percent); /* may be NULL; non-zero cancels */
    void *ud;
} cb_clip_cut;

/* H.264 and AAC in an MP4, which browsers and chat programs all play. Returns
 * 0, or -1 with a message in err; the message is empty if it was cancelled. */
int cb_clip_export(const cb_clip_cut *cut, char *err, size_t errn);

#endif
