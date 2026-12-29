/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/os.h"
#include "platform/windows/internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct cb_capture
{
    cb_win_video *video;
    cb_win_audio *audio;
    cb_focus_watch *watch;
};

cb_capture *cb_capture_start(const cb_config *cfg, cb_recorder *rec, char *err, size_t errn)
{
    cb_capture *c = calloc(1, sizeof *c);
    if (!c)
        return NULL;
    c->video = cb_win_video_start(cfg, rec, err, errn);
    if (c->video && cfg->n_tracks && !(c->audio = cb_win_audio_start(cfg, rec)))
        snprintf(err, errn, "cannot start capturing audio");
    if (!c->video || (cfg->n_tracks && !c->audio))
        cb_capture_stop(&c);
    else if (strcmp(cfg->game_folders, "off") || cb_name_wants_focus(cfg->name))
        c->watch = cb_focus_watch_start(cfg);
    return c;
}

void cb_capture_stop(cb_capture **pc)
{
    cb_capture *c = *pc;
    if (!c)
        return;
    cb_focus_watch_stop(&c->watch);
    cb_win_audio_stop(&c->audio);
    cb_win_video_stop(&c->video);
    free(c);
    *pc = NULL;
}

void cb_capture_reload_pools(cb_capture *c)
{
    if (c->audio)
        cb_win_audio_reload_pools(c->audio);
}

bool cb_capture_last_game(cb_capture *c, cb_focus *f, int64_t *ago)
{
    return c->watch && cb_focus_watch_last(c->watch, f, ago);
}

bool cb_capture_shown(cb_capture *c, int64_t *pictures, int *hz)
{
    return cb_win_video_shown(c->video, pictures, hz);
}

int cb_capture_list_apps(const cb_config *cfg,
                         void (*cb)(const char *, const char *, const char *, int),
                         char *err, size_t errn)
{
    return cb_win_audio_each_app(cfg, cb, err, errn);
}
