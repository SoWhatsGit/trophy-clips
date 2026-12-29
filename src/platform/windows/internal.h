/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef CB_WINDOWS_INTERNAL_H
#define CB_WINDOWS_INTERNAL_H

#include "platform/capture.h"

#include <stdbool.h>

/* --- video.c: the primary monitor --- */
typedef struct cb_win_video cb_win_video;
cb_win_video *cb_win_video_start(const cb_config *cfg, cb_recorder *rec, char *err, size_t errn);
void cb_win_video_stop(cb_win_video **v);
bool cb_win_video_shown(cb_win_video *v, int64_t *pictures, int *hz); /* see cb_capture_shown */

/* --- audio.c --- */
typedef struct cb_win_audio cb_win_audio;
cb_win_audio *cb_win_audio_start(const cb_config *cfg, cb_recorder *rec);
void cb_win_audio_stop(cb_win_audio **a);
void cb_win_audio_reload_pools(cb_win_audio *a);
int cb_win_audio_each_app(const cb_config *cfg,
                          void (*cb)(const char *id, const char *app, const char *binary, int track),
                          char *err, size_t errn);

/* --- focus.c: remembers the last game that was in front --- */
typedef struct cb_focus_watch cb_focus_watch;
cb_focus_watch *cb_focus_watch_start(const cb_config *cfg);
void cb_focus_watch_stop(cb_focus_watch **w);
bool cb_focus_watch_last(cb_focus_watch *w, cb_focus *f, int64_t *ago);

/* What a running program's file is called, and what it calls itself. */
bool cb_win_app_names(unsigned long pid, char exe[CB_APP_NAME], char title[CB_APP_NAME]);

#endif
