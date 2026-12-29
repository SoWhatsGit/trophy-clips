/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef CB_LINUX_INTERNAL_H
#define CB_LINUX_INTERNAL_H

#include "platform/capture.h"

#include <pipewire/pipewire.h>
#include <stdbool.h>
#include <stdint.h>

/* --- portal.c --- */
typedef struct cb_portal cb_portal;
/* Opens the desktop's screen picker, or silently reuses the last choice.
 * *fd is a PipeWire remote that only exposes node *node. */
cb_portal *cb_portal_open(bool cursor, int *fd, uint32_t *node, char *err, size_t errn);
void cb_portal_close(cb_portal **p);

/* --- kms.c --- */
typedef struct cb_kms cb_kms;
/* Fails, with the reason, if the helper is missing or may not do its job. */
cb_kms *cb_kms_start(const cb_config *cfg, cb_recorder *rec, char *err, size_t errn);
void cb_kms_stop(cb_kms **k);

/* --- focus.c --- */
/* Asks the desktop, or the X server; false if neither can tell. */
bool cb_desktop_focus(const cb_config *cfg, const cb_pool *games, cb_focus *f);
/* Remembers the last game that was in front. */
typedef struct cb_focus_watch cb_focus_watch;
cb_focus_watch *cb_focus_watch_start(const cb_config *cfg);
void cb_focus_watch_stop(cb_focus_watch **w);
bool cb_focus_watch_last(cb_focus_watch *w, cb_focus *f, int64_t *ago);

/* --- pw_video.c --- call with the loop locked */
typedef struct cb_pw_video cb_pw_video;
/* Records `node`, or the node called `target` if that is not empty. */
cb_pw_video *cb_pw_video_start(struct pw_core *core, const cb_config *cfg, cb_recorder *rec,
                               uint32_t node, const char *target);
void cb_pw_video_stop(cb_pw_video **v);

/* --- sound.c --- */
#define CB_SOUND_NODE "trophy-clips.sound" /* its name in PipeWire */

/* --- pw_audio.c --- call with the loop locked */
typedef struct cb_pw_audio cb_pw_audio;
/* rec == NULL only watches applications, without recording. */
cb_pw_audio *cb_pw_audio_start(struct pw_core *core, const cb_config *cfg, cb_recorder *rec);
void cb_pw_audio_stop(cb_pw_audio **a);
void cb_pw_audio_each_app(cb_pw_audio *a, void (*cb)(const char *id, const char *app,
                                                     const char *binary, int track));
void cb_pw_audio_reload_pools(cb_pw_audio *a);
/* A game of the pool that is running, going by its sound. */
void cb_pw_audio_game(cb_pw_audio *a, const cb_pool *games, cb_focus *f);

#endif
