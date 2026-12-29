/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/os.h"
#include "platform/linux/internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct cb_capture
{
    cb_recorder *rec;
    struct pw_thread_loop *loop;
    struct pw_context *ctx;
    struct pw_core *core;   /* the user's PipeWire: audio */
    struct pw_core *remote; /* the portal's restricted one: video */
    struct spa_hook core_listener;
    bool listening;
    cb_kms *kms; /* video comes from here, or from the portal */
    cb_portal *portal;
    cb_pw_video *video;
    cb_pw_audio *audio;
    cb_focus_watch *watch;
    int sync_seq;
    bool synced;
};

static void on_core_error(void *ud, uint32_t id, int seq, int res, const char *msg)
{
    cb_capture *c = ud;
    if (id == PW_ID_CORE && res == -EPIPE)
    {
        if (c->rec)
            cb_recorder_fail(c->rec, "lost the connection to PipeWire");
    }
    else
    { /* e.g. an application quit while we were linking to it */
        LOGD("pipewire: object %u: %s", id, msg);
    }
    pw_thread_loop_signal(c->loop, false);
}

static void on_core_done(void *ud, uint32_t id, int seq)
{
    cb_capture *c = ud;
    if (id == PW_ID_CORE && seq == c->sync_seq)
    {
        c->synced = true;
        pw_thread_loop_signal(c->loop, false);
    }
}

static const struct pw_core_events core_events = {
    PW_VERSION_CORE_EVENTS,
    .error = on_core_error,
    .done = on_core_done,
};

/* Connects to PipeWire; returns with the loop running and locked. */
static cb_capture *open_pipewire(cb_recorder *rec, char *err, size_t errn)
{
    pw_init(NULL, NULL);
    LOGN("PipeWire %s", pw_get_library_version());
    cb_capture *c = calloc(1, sizeof *c);
    if (!c)
        return NULL;
    c->rec = rec;
    c->loop = pw_thread_loop_new("pipewire", NULL);
    if (c->loop)
        c->ctx = pw_context_new(pw_thread_loop_get_loop(c->loop), NULL, 0);
    if (!c->ctx || pw_thread_loop_start(c->loop) < 0)
    {
        snprintf(err, errn, "cannot set up PipeWire");
        cb_capture_stop(&c);
        return NULL;
    }
    pw_thread_loop_lock(c->loop);
    c->core = pw_context_connect(c->ctx, NULL, 0);
    if (!c->core)
    {
        snprintf(err, errn, "cannot connect to PipeWire: %s", strerror(errno));
        pw_thread_loop_unlock(c->loop);
        cb_capture_stop(&c);
        return NULL;
    }
    pw_core_add_listener(c->core, &c->core_listener, &core_events, c);
    c->listening = true;
    return c;
}

cb_capture *cb_capture_start(const cb_config *cfg, cb_recorder *rec, char *err, size_t errn)
{
    cb_portal *portal = NULL;
    int fd = -1;
    uint32_t node = PW_ID_ANY;
    cb_kms *kms = NULL;
    if (!*cfg->pw_target && strcmp(cfg->capture, "portal"))
    {
        kms = cb_kms_start(cfg, rec, err, errn);
        if (!kms && !strcmp(cfg->capture, "driver"))
            return NULL;
        if (!kms)
            LOGI("%s; asking the desktop for a screen instead", err);
    }
    if (!kms && !*cfg->pw_target &&
        !(portal = cb_portal_open(cfg->cursor, &fd, &node, err, errn)))
        return NULL;

    cb_capture *c = open_pipewire(rec, err, errn);
    if (!c)
    {
        if (fd >= 0)
            close(fd);
        cb_portal_close(&portal);
        cb_kms_stop(&kms);
        return NULL;
    }
    c->portal = portal;
    c->kms = kms;
    struct pw_core *vcore = c->core;
    if (fd >= 0) /* takes over fd */
        vcore = c->remote = pw_context_connect_fd(c->ctx, fd, NULL, 0);
    if (vcore && !kms)
        c->video = cb_pw_video_start(vcore, cfg, rec, node, cfg->pw_target);
    if ((c->video || kms) && cfg->n_tracks)
        c->audio = cb_pw_audio_start(c->core, cfg, rec);
    bool ok = (c->video || kms) && (c->audio || !cfg->n_tracks);
    pw_thread_loop_unlock(c->loop);
    if (!ok)
    {
        snprintf(err, errn, "cannot start capturing from PipeWire");
        cb_capture_stop(&c);
    }
    else if (strcmp(cfg->game_folders, "off") || cb_name_wants_focus(cfg->name))
    {
        c->watch = cb_focus_watch_start(cfg);
    }
    return c;
}

void cb_capture_stop(cb_capture **pc)
{
    cb_capture *c = *pc;
    if (!c)
        return;
    cb_focus_watch_stop(&c->watch);
    cb_kms_stop(&c->kms);
    if (c->loop)
    {
        pw_thread_loop_lock(c->loop);
        cb_pw_video_stop(&c->video);
        cb_pw_audio_stop(&c->audio);
        if (c->listening)
            spa_hook_remove(&c->core_listener);
        if (c->remote)
            pw_core_disconnect(c->remote);
        if (c->core)
            pw_core_disconnect(c->core);
        pw_thread_loop_unlock(c->loop);
        pw_thread_loop_stop(c->loop);
        if (c->ctx)
            pw_context_destroy(c->ctx);
        pw_thread_loop_destroy(c->loop);
    }
    cb_portal_close(&c->portal);
    free(c);
    pw_deinit();
    *pc = NULL;
}

void cb_capture_reload_pools(cb_capture *c)
{
    if (!c->audio)
        return;
    pw_thread_loop_lock(c->loop);
    cb_pw_audio_reload_pools(c->audio);
    pw_thread_loop_unlock(c->loop);
}

void cb_capture_focus(cb_capture *c, const cb_config *cfg, const cb_pool *games, cb_focus *f)
{
    memset(f, 0, sizeof *f);
    if (cb_desktop_focus(cfg, games, f) || !c->audio)
        return;
    pw_thread_loop_lock(c->loop);
    cb_pw_audio_game(c->audio, games, f);
    pw_thread_loop_unlock(c->loop);
}

bool cb_capture_last_game(cb_capture *c, cb_focus *f, int64_t *ago)
{
    return c->watch && cb_focus_watch_last(c->watch, f, ago);
}

int cb_capture_list_apps(const cb_config *cfg, void (*cb)(const char *, const char *, const char *, int),
                         char *err, size_t errn)
{
    cb_capture *c = open_pipewire(NULL, err, errn);
    if (!c)
        return -1;
    c->audio = cb_pw_audio_start(c->core, cfg, NULL);
    /* The first round trip announces the nodes, the second their details. */
    for (int i = 0; i < 2 && c->audio; i++)
    {
        c->synced = false;
        c->sync_seq = pw_core_sync(c->core, PW_ID_CORE, 0);
        while (!c->synced && pw_thread_loop_timed_wait(c->loop, 2) == 0)
            ;
    }
    if (c->audio)
        cb_pw_audio_each_app(c->audio, cb);
    pw_thread_loop_unlock(c->loop);
    cb_capture_stop(&c);
    return 0;
}
