/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Ties it together: capture -> encoders -> ring -> clips. */
#ifndef CB_RECORDER_H
#define CB_RECORDER_H

#include "core/config.h"
#include "core/name.h"
#include "core/ring.h"

#include <libavutil/frame.h>
#include <stdatomic.h>
#include <stdbool.h>

typedef struct cb_recorder cb_recorder;

typedef struct
{
    cb_ring_stats ring;
    const char *encoder; /* NULL until the first frame arrived */
    bool d3d11;          /* it is NVENC, without CUDA; `direct` tells whether through memory */
    bool direct;         /* frames never leave the graphics card */
    int width, height;
    int64_t frames, repeated, dropped;
    int last_id;          /* of a save */
    int saving;           /* clips, also waiting ones, and what was recorded of them */
    int64_t saving_bytes; /* in memory */
    int64_t parked_bytes; /* and on the drive, see park.h */
    char trouble[600];    /* why a clip is still waiting to be written, or empty */
} cb_status;

/* cfg must outlive the recorder. */
cb_recorder *cb_recorder_new(const cb_config *cfg);
void cb_recorder_free(cb_recorder **r); /* stop capture first */
typedef struct
{
    int seconds;    /* 0: the whole buffer */
    int max_mb;     /* 0: as configured; -1: no limit */
    cb_focus focus; /* for the file's name and folder */
} cb_save_opts;

typedef enum
{
    CB_SAVE_UNKNOWN,
    CB_SAVE_WAITING,
    CB_SAVE_RUNNING,
    CB_SAVE_DONE,
    CB_SAVE_FAILED
} cb_save_state;

/* Takes the footage out of the buffer, which can take a moment if the next clip
 * is to go on where this one ends, and writes the clip in the background. Returns the save's id, or -1 with a message in err. */
int cb_recorder_save(cb_recorder *r, const cb_save_opts *o, char *err, size_t errn);
/* Finishes the clips that Trophy did not get to the last time, say because the power went off, except those another
 * program is at work on. Returns how many; if that is CB_RECOVER_MOST, there may be more. */
#define CB_RECOVER_MOST 8
int cb_recorder_recover(cb_recorder *r);
/* No more recording, after the capture has stopped: gives back the encoder and what is in memory, so that another
 * recorder can start. Clips that were saved go on. After this, only the functions about those may be called. */
void cb_recorder_close(cb_recorder *r);
/* The program is to end now: sees to it that every clip is on the drive, for the next time. If so, it has to end
 * right after this. False if one can only be finished here. */
bool cb_recorder_leave(cb_recorder *r);

typedef struct
{
    int left, done, failed; /* clips; the last two since the start, or since cb_recorder_close */
    int percent;            /* of the one at work */
    char trouble[600];      /* as in cb_status */
} cb_finishing;
void cb_recorder_finishing(cb_recorder *r, cb_finishing *f);
/* text: the clip's path once done, the longest one's if there are several, or what went wrong. While running: what keeps
 * it from being written, if anything does; it is tried again until it works. */
/* Whether it was recorded with less quality, as many clips were waiting and there was not much room for more. */
bool cb_recorder_leaner(cb_recorder *r, int id);
cb_save_state cb_recorder_save_state(cb_recorder *r, int id, int *progress, char *text, size_t n);
/* Saves not finished yet. cb_recorder_free waits for them. */
int cb_recorder_saving(cb_recorder *r);
void cb_recorder_status(cb_recorder *r, cb_status *s);
/* The longest that encoding a frame took since this was asked before, in ms. */
int cb_recorder_slowest(cb_recorder *r);
/* When the encoder on the graphics card last did not keep up (cb_now_ns), or 0. */
int64_t cb_recorder_strained(cb_recorder *r);
/* For tests: the encoder stands still for so long, once. */
extern atomic_int cb_recorder_hold_ms;
extern atomic_int cb_recorder_percent; /* likewise: with how much of the bitrate to record from the next save on */
extern atomic_int cb_recorder_tight;   /* likewise: no memory for clips that wait */
/* Once capturing has stopped: waits until all clips are written. */
void cb_recorder_finish(cb_recorder *r);
/* Decodes the last two seconds in memory on the processor, which takes about as long. How
 * many pictures are bad, or -1 if there is nothing to decode. An encoder may write garbage
 * without a word. */
int cb_recorder_check(cb_recorder *r);
/* True once recording cannot go on; the reason has been logged. */
bool cb_recorder_failed(cb_recorder *r);

/* For capture backends. Video calls must come from one thread. `frame` may
 * wrap memory that is only valid during the call, unless it is a texture: those are kept, see card.h. */
void cb_recorder_card_memory(cb_recorder *r, int64_t bytes); /* what the graphics card has; from the same thread */
bool cb_recorder_direct(cb_recorder *r);                     /* the encoder reads textures; if not, better do not send any */
void cb_recorder_video(cb_recorder *r, const AVFrame *frame, int64_t ts_ns);
void cb_recorder_audio(cb_recorder *r, int track, const float *samples, int n, int64_t ts_ns);
void cb_recorder_fail(cb_recorder *r, const char *why);

#endif
