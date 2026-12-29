/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The recorder with drawn frames for a screen and silence for sound, for tests/finish.sh. */
#include "core/os.h"
#include "platform/capture.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define W 1280
#define H 720
#define MORE 512 /* the drawing is larger, and moves */

struct cb_capture
{
    cb_recorder *rec;
    const cb_config *cfg;
    cb_thread thread;
    atomic_bool stop;
};

static void *draw(void *arg)
{
    cb_capture *c = arg;
    static float silence[2 * 48000];
    static unsigned drawing[(H + MORE) * (W + MORE)];
    unsigned x = 1;
    for (int i = 0; i < (H + MORE) * (W + MORE); i++)
    {
        x = x * 1664525 + 1013904223;
        drawing[i] = (unsigned)(i % (W + MORE) / 9 ^ i / (W + MORE) / 7) * 0x030507 + (x >> 28) * 0x010101;
    }
    AVFrame *f = av_frame_alloc();
    f->width = W;
    f->height = H;
    f->format = AV_PIX_FMT_BGR0;
    f->colorspace = AVCOL_SPC_RGB;
    f->color_range = AVCOL_RANGE_JPEG;
    if (av_frame_get_buffer(f, 0) < 0)
        abort();
    const int64_t t0 = cb_now_ns();
    for (int i = 0; !c->stop; i++)
    {
        int64_t ts = t0 + i * CB_NS / c->cfg->fps;
        while (cb_now_ns() < ts)
            cb_sleep_ms(1);
        for (int y = 0; y < H; y++)
            memcpy(f->data[0] + y * f->linesize[0], drawing + (y + i * 5 % MORE) * (W + MORE) + i * 11 % MORE, 4 * W);
        cb_recorder_video(c->rec, f, ts);
        for (int t = 0; t < c->cfg->n_tracks; t++)
            cb_recorder_audio(c->rec, t, silence, 48000 / c->cfg->fps, ts);
    }
    av_frame_free(&f);
    return NULL;
}

cb_capture *cb_capture_start(const cb_config *cfg, cb_recorder *rec, char *err, size_t errn)
{
    cb_capture *c = calloc(1, sizeof *c);
    c->rec = rec;
    c->cfg = cfg;
    if (cb_thread_start(&c->thread, draw, c, "drawn"))
        abort();
    return c;
}

void cb_capture_stop(cb_capture **c)
{
    (*c)->stop = true;
    cb_thread_join((*c)->thread);
    free(*c);
    *c = NULL;
}

void cb_capture_reload_pools(cb_capture *c)
{
}

void cb_capture_focus(cb_capture *c, const cb_config *cfg, const cb_pool *games, cb_focus *f)
{
    memset(f, 0, sizeof *f);
}

bool cb_capture_last_game(cb_capture *c, cb_focus *f, int64_t *ago)
{
    return false;
}

bool cb_capture_shown(cb_capture *c, int64_t *pictures, int *hz)
{
    return false;
}

int cb_capture_list_apps(const cb_config *cfg, void (*cb)(const char *, const char *, const char *, int), char *err, size_t errn)
{
    return 0;
}
