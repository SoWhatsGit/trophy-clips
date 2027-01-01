/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What was recorded of a clip, in a file of our own, from when it is saved until its video is done. Clips
 * wait for minutes, and compressing takes minutes more: if the power goes off meanwhile, they are finished
 * the next time. And clips that wait need no memory. */
#ifndef CB_PARK_H
#define CB_PARK_H

#include "core/config.h"
#include "core/mux.h"
#include "core/ring.h"

#include <stdatomic.h>

typedef struct cb_park cb_park;

typedef struct
{
    char name[121], folder[65]; /* short enough for Windows, which counts whole paths */
    int64_t max_bytes;
    /* What the settings said when it was saved; see config.h. No codec: a file of 0.1.6 before that was in there. */
    char codec[8], quality[12], effort[8];
    int passes;
    cb_mux_stream st[CB_MAX_TRACKS + 1];
    int n_st;
} cb_clip_about;

/* Next to the clips: people choose a drive for them that has room, and programs that clean up empty cache folders. */
#define CB_PARK_QUEUE ".trophy-queue"
/* A new file, in the queue's folder in `dir`, the clips' folder; or in Trophy's cache folder if there is no room for it,
 * or that cannot be written to. Written slowly, as somebody may be playing. AVERROR(ENOSPC) if there is room in neither, AVERROR_EXIT if `stop` became true. */
extern atomic_bool cb_park_hurry; /* not slowly: the program is to end */
int cb_park_write(const cb_snapshot *s, const cb_clip_about *about, const char *dir, atomic_bool *stop, cb_park **out);
/* Whether there is room for so much, in one of the two. */
bool cb_park_room(const char *dir, int64_t bytes);
/* How much more all of them may take there, if `parked` is what they do take: a quarter of what would be free. */
int64_t cb_park_budget(const char *dir, int64_t parked);
/* Lets go of a snapshot's memory. Until cb_park_read it can only be measured and freed. */
void cb_park_let_go(cb_snapshot *s);
/* Fills it again. Where the file is damaged, as nobody got to finish it, the clip ends. */
int cb_park_read(cb_snapshot *s, cb_park *p);
/* How often a clip has been begun, before this time. One that crashes Trophy must not do so for ever. */
int cb_park_try(cb_park *p);
/* In how many of those Trophy crashed. The others ended without a word: by force, without memory, or with the computer. */
int cb_park_crashes(const cb_park *p);
void cb_park_untry(cb_park *p); /* this time does not count; from any thread, but then the program has to end */
/* The clip is done, or not needed: deletes the file. */
void cb_park_done(cb_park **p);
/* Leaves the file for the next time. */
void cb_park_leave(cb_park **p);

/* Files left from before, oldest first; also those next to clips in folders that were set before `dir`. Returns how many. For when nobody else writes any. */
int cb_park_find(const char *dir, char (*paths)[1200], int most);
/* A snapshot without its memory, as cb_park_let_go leaves it. `about` is valid as long as the park. */
int cb_park_open(const char *path, cb_snapshot *s, cb_clip_about *about, cb_park **out);

#endif
