/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What a platform backend provides. It delivers media by calling
 * cb_recorder_video(), cb_recorder_audio() and cb_recorder_fail(). */
#ifndef CB_CAPTURE_H
#define CB_CAPTURE_H

#include "core/recorder.h"

typedef struct cb_capture cb_capture;

/* May ask the user what to record, and block until they answer.
 * Returns NULL with a message in err. */
cb_capture *cb_capture_start(const cb_config *cfg, cb_recorder *rec, char *err, size_t errn);
void cb_capture_stop(cb_capture **c);
/* Reads the pools again and moves running applications between tracks. */
void cb_capture_reload_pools(cb_capture *c);

/* What is in front on the recorded monitor. Takes a moment, never long; what
 * cannot be found out stays empty. Games are looked up in the pool. */
void cb_capture_focus(cb_capture *c, const cb_config *cfg, const cb_pool *games, cb_focus *f);
/* The last game that was in front, also if it has ended, and how many ns ago. False if there
 * was none, or nobody can tell. */
bool cb_capture_last_game(cb_capture *c, cb_focus *f, int64_t *ago);

/* How many pictures the screen has shown so far, by what other programs drew, and how often
 * it can a second. False if that is not known. Only on Windows. */
bool cb_capture_shown(cb_capture *c, int64_t *pictures, int *hz);

/* Applications that currently play audio, and the track each would go to
 * (-1: none). id is what to put in a pool. */
int cb_capture_list_apps(const cb_config *cfg,
                         void (*cb)(const char *id, const char *app, const char *binary, int track),
                         char *err, size_t errn);

#endif
