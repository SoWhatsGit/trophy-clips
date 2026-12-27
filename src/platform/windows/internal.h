/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef CB_WINDOWS_INTERNAL_H
#define CB_WINDOWS_INTERNAL_H

#include "platform/capture.h"

#include <stdbool.h>

/* --- video.c: the primary monitor --- */
typedef struct cb_win_video cb_win_video;
cb_win_video *cb_win_video_start(const cb_config *cfg, cb_recorder *rec, char *err, size_t errn);
void cb_win_video_stop(cb_win_video **v);

/* --- cursor.c --- */
typedef struct {
    int type; /* DXGI_OUTDUPL_POINTER_SHAPE_TYPE_* */
    int w, h, stride;
    const uint8_t *data;
} cb_cursor;
/* Draws onto 32-bit BGRX pixels with the cursor's corner at x, y, which may
 * lie outside. `under` receives what was there, tightly packed: w * h * 4. */
void cb_cursor_draw(const cb_cursor *c, uint8_t *px, int stride, int w, int h, int x, int y,
                    uint8_t *under);
void cb_cursor_undraw(const cb_cursor *c, uint8_t *px, int stride, int w, int h, int x, int y,
                      const uint8_t *under);

/* --- audio.c --- */
typedef struct cb_win_audio cb_win_audio;
cb_win_audio *cb_win_audio_start(const cb_config *cfg, cb_recorder *rec);
void cb_win_audio_stop(cb_win_audio **a);
void cb_win_audio_reload_pools(cb_win_audio *a);
int cb_win_audio_each_app(const cb_config *cfg,
                          void (*cb)(const char *id, const char *app, const char *binary, int track),
                          char *err, size_t errn);

/* What a running program's file is called, and what it calls itself. */
bool cb_win_app_names(unsigned long pid, char exe[CB_APP_NAME], char title[CB_APP_NAME]);

#endif
