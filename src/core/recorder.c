/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/recorder.h"
#include "core/atrack.h"
#include "core/compress.h"
#include "core/mux.h"
#include "core/os.h"
#include "core/venc.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define QUEUE 6
/* Screens are only captured when they change. If no frame shows up this long
 * after one was due, the previous one is encoded again. Being late is
 * harmless, as nobody watches live. */
/* How long a save may wait for the encoder, and for the sound of a source that
 * has just gone silent. */
#define CUT_NS (1200 * 1000000LL)
/* How often to try again to write a clip, on a full disk for example. */
#define RETRY_NS (3 * CB_NS)
/* Pieces shorter than this, from while the screen changed its size, are no clips. */
#define SHORTEST_US 500000
#define REPEAT_AFTER_NS (50 * 1000000LL)

typedef struct
{
    AVFrame *f;
    int64_t slot;
    bool fresh; /* the first one for next_venc */
} qitem;

#define JOBS 8

typedef struct
{
    int id; /* 0: never used */
    cb_save_state state;
    cb_snapshot snap;
    int64_t bytes, asked; /* recorded; when it was asked for */
    int64_t max_bytes;
    char name[121], folder[65]; /* short enough for Windows, which counts whole paths */
    char text[1024];
} save_job;

struct cb_recorder
{
    const cb_config *cfg;
    cb_ring *ring;

    cb_mutex job_lock; /* the next six */
    cb_cond job_wake;
    cb_thread saver;
    save_job jobs[JOBS]; /* by id modulo JOBS; old ones stay for reference */
    int last_id;
    char trouble[600]; /* why the running job is not written yet */
    bool saver_started, job_stop;
    atomic_int progress; /* of the running job, in percent */

    /* Set up by the first video frame, then constant while `ready`. */
    atomic_bool ready;
    cb_venc *venc; /* but this may be exchanged, by the encoding thread, with `lock` held */
    cb_atrack *tracks[CB_MAX_TRACKS];
    int64_t t0;
    cb_thread thread;
    int refused_w, refused_h; /* a size no encoder takes; for the capturing thread */

    cb_mutex lock; /* everything below */
    cb_cond wake;
    qitem q[QUEUE];
    int q_n;
    bool stop;
    cb_venc *next_venc; /* takes over with the first frame in the queue that is `fresh` */
    cb_cond taken_over;
    bool cut_wanted;  /* the next frame shall be one a clip can start with */
    int64_t cut_slot; /* and this one was */
    cb_cond cut_made;

    atomic_bool failed;
    atomic_llong frames, repeated, dropped;
    atomic_int slowest; /* ms */
};

cb_recorder *cb_recorder_new(const cb_config *cfg)
{
    cb_recorder *r = calloc(1, sizeof *r);
    if (!r)
        return NULL;
    r->cfg = cfg;
    r->ring = cb_ring_new(cfg->seconds * 1000000LL, cb_config_max_bytes(cfg));
    if (!r->ring)
    {
        free(r);
        return NULL;
    }
    cb_mutex_init(&r->job_lock);
    cb_cond_init(&r->job_wake);
    cb_mutex_init(&r->lock);
    cb_cond_init(&r->wake);
    cb_cond_init(&r->cut_made);
    cb_cond_init(&r->taken_over);
    return r;
}

void cb_recorder_finish(cb_recorder *r)
{
    if (!r->saver_started)
        return;
    cb_lock(&r->job_lock);
    r->job_stop = true;
    cb_signal(&r->job_wake);
    cb_unlock(&r->job_lock);
    cb_thread_join(r->saver);
    r->saver_started = false;
}

int cb_recorder_slowest(cb_recorder *r)
{
    return atomic_exchange(&r->slowest, 0);
}

void cb_recorder_free(cb_recorder **pr)
{
    cb_recorder *r = *pr;
    if (!r)
        return;
    cb_recorder_finish(r);
    if (r->ready)
    {
        cb_lock(&r->lock);
        r->stop = true;
        cb_signal(&r->wake);
        cb_unlock(&r->lock);
        cb_thread_join(r->thread);
    }
    for (int i = 0; i < r->q_n; i++)
        av_frame_free(&r->q[i].f);
    for (int i = 0; i < CB_MAX_TRACKS; i++)
        cb_atrack_free(&r->tracks[i]);
    cb_venc_free(&r->venc);
    cb_venc_free(&r->next_venc);
    cb_ring_free(&r->ring);
    cb_mutex_destroy(&r->job_lock);
    cb_cond_destroy(&r->job_wake);
    cb_mutex_destroy(&r->lock);
    cb_cond_destroy(&r->wake);
    cb_cond_destroy(&r->cut_made);
    cb_cond_destroy(&r->taken_over);
    free(r);
    *pr = NULL;
}

void cb_recorder_fail(cb_recorder *r, const char *why)
{
    if (!atomic_exchange(&r->failed, true))
        LOGE("%s", why);
}

bool cb_recorder_failed(cb_recorder *r)
{
    return r->failed;
}

static int64_t slot_time(const cb_recorder *r, int64_t slot)
{
    return r->t0 + av_rescale(slot, CB_NS, r->cfg->fps);
}

static int encode(cb_recorder *r, AVFrame *f, int64_t slot)
{
    cb_lock(&r->lock);
    bool cut = r->cut_wanted;
    if (cut)
    {
        r->cut_wanted = false;
        r->cut_slot = slot;
        cb_signal(&r->cut_made);
    }
    cb_unlock(&r->lock);
    r->frames++;
    int64_t t = cb_now_ns();
    int e = cb_venc_encode(r->venc, f, slot, cut, r->ring), ms = (int)((cb_now_ns() - t) / 1000000);
    if (ms > r->slowest)
        r->slowest = ms;
    return e;
}

/* The screen has another size now, and the encoder for that is ready. */
static int take_over(cb_recorder *r)
{
    int e = cb_venc_encode(r->venc, NULL, 0, false, r->ring);
    cb_lock(&r->lock);
    cb_venc *old = r->venc;
    r->venc = r->next_venc;
    r->next_venc = NULL;
    cb_signal(&r->taken_over);
    cb_unlock(&r->lock);
    cb_venc_free(&old);
    return e;
}

/* Frames left out, and what took so long: the work before, or waking up from `waited` on.
 * Once in ten seconds is enough for the log of a computer that never keeps up. */
static void fell_behind(cb_recorder *r, int n, int64_t work, int64_t waited, int64_t *told)
{
    int64_t now = cb_now_ns();
    r->dropped += n;
    if (*told && now - *told < 10 * CB_NS)
        return;
    *told = now;
    LOGW("fell behind; skipped %d frames (the ones before took %d ms, then %d ms until it went on)",
         n, (int)(work / 1000000), (int)((now - waited) / 1000000));
}

/* Puts frames on a constant frame rate grid and encodes them. */
static void *encode_thread(void *arg)
{
    cb_recorder *r = arg;
    AVFrame *cur = NULL; /* what the screen currently shows */
    int64_t last = -1;   /* last slot encoded */
    int64_t began = cb_now_ns(), work = 0, told = 0;
    cb_thread_urgent();

    for (;;)
    {
        qitem it = { 0 };
        bool stop;
        int64_t waited = cb_now_ns();
        work = waited - began;
        cb_lock(&r->lock);
        int64_t deadline = cur ? slot_time(r, last + 1) + REPEAT_AFTER_NS : INT64_MAX;
        while (!r->stop && !r->q_n && cb_now_ns() < deadline)
            cb_wait_until(&r->wake, &r->lock, deadline);
        stop = r->stop;
        if (r->q_n)
        {
            it = r->q[0];
            memmove(r->q, r->q + 1, --r->q_n * sizeof *r->q);
        }
        cb_unlock(&r->lock);
        began = cb_now_ns();
        if (stop)
        {
            av_frame_free(&it.f);
            break;
        }

        int64_t upto = it.f ? it.slot : last + 1;
        /* Cannot keep up (or the machine slept): leave a hole, the players
         * will hold the picture, rather than fall further behind. */
        int64_t oldest = av_rescale(cb_now_ns() - r->t0, r->cfg->fps, CB_NS) - r->cfg->fps;
        if (last + 1 < oldest && oldest <= upto)
        {
            fell_behind(r, (int)(oldest - last - 1), work, waited, &told);
            last = oldest - 1;
        }
        else if (!it.f && upto < oldest)
        {
            fell_behind(r, (int)(oldest - last - 1), work, waited, &told);
            last = oldest - 1;
            upto = oldest;
        }

        int e = 0;
        while (cur && e >= 0 && last + 1 < upto + !it.f)
        {
            e = encode(r, cur, ++last);
            r->repeated++;
        }
        if (it.f)
        {
            av_frame_free(&cur);
            cur = it.f;
            if (it.fresh && e >= 0)
                e = take_over(r);
            /* Two frames in one slot: the newer one may still fill the next. */
            if (it.slot > last && e >= 0)
            {
                last = it.slot;
                e = encode(r, cur, last);
            }
        }
        if (e < 0)
        {
            char msg[160];
            snprintf(msg, sizeof msg, "video encoder failed: %s", av_err2str(e));
            cb_recorder_fail(r, msg);
            break;
        }
        int64_t now = cb_now_ns();
        for (int i = 0; i < r->cfg->n_tracks; i++)
            cb_atrack_tick(r->tracks[i], now);
    }
    av_frame_free(&cur);
    return NULL;
}

static int begin(cb_recorder *r, const AVFrame *f)
{
    r->venc = cb_venc_open(r->cfg, f->width, f->height, f->format);
    if (!r->venc)
        return cb_recorder_fail(r, "could not start video encoding"), -1;
    r->t0 = cb_now_ns(); /* opening a GPU encoder can take a while */
    for (int i = 0; i < r->cfg->n_tracks; i++)
    {
        r->tracks[i] = cb_atrack_open(r->cfg, i + 1, r->t0, r->ring);
        if (!r->tracks[i])
            return cb_recorder_fail(r, "could not start audio encoding"), -1;
    }
    if (cb_thread_start(&r->thread, encode_thread, r, "encode"))
        return cb_recorder_fail(r, "could not start a thread"), -1;
    const AVCodecContext *x = cb_venc_ctx(r->venc);
    LOGI("recording %dx%d at %d fps with %s, keeping the last %d s in memory",
         x->width, x->height, r->cfg->fps, cb_venc_name(r->venc), r->cfg->seconds);
    r->ready = true;
    return 0;
}

/* An encoder for another size, or NULL if it stays with the one there is. */
static cb_venc *other_size(cb_recorder *r, const AVFrame *in)
{
    if (cb_venc_fits(r->venc, in->width, in->height) ||
        (in->width == r->refused_w && in->height == r->refused_h))
        return NULL;
    cb_venc *v = cb_venc_open(r->cfg, in->width, in->height, in->format);
    if (v)
    {
        LOGI("the screen has %dx%d now; recording that with %s", in->width, in->height, cb_venc_name(v));
        r->refused_w = r->refused_h = 0;
        return v;
    }
    LOGW("the screen has %dx%d now, which cannot be recorded as it is; scaling it", in->width, in->height);
    r->refused_w = in->width;
    r->refused_h = in->height;
    return NULL;
}

void cb_recorder_video(cb_recorder *r, const AVFrame *in, int64_t ts)
{
    if (r->failed || (!r->ready && begin(r, in) < 0))
        return;

    ts = FFMAX(ts, r->t0);
    cb_venc *next = other_size(r, in);
    AVFrame *f = av_frame_alloc();
    int e = f ? cb_venc_convert(next ? next : r->venc, in, f) : AVERROR(ENOMEM);
    if (e < 0)
    {
        char msg[160];
        snprintf(msg, sizeof msg, "could not convert a video frame: %s", av_err2str(e));
        cb_recorder_fail(r, msg);
        av_frame_free(&f);
        cb_venc_free(&next);
        return;
    }
    qitem it = { f, av_rescale(ts - r->t0, r->cfg->fps, CB_NS), next != NULL };
    AVFrame *drop = NULL;
    cb_lock(&r->lock);
    if (r->q_n == QUEUE)
    {
        drop = r->q[0].f;
        memmove(r->q, r->q + 1, --r->q_n * sizeof *r->q);
        r->dropped++;
    }
    r->q[r->q_n++] = it;
    r->next_venc = next;
    cb_signal(&r->wake);
    /* Until then this one frame must not be dropped, nor the old encoder used here. */
    while (r->next_venc && !r->failed)
        cb_wait_until(&r->taken_over, &r->lock, cb_now_ns() + CB_NS / 10);
    cb_unlock(&r->lock);
    av_frame_free(&drop);
}

void cb_recorder_audio(cb_recorder *r, int track, const float *s, int n, int64_t ts)
{
    if (!r->ready || r->failed)
        return;
    int e = cb_atrack_push(r->tracks[track], s, n, ts);
    if (e < 0)
    {
        char msg[160];
        snprintf(msg, sizeof msg, "audio encoder failed: %s", av_err2str(e));
        cb_recorder_fail(r, msg);
    }
}

static int pick_path(const cb_config *c, const save_job *j, const char *dir, char *out, size_t n)
{
#ifdef _WIN32
    const char *slash = strchr(dir, '\\') ? "\\" : "/";
#else
    const char *slash = "/";
#endif
    char sub[600];
    int e = cb_mkdir_p(dir);
    if (e < 0)
        return e;
    snprintf(sub, sizeof sub, "%s", dir);
    if (*j->folder)
    {
        snprintf(sub, sizeof sub, "%s%s%s", dir, slash, j->folder);
        if (cb_mkdir_p(sub) < 0 || !cb_dir_writable(sub))
        {
            LOGW("cannot write to %s; using the folder above", sub);
            snprintf(sub, sizeof sub, "%s", dir);
        }
    }
    /* A name without the time is taken often, and the footage is only here. */
    for (int i = 1; i < 100000; i++)
    {
        char suffix[8] = "";
        if (i > 1)
            snprintf(suffix, sizeof suffix, "_%d", i);
        if (snprintf(out, n, "%s%s%s%s.%s", sub, slash, j->name, suffix, c->container) >= (int)n)
            return -ENAMETOOLONG;
        if (!cb_exists(out))
            return 0;
    }
    return -EEXIST;
}

static int write_clip(cb_recorder *r, save_job *j, const cb_mux_stream *st, int n_st,
                      const char *dir)
{
    char path[800] = "";
    int64_t t = cb_now_ns();
    int e = pick_path(r->cfg, j, dir, path, sizeof path);
    if (e < 0)
        snprintf(j->text, sizeof j->text, "cannot write to %s: %s", dir, strerror(-e));
    else if ((e = cb_mux_write(path, r->cfg->container, st, n_st, &j->snap)) < 0)
        snprintf(j->text, sizeof j->text, "cannot write %s: %s", path, av_err2str(e));
    else
        snprintf(j->text, sizeof j->text, "%s", path);
    LOGN("clip %d: writing the file %s after %.2f s", j->id, e < 0 ? "failed" : "was done", (double)(cb_now_ns() - t) / 1e9);
    return e;
}

/* The buffer has let go of the footage, so this is the last of it: do not give up
 * while a full disk, or one that was unplugged, may yet come back. */
static int write_clip_somehow(cb_recorder *r, save_job *j, const cb_mux_stream *st, int n_st)
{
    char dir[512];
    int e = write_clip(r, j, st, n_st, r->cfg->dir);
    /* Not for what the system did not report: that would fail every time. */
    for (bool first = true; e < 0 && e > -4096 && e != AVERROR(EINVAL) && e != AVERROR(ENOMEM);
         first = false)
    {
        if (first)
            LOGW("%s; keeping the clip in memory and trying again", j->text);
        cb_lock(&r->job_lock);
        snprintf(r->trouble, sizeof r->trouble, "%.*s", (int)sizeof r->trouble - 1, j->text);
        int64_t until = cb_now_ns() + RETRY_NS;
        while (!r->job_stop && cb_now_ns() < until)
            cb_wait_until(&r->job_wake, &r->job_lock, until);
        bool stop = r->job_stop;
        cb_unlock(&r->job_lock);
        e = write_clip(r, j, st, n_st, r->cfg->dir);
        if (!stop)
            continue;
        cb_default_clip_dir(dir, sizeof dir);
        if (e < 0 && strcmp(dir, r->cfg->dir))
            e = write_clip(r, j, st, n_st, dir);
        break;
    }
    cb_lock(&r->job_lock);
    r->trouble[0] = 0;
    cb_unlock(&r->job_lock);
    return e;
}

static int write_part(cb_recorder *r, save_job *j)
{
    const cb_config *c = r->cfg;
    int64_t t = cb_now_ns();
    int n_st = c->n_tracks + 1, e;
    cb_mux_stream st[CB_MAX_TRACKS + 1] = { { cb_snapshot_enc(&j->snap), "video" } };
    for (int i = 0; i < c->n_tracks; i++)
        st[i + 1] = (cb_mux_stream){ cb_atrack_ctx(r->tracks[i]), c->tracks[i].name };
    cb_mux_stream orig[CB_MAX_TRACKS + 1];
    memcpy(orig, st, sizeof st);

    bool copy = !strcmp(c->save_codec, "copy");
    int64_t before = cb_snapshot_size(&j->snap);
    /* Video editors want a constant frame rate, which compressing sees to. */
    bool holes = copy && cb_snapshot_has_holes(&j->snap);
    if (holes)
        LOGI("the computer could not keep up while recording this clip; compressing it to fill the gaps");
    if (!copy || holes || (j->max_bytes && before > j->max_bytes))
    {
        const char *codec = !copy                                   ? c->save_codec
                          : st[0].enc->codec_id == AV_CODEC_ID_AV1  ? "av1"
                          : st[0].enc->codec_id == AV_CODEC_ID_HEVC ? "hevc"
                                                                    : "h264";
        cb_compress_opts o = { codec, c->save_quality, c->save_effort, c->save_passes, j->max_bytes };
        e = cb_compress(&j->snap, st, n_st, &o, &r->progress, j->text, sizeof j->text);
        /* The footage has left the buffer: a large clip beats none at all. */
        if (e < 0)
            LOGW("%s; saving the clip as it was recorded", j->text);
    }

    e = write_clip_somehow(r, j, st, n_st);
    if (e < 0)
        LOGE("%s", j->text);
    else
        LOGI("saved %s: %.1f MB, from %.1f MB in memory, in %.1f s", j->text,
             cb_snapshot_size(&j->snap) / 1e6, before / 1e6, (cb_now_ns() - t) / 1e9);
    for (int i = 0; i < n_st; i++)
        if (st[i].enc != orig[i].enc)
            avcodec_free_context((AVCodecContext **)&st[i].enc);
    return e;
}

/* Runs without job_lock; only this thread touches a job that is running. A video has
 * one size, so if the screen's changed, as old games make it do, each gets a clip. */
static int run_job(cb_recorder *r, save_job *j)
{
    char text[sizeof j->text] = "";
    int64_t longest = -1;
    int failed = 0;
    for (;;)
    {
        cb_snapshot rest;
        int split = cb_snapshot_split(&j->snap, &rest);
        int64_t us = cb_snapshot_us(&j->snap);
        if (split > 0)
            LOGN("clip %d: the screen changed its size; the first %.1f s are a file of their own", j->id, (double)us / 1e6);
        if (split < 0)
        {
            snprintf(j->text, sizeof j->text, "out of memory");
            LOGE("%s", j->text);
        }
        /* The last one always, as the next clip goes on where it ends. */
        int e = split < 0                       ? split
              : split == 0 || us >= SHORTEST_US ? write_part(r, j)
                                                : 1;
        cb_snapshot_free(&j->snap);
        if (e < 0 || (!failed && e == 0 && us > longest))
        {
            snprintf(text, sizeof text, "%s", j->text);
            longest = us;
        }
        if (e < 0)
            failed = e;
        if (split <= 0)
            break;
        j->snap = rest;
    }
    snprintf(j->text, sizeof j->text, "%s", text);
    return failed;
}

static void *save_thread(void *arg)
{
    cb_recorder *r = arg;
    cb_thread_background(false);
    cb_lock(&r->job_lock);
    for (int next = 1;;)
    {
        if (next > r->last_id)
        {
            if (r->job_stop)
                break;
            cb_wait_until(&r->job_wake, &r->job_lock, cb_now_ns() + 60 * CB_NS);
            continue;
        }
        save_job *j = &r->jobs[next++ % JOBS];
        j->state = CB_SAVE_RUNNING;
        r->progress = 0;
        /* Waiting clips fill the memory. */
        bool hurry = next <= r->last_id || r->job_stop;
        int waiting = r->last_id - j->id;
        cb_unlock(&r->job_lock);
        cb_thread_background(hurry);
        int64_t t = cb_now_ns();
        LOGN("clip %d: it is its turn after %.1f s; %d more waiting; %d threads for it%s", j->id, (double)(t - j->asked) / 1e9, waiting,
             cb_background_threads(), r->job_stop ? "; Trophy is to end after them" : "");
        int e = run_job(r, j);
        int64_t done = cb_now_ns();
        cb_trim_memory();
        LOGN("clip %d: %s after %.1f s of work, %.1f s after it was asked for; giving back its memory took %.0f ms", j->id,
             e < 0 ? "failed" : "finished", (double)(done - t) / 1e9, (double)(done - j->asked) / 1e9, (double)(cb_now_ns() - done) / 1e6);
        cb_lock(&r->job_lock);
        j->state = e < 0 ? CB_SAVE_FAILED : CB_SAVE_DONE;
    }
    cb_unlock(&r->job_lock);
    return NULL;
}

/* Ends the clip before the next frame, so that the one after it can start with
 * that very frame. Its time, or CB_RING_ALL if that does not
 * work out; clips overlap then. */
static int64_t cut(cb_recorder *r)
{
    int64_t deadline = cb_now_ns() + CUT_NS;
    cb_lock(&r->lock);
    r->cut_slot = -1;
    r->cut_wanted = true;
    while (r->cut_slot < 0 && cb_now_ns() < deadline)
        cb_wait_until(&r->cut_made, &r->lock, deadline);
    int64_t slot = r->cut_slot;
    cb_unlock(&r->lock);
    int64_t us = slot < 0 ? CB_RING_ALL
                          : cb_ring_wait_key(r->ring, av_rescale(slot, AV_TIME_BASE, r->cfg->fps), r->cfg->n_tracks + 1, deadline);
    if (us == CB_RING_ALL)
        LOGW("could not cut the recording exactly; the next clip will repeat the end of this one");
    return us;
}

/* Notes that begin with "clip N: ", and those in health.c, are made into tables by report.cpp:
 * change both. */
static int save(cb_recorder *r, const cb_save_opts *o, char *err, size_t errn)
{
    int id = -1, e;
    int64_t asked = cb_now_ns();
    if (!r->ready)
    {
        snprintf(err, errn, "nothing recorded yet");
        return -1;
    }
    /* Find out about an unusable directory while the footage is still safe. */
    if ((e = cb_mkdir_p(r->cfg->dir)) < 0 || !cb_dir_writable(r->cfg->dir))
    {
        snprintf(err, errn, "cannot write to %s: %s", r->cfg->dir, strerror(e < 0 ? -e : EACCES));
        return -1;
    }
    int64_t end = r->cfg->discard ? cut(r) : CB_RING_ALL;
    cb_lock(&r->job_lock);
    save_job *j = &r->jobs[(r->last_id + 1) % JOBS];
    if (j->state == CB_SAVE_WAITING || j->state == CB_SAVE_RUNNING)
    {
        snprintf(err, errn, "%d saves are already waiting", JOBS);
        goto out;
    }
    if (!r->saver_started && cb_thread_start(&r->saver, save_thread, r, "save"))
    {
        snprintf(err, errn, "could not start a thread");
        goto out;
    }
    r->saver_started = true;

    int secs = o->seconds > 0 && o->seconds < r->cfg->seconds ? o->seconds : r->cfg->seconds;
    int mb = o->max_mb ? o->max_mb : r->cfg->save_mb;
    memset(j, 0, sizeof *j);
    e = cb_ring_snapshot(r->ring, secs * 1000000LL, end, &j->snap);
    if (e < 0)
    {
        snprintf(err, errn, e == AVERROR(EAGAIN) ? "nothing recorded yet" : "out of memory");
        goto out;
    }
    if (r->cfg->discard)
        cb_ring_discard(r->ring, &j->snap);
    struct tm now;
    cb_local_time(&now);
    cb_name_expand(r->cfg->name, &now, &o->focus, j->name, sizeof j->name);
    if (strcmp(r->cfg->game_folders, "off"))
        cb_name_clean(!strcmp(r->cfg->game_folders, "app") ? o->focus.app : o->focus.game,
                      j->folder, sizeof j->folder);
    j->max_bytes = mb > 0 ? mb * 1000000LL : 0;
    j->bytes = cb_snapshot_size(&j->snap);
    j->asked = asked;
    j->state = CB_SAVE_WAITING;
    id = j->id = ++r->last_id;
    int before = 0;
    for (int i = 0; i < JOBS; i++)
        before += i != id % JOBS && (r->jobs[i].state == CB_SAVE_WAITING || r->jobs[i].state == CB_SAVE_RUNNING);
    LOGN("clip %d: asked for; %.1f s, %.0f MB in memory, at most %d MB as a file; %d before it; cutting took %.0f ms; called '%s' in '%s'", id,
         (double)cb_snapshot_us(&j->snap) / 1e6, (double)j->bytes / 1e6, mb > 0 ? mb : 0, before, (double)(cb_now_ns() - asked) / 1e6, j->name,
         j->folder);
    cb_signal(&r->job_wake);
out:
    cb_unlock(&r->job_lock);
    return id;
}

int cb_recorder_save(cb_recorder *r, const cb_save_opts *o, char *err, size_t errn)
{
    int id = save(r, o, err, errn);
    if (id < 0)
        LOGW("a clip was not saved: %s", err);
    return id;
}

cb_save_state cb_recorder_save_state(cb_recorder *r, int id, int *progress, char *text, size_t n)
{
    cb_save_state s = CB_SAVE_UNKNOWN;
    *progress = 0;
    text[0] = 0;
    cb_lock(&r->job_lock);
    save_job *j = id > 0 ? &r->jobs[id % JOBS] : NULL;
    if (j && j->id == id)
    {
        s = j->state;
        if (s == CB_SAVE_RUNNING)
            *progress = r->progress;
        snprintf(text, n, "%s", s == CB_SAVE_RUNNING ? r->trouble : j->text);
    }
    cb_unlock(&r->job_lock);
    return s;
}

int cb_recorder_saving(cb_recorder *r)
{
    int n = 0;
    cb_lock(&r->job_lock);
    for (int i = 0; i < JOBS; i++)
        n += r->jobs[i].state == CB_SAVE_WAITING || r->jobs[i].state == CB_SAVE_RUNNING;
    cb_unlock(&r->job_lock);
    return n;
}

static int decode(AVCodecContext *d, const AVPacket *p, AVFrame *f, int *good)
{
    int bad = avcodec_send_packet(d, p) < 0, r;
    while ((r = avcodec_receive_frame(d, f)) >= 0)
    {
        if (f->decode_error_flags || (f->flags & AV_FRAME_FLAG_CORRUPT))
            bad++;
        else
            ++*good;
        av_frame_unref(f);
    }
    return bad + (r != AVERROR(EAGAIN) && r != AVERROR_EOF);
}

int cb_recorder_check(cb_recorder *r)
{
    cb_snapshot s;
    if (cb_ring_snapshot(r->ring, 2000000, CB_RING_ALL, &s) < 0)
        return -1;
    const AVCodecContext *from = cb_snapshot_enc(&s);
    const AVCodec *codec = from ? avcodec_find_decoder(from->codec_id) : NULL;
    AVCodecContext *d = codec ? avcodec_alloc_context3(codec) : NULL;
    AVCodecParameters *par = avcodec_parameters_alloc();
    AVFrame *f = av_frame_alloc();
    int bad = 0, good = 0;
    bool ok = d && par && f && avcodec_parameters_from_context(par, from) >= 0 &&
              avcodec_parameters_to_context(d, par) >= 0;
    if (ok)
    {
        d->thread_count = 2;
        d->err_recognition = AV_EF_EXPLODE;
        ok = avcodec_open2(d, codec, NULL) >= 0;
    }
    for (int i = 0; ok && i < s.n; i++)
        if (s.pkts[i]->stream_index == 0 && cb_packet_enc(s.pkts[i]) == from)
            bad += decode(d, s.pkts[i], f, &good);
    if (ok)
        bad += decode(d, NULL, f, &good);
    av_frame_free(&f);
    avcodec_parameters_free(&par);
    avcodec_free_context(&d);
    cb_snapshot_free(&s);
    return bad || good ? bad : -1;
}

void cb_recorder_status(cb_recorder *r, cb_status *s)
{
    memset(s, 0, sizeof *s);
    cb_ring_get_stats(r->ring, &s->ring);
    if (r->ready)
    {
        cb_lock(&r->lock);
        s->encoder = cb_venc_name(r->venc);
        s->d3d11 = cb_venc_d3d11(r->venc);
        s->width = cb_venc_ctx(r->venc)->width;
        s->height = cb_venc_ctx(r->venc)->height;
        cb_unlock(&r->lock);
    }
    s->frames = r->frames;
    s->repeated = r->repeated;
    s->dropped = r->dropped;
    cb_lock(&r->job_lock);
    s->last_id = r->last_id;
    for (int i = 0; i < JOBS; i++)
        if (r->jobs[i].state == CB_SAVE_WAITING || r->jobs[i].state == CB_SAVE_RUNNING)
        {
            s->saving++;
            s->saving_bytes += r->jobs[i].bytes;
        }
    strcpy(s->trouble, r->trouble);
    cb_unlock(&r->job_lock);
}
