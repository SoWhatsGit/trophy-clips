/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/recorder.h"
#include "core/atrack.h"
#include "core/compress.h"
#include "core/decoder.h"
#include "core/mux.h"
#include "core/os.h"
#include "core/park.h"
#include "core/venc.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Frames that wait for the encoder. Drivers stop for 50 to 100 ms now and then while a game
 * keeps the graphics card busy, so half a second should fit, but not in the card's own memory. */
#define QUEUE 120
#define QUEUE_LEAST 6
#define QUEUE_BYTES (256 << 20) /* only taken while the encoder is behind; on the graphics card see cb_config_card_queue */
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

#define JOBS 48             /* more than can be waiting, with those from before */
#define MOST_FOUND 64       /* another program may be at work on some */
#define MOST_WAITING 16     /* with the one being saved, but not counting those from before */
#define SOON_NS (3 * CB_NS) /* a clip that is done by then is not written to the drive first */

typedef struct
{
    int id; /* 0: never used */
    cb_save_state state;
    cb_snapshot snap;
    int64_t bytes, asked; /* recorded; when it was asked for */
    int64_t max_bytes;
    cb_clip_about about; /* its name and tracks, and how to save it */
    char text[1024];
    cb_snapshot copy; /* to be written to the drive; shares its memory with snap */
    cb_park *park;    /* there it is */
    bool let_go;      /* and only there */
    bool plain;       /* save it as it was recorded */
    int percent;      /* of the usual bitrate */
    bool before;      /* from before Trophy ended, and did not finish it */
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
    bool leaving;        /* the program is to end before they are done */
    atomic_int progress; /* of the running job, in percent */
    cb_thread parker;
    bool parker_started;
    cb_cond park_wake;      /* with job_lock */
    int writing;            /* the id of the clip that is being written there */
    atomic_bool park_stop;  /* it is done already */
    int64_t memory;         /* the most to take, in bytes */
    int64_t card_memory;    /* 0: not known */
    int done, failed_clips; /* since the start, or cb_recorder_close */

    /* Set up by the first video frame, then constant while `ready`. */
    atomic_bool ready;
    cb_venc *venc; /* but this may be exchanged, by the encoding thread, with `lock` held */
    cb_atrack *tracks[CB_MAX_TRACKS];
    int64_t t0;
    cb_thread thread;
    int refused_w, refused_h; /* a size no encoder takes; for the capturing thread */
    bool was_long;            /* the queue; also for that thread */

    cb_mutex lock; /* everything below */
    cb_cond wake;
    qitem q[QUEUE];
    int q_n, q_most;
    int unwaited; /* frames left out since the log told of that */
    int64_t unwaited_told;
    bool stop;
    cb_venc *next_venc; /* takes over with the first frame in the queue that is `fresh` */
    cb_venc *standby;   /* is to be that with the next frame, and to begin with a cut */
    cb_cond taken_over;
    bool cut_wanted;  /* the next frame shall be one a clip can start with */
    bool cut_waits;   /* or the first one of next_venc */
    bool stood_in;    /* the standby has taken over */
    int64_t cut_slot; /* and this one was */
    cb_cond cut_made;

    cb_mutex opening;   /* one encoder at a time */
    atomic_int percent; /* of the bitrate, now; written by the thread that saves */
    atomic_bool failed;
    atomic_llong frames, repeated, dropped;
    atomic_int slowest; /* ms */
    atomic_llong strained;
};

atomic_int cb_recorder_hold_ms, cb_recorder_percent, cb_recorder_tight;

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
    cb_cond_init(&r->park_wake);
    cb_load l;
    cb_load_now(&l);
    cb_config c = *cfg;
    if (!c.quarter_mb)
        cb_config_auto_memory(&c, l.total);
    r->memory = (int64_t)cb_config_most_mb(&c) << 20;
    cb_mutex_init(&r->lock);
    cb_mutex_init(&r->opening);
    r->percent = 100;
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
    cb_signal(&r->park_wake);
    cb_unlock(&r->job_lock);
    cb_thread_join(r->saver);
    cb_lock(&r->job_lock);
    r->saver_started = false;
    cb_signal(&r->park_wake);
    cb_unlock(&r->job_lock);
    if (r->parker_started)
        cb_thread_join(r->parker);
    r->parker_started = false;
}

int64_t cb_recorder_strained(cb_recorder *r)
{
    return r->strained;
}

int cb_recorder_slowest(cb_recorder *r)
{
    return atomic_exchange(&r->slowest, 0);
}

void cb_recorder_close(cb_recorder *r)
{
    if (r->ready)
    {
        cb_lock(&r->lock);
        r->stop = true;
        cb_signal(&r->wake);
        cb_unlock(&r->lock);
        cb_thread_join(r->thread);
        r->ready = false;
    }
    for (int i = 0; i < r->q_n; i++)
        av_frame_free(&r->q[i].f);
    r->q_n = 0;
    cb_venc_free(&r->venc);
    cb_venc_free(&r->next_venc);
    cb_venc_free(&r->standby);
    cb_ring_free(&r->ring);
    /* Waiting clips are on the drive, or soon will be. That is enough now. */
    cb_lock(&r->job_lock);
    if (!r->job_stop)
        r->done = r->failed_clips = 0;
    r->job_stop = true;
    r->memory = 0;
    cb_signal(&r->job_wake);
    cb_signal(&r->park_wake);
    cb_unlock(&r->job_lock);
    cb_trim_memory();
}

void cb_recorder_free(cb_recorder **pr)
{
    cb_recorder *r = *pr;
    if (!r)
        return;
    cb_recorder_close(r);
    cb_recorder_finish(r);
    for (int i = 0; i < CB_MAX_TRACKS; i++) /* clips refer to them */
        cb_atrack_free(&r->tracks[i]);
    cb_mutex_destroy(&r->job_lock);
    cb_cond_destroy(&r->job_wake);
    cb_cond_destroy(&r->park_wake);
    cb_mutex_destroy(&r->lock);
    cb_mutex_destroy(&r->opening);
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
    cb_sleep_ms(atomic_exchange(&cb_recorder_hold_ms, 0));
    int e = cb_venc_encode(r->venc, f, slot, cut, r->ring), ms = (int)((cb_now_ns() - t) / 1000000);
    if (ms > r->slowest)
        r->slowest = ms;
    return e;
}

static cb_venc *open_encoder(cb_recorder *r, const AVFrame *like, int percent)
{
    cb_config c = *r->cfg;
    c.percent = percent;
    cb_lock(&r->opening);
    cb_venc *v = cb_venc_open(&c, like);
    cb_unlock(&r->opening);
    return v;
}

/* The screen has another size now, or the bitrate is to be another, and the encoder for that is ready. */
static int take_over(cb_recorder *r)
{
    int e = cb_venc_encode(r->venc, NULL, 0, false, r->ring);
    cb_lock(&r->lock);
    cb_venc *old = r->venc;
    r->venc = r->next_venc;
    r->next_venc = NULL;
    if (r->cut_waits)
    {
        r->cut_waits = false;
        r->cut_wanted = r->stood_in = true;
    }
    cb_signal(&r->taken_over);
    cb_unlock(&r->lock);
    cb_venc_free(&old);
    return e;
}

/* What the encoding thread left out since the log told of it. */
typedef struct
{
    int n, spared; /* moments that were left out, and frames that would only have repeated the one before */
    int64_t work, asleep, told;
    bool hurry;
} behind;

/* Frames left out, and what took so long: the work before, or waking up from `waited` on. */
static void fell_behind(cb_recorder *r, behind *b, int n, int64_t work, int64_t waited)
{
    r->dropped += n;
    b->n += n;
    b->work = FFMAX(b->work, work);
    b->asleep = FFMAX(b->asleep, cb_now_ns() - waited);
}

/* Once in ten seconds is enough for the log of a computer that never keeps up. */
static void tell_behind(behind *b, bool at_once)
{
    int64_t now = cb_now_ns();
    if ((!b->n && !b->spared) || (b->told && !at_once && now - b->told < 10 * CB_NS))
        return;
    if (b->n)
        LOGW("fell behind; skipped %d frames (the ones before took up to %d ms, and waking up %d ms)",
             b->n, (int)(b->work / 1000000), (int)(b->asleep / 1000000));
    if (b->spared)
        LOGN("the encoder was behind, so %d frames that only repeat the one before were not encoded", b->spared);
    *b = (behind){ .told = now, .hurry = b->hurry };
}

/* The encoder does not keep up. If it is the graphics card's, clips that are being compressed must not take its time by
 * decoding there. With `lock` held. */
static void strain(cb_recorder *r)
{
    if (!(cb_venc_ctx(r->venc)->codec->capabilities & (AV_CODEC_CAP_HARDWARE | AV_CODEC_CAP_HYBRID)))
        return;
    r->strained = cb_now_ns();
    if (cb_decoder_spare())
        LOGN("the graphics card is behind with encoding, so clips are decoded on the processor for now");
}

/* The frames waiting will soon not fit any more. Until most are gone, those in between that only repeat one are left
 * out: a gap shows the frame before for longer, which is the same. Not sooner, as clips should have
 * a constant frame rate, and "Instant" leaves gaps as they are. */
static bool in_a_hurry(cb_recorder *r, behind *b)
{
    cb_lock(&r->lock);
    b->hurry = r->q_n >= (b->hurry ? r->q_most / 4 : FFMAX(r->q_most * 3 / 4, QUEUE_LEAST));
    if (b->hurry)
        strain(r);
    cb_unlock(&r->lock);
    return b->hurry;
}

/* Puts frames on a constant frame rate grid and encodes them. */
static void *encode_thread(void *arg)
{
    cb_recorder *r = arg;
    AVFrame *cur = NULL; /* what the screen currently shows */
    int64_t last = -1;   /* last slot encoded */
    int64_t began = cb_now_ns(), work = 0;
    behind late = { 0 };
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
            fell_behind(r, &late, (int)(oldest - last - 1), work, waited);
            last = oldest - 1;
        }
        else if (!it.f && upto < oldest)
        {
            fell_behind(r, &late, (int)(oldest - last - 1), work, waited);
            last = oldest - 1;
            upto = oldest;
        }
        tell_behind(&late, false);

        int e = 0;
        while (cur && e >= 0 && last + 1 < upto + !it.f)
        {
            if (it.f && in_a_hurry(r, &late))
            {
                late.spared += (int)(upto - last - 1);
                last = upto - 1;
                break;
            }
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
    tell_behind(&late, true);
    av_frame_free(&cur);
    return NULL;
}

static int begin(cb_recorder *r, const AVFrame *f)
{
    r->venc = cb_venc_open(r->cfg, f);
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
    const int most = cb_venc_direct(r->venc) ? (int)cb_config_card_queue(r->card_memory) : QUEUE_BYTES;
    r->q_most = QUEUE_LEAST;
    if (!x->hw_frames_ctx || cb_venc_direct(r->venc))
        r->q_most = av_clip(FFMIN(r->cfg->fps / 2, most / (x->width * x->height * 3 / 2)), QUEUE_LEAST, QUEUE);
    LOGN("up to %d frames may wait for the encoder%s", r->q_most,
         cb_venc_direct(r->venc) ? "; they stay on the graphics card" : "");
    LOGN("Trophy may take %.1f GB of memory for everything, and %d MB of that for the recording; clips that wait make room",
         (double)r->memory / (1 << 30), cb_config_memory_mb(r->cfg, (int)(x->bit_rate / 1000)));
    LOGN("asking the encoder for %d kbit/s, at its peaks for %d", (int)(x->bit_rate / 1000), (int)(x->rc_max_rate / 1000));
    LOGI("recording %dx%d at %d fps with %s, keeping the last %d s in memory",
         x->width, x->height, r->cfg->fps, cb_venc_name(r->venc), r->cfg->seconds);
    r->ready = true;
    return 0;
}

/* An encoder for another size, or NULL if it stays with the one there is. */
static cb_venc *other_size(cb_recorder *r, const AVFrame *in)
{
    if (cb_venc_fits(r->venc, in) ||
        (in->width == r->refused_w && in->height == r->refused_h))
        return NULL;
    cb_venc *v = open_encoder(r, in, r->percent);
    if (v)
    {
        if (in->width == cb_venc_ctx(r->venc)->width && in->height == cb_venc_ctx(r->venc)->height)
            LOGN("frames come in another way now; going on with a new %s", cb_venc_name(v));
        else
            LOGI("the screen has %dx%d now; recording that with %s", in->width, in->height, cb_venc_name(v));
        r->refused_w = r->refused_h = 0;
        return v;
    }
    LOGW("the screen has %dx%d now, which cannot be recorded as it is; scaling it", in->width, in->height);
    r->refused_w = in->width;
    r->refused_h = in->height;
    return NULL;
}

void cb_recorder_card_memory(cb_recorder *r, int64_t bytes)
{
    r->card_memory = bytes;
}

bool cb_recorder_direct(cb_recorder *r)
{
    if (!r->ready)
        return false;
    cb_lock(&r->lock);
    bool direct = cb_venc_direct(r->venc);
    cb_unlock(&r->lock);
    return direct;
}

void cb_recorder_video(cb_recorder *r, const AVFrame *in, int64_t ts)
{
    if (r->failed || (!r->ready && begin(r, in) < 0))
        return;

    ts = FFMAX(ts, r->t0);
    cb_venc *next = other_size(r, in), *unused = NULL;
    cb_lock(&r->lock);
    if (r->standby)
    {
        if (!next && cb_venc_fits(r->venc, in) && cb_venc_fits(r->standby, in))
            next = r->standby;
        else
            unused = r->standby;
        r->standby = NULL;
        r->cut_waits = next && !unused;
        r->cut_wanted = unused != NULL;
    }
    cb_unlock(&r->lock);
    cb_venc_free(&unused);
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
    if (r->q_n >= r->q_most)
    {
        drop = r->q[0].f;
        memmove(r->q, r->q + 1, --r->q_n * sizeof *r->q);
        r->dropped++;
        r->unwaited++;
        strain(r);
    }
    int lost = 0;
    if (r->unwaited && !drop && (!r->unwaited_told || cb_now_ns() - r->unwaited_told > 10 * CB_NS))
    {
        lost = r->unwaited;
        r->unwaited = 0;
        r->unwaited_told = cb_now_ns();
    }
    bool calm = !r->q_n;
    r->q[r->q_n++] = it;
    r->next_venc = next;
    cb_signal(&r->wake);
    /* Until then this one frame must not be dropped, nor the old encoder used here. */
    while (r->next_venc && !r->failed)
        cb_wait_until(&r->taken_over, &r->lock, cb_now_ns() + CB_NS / 10);
    const int waiting = r->q_n;
    cb_unlock(&r->lock);
    av_frame_free(&drop);
    if (lost)
        LOGW("fell behind; %d frames left out, as the encoder took none for too long", lost);
    /* Do not keep the memory of a long queue. */
    if (waiting > QUEUE_LEAST)
        r->was_long = true;
    else if (calm && r->was_long)
    {
        cb_venc_shrink(r->venc);
        r->was_long = false;
    }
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
    if (*j->about.folder)
    {
        snprintf(sub, sizeof sub, "%s%s%s", dir, slash, j->about.folder);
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
        if (snprintf(out, n, "%s%s%s%s.%s", sub, slash, j->about.name, suffix, c->container) >= (int)n)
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

static void as_set_now(const cb_config *c, cb_clip_about *a)
{
    snprintf(a->codec, sizeof a->codec, "%s", c->save_codec);
    snprintf(a->quality, sizeof a->quality, "%s", c->save_quality);
    snprintf(a->effort, sizeof a->effort, "%s", c->save_effort);
    a->passes = c->save_passes;
}

static int write_part(cb_recorder *r, save_job *j)
{
    const cb_clip_about *a = &j->about;
    int64_t t = cb_now_ns();
    int n_st = j->about.n_st, e;
    cb_mux_stream st[CB_MAX_TRACKS + 1];
    memcpy(st, j->about.st, sizeof st);
    st[0].enc = cb_snapshot_enc(&j->snap);
    cb_mux_stream orig[CB_MAX_TRACKS + 1];
    memcpy(orig, st, sizeof st);

    bool copy = !strcmp(a->codec, "copy");
    int64_t before = cb_snapshot_size(&j->snap);
    /* "Instant" is instant: gaps are left as they are, with the frame before shown for longer. Only "Efficient" fills them. */
    const int64_t missing = copy ? cb_snapshot_missing_us(&j->snap) : 0;
    if (missing)
        LOGN("clip %d: %.0f ms are missing in gaps, which stay, as it is saved the way it was recorded", j->id, (double)missing / 1e3);
    if (j->plain)
        LOGW("saving this clip as it was recorded, as Trophy ended several times while compressing it");
    else if (!copy || (j->about.max_bytes && before > j->about.max_bytes))
    {
        const char *codec = !copy                                   ? a->codec
                          : st[0].enc->codec_id == AV_CODEC_ID_AV1  ? "av1"
                          : st[0].enc->codec_id == AV_CODEC_ID_HEVC ? "hevc"
                                                                    : "h264";
        cb_compress_opts o = { codec, a->quality, a->effort, a->passes, a->max_bytes };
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

static bool pending(const save_job *j)
{
    return j->state == CB_SAVE_WAITING || j->state == CB_SAVE_RUNNING;
}

/* Lets go of the memory of clips that wait, the last ones first, while the program takes more than it should: with the
 * recording, the clip at work, and what compressing that needs. */
static bool let_go(cb_recorder *r)
{
    cb_load l;
    cb_load_now(&l);
    const int64_t most = cb_recorder_tight ? 0 : r->memory;
    int64_t over = l.mine + l.mine_swapped - most;
    bool any = false;
    while (over > 0)
    {
        save_job *last = NULL;
        for (int i = 0; i < JOBS; i++)
        {
            save_job *j = &r->jobs[i];
            if (j->state == CB_SAVE_WAITING && j->park && !j->let_go && (!last || j->id > last->id))
                last = j;
        }
        if (!last)
            break;
        cb_park_let_go(&last->snap);
        last->let_go = any = true;
        over -= last->bytes;
        LOGN("clip %d: waits on the drive only, to save %.0f MB of memory; Trophy takes %.0f MB, and should not take more than %.0f", last->id,
             (double)last->bytes / 1e6, (double)(l.mine + l.mine_swapped) / 1e6, (double)most / 1e6);
    }
    return any;
}

/* Puts every clip on the drive until it is done, so that it is not lost if the power goes off. */
static void *park_thread(void *arg)
{
    cb_recorder *r = arg;
    cb_thread_background(false);
    cb_lock(&r->job_lock);
    for (;;)
    {
        if (let_go(r))
        {
            cb_unlock(&r->job_lock);
            cb_trim_memory();
            cb_lock(&r->job_lock);
            continue;
        }
        save_job *j = NULL;
        for (int i = 0; i < JOBS; i++)
            if (pending(&r->jobs[i]) && r->jobs[i].copy.n && (!j || r->jobs[i].id < j->id))
                j = &r->jobs[i];
        int64_t now = cb_now_ns();
        if (!j && r->job_stop && !r->saver_started)
            break;
        if (!j || (!r->leaving && now < j->asked + SOON_NS))
        {
            cb_wait_until(&r->park_wake, &r->job_lock, j ? j->asked + SOON_NS : now + 5 * CB_NS);
            continue;
        }
        cb_snapshot copy = j->copy;
        cb_clip_about about = j->about;
        const int id = r->writing = j->id;
        const int64_t bytes = j->bytes;
        memset(&j->copy, 0, sizeof j->copy);
        r->park_stop = false;
        cb_unlock(&r->job_lock);

        cb_park *park = NULL;
        int e = cb_park_write(&copy, &about, r->cfg->dir, &r->park_stop, &park);
        cb_snapshot_free(&copy);
        if (e >= 0)
            LOGN("clip %d: is on the drive too, until it is done: %.0f MB in %.1f s", id, (double)bytes / 1e6,
                 (double)(cb_now_ns() - now) / 1e9);
        else if (e != AVERROR_EXIT)
            LOGW("clip %d: is only in memory until it is done, as it could not be put on the drive: %s", id, av_err2str(e));
        cb_lock(&r->job_lock);
        r->writing = 0;
        if (j->id == id && pending(j))
            j->park = park;
        else
            cb_park_done(&park);
    }
    cb_unlock(&r->job_lock);
    return NULL;
}

/* It is this clip's turn, so its recording has to be in memory. */
static int fetch(cb_recorder *r, save_job *j)
{
    if (j->before)
    {
        /* Only what crashed Trophy is likely to do so again. Somebody who ends it in the Task Manager still wants a clip that fits. */
        const int tries = cb_park_try(j->park), crashes = cb_park_crashes(j->park);
        if (tries)
            LOGN("clip %d: Trophy was ended while finishing it, tries so far: %d, by a crash of its own: %d", j->id, tries, crashes);
        if (tries >= 6)
        {
            snprintf(j->text, sizeof j->text, "Trophy ended %d times while it was finishing this clip, and leaves it now", tries);
            LOGE("%s", j->text);
            return AVERROR_EXIT;
        }
        j->plain = crashes >= 2 || tries >= 4;
    }
    if (!j->let_go)
        return 0;
    int64_t t = cb_now_ns();
    int e = cb_park_read(&j->snap, j->park);
    if (e < 0)
    {
        snprintf(j->text, sizeof j->text, "cannot read a clip back from the drive: %s", av_err2str(e));
        LOGE("%s", j->text);
        return e;
    }
    LOGN("clip %d: back in memory after %.1f s", j->id, (double)(cb_now_ns() - t) / 1e9);
    cb_lock(&r->job_lock);
    j->bytes = cb_snapshot_size(&j->snap);
    j->let_go = false;
    cb_signal(&r->park_wake); /* others may have to make room for it */
    cb_unlock(&r->job_lock);
    return 0;
}

#define BUSY (-2)

/* Only one program at a time compresses. Its file, or BUSY, or -1 if there can be none. */
static intptr_t take_turn(void)
{
    char dir[1000], path[1100];
    cb_cache_dir(dir, sizeof dir);
    cb_mkdir_p(dir);
    snprintf(path, sizeof path, "%s/.compressing", dir);
    return cb_turn_file(path);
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
        /* One at a time, also if another program still finishes clips of a recording before this one. */
        const bool instant = !strcmp(r->jobs[next % JOBS].about.codec, "copy");
        cb_unlock(&r->job_lock);
        intptr_t turn = instant ? -1 : take_turn();
        cb_lock(&r->job_lock);
        if (r->leaving || turn == BUSY)
        {
            if (turn >= 0)
                cb_big_close(turn);
            cb_wait_until(&r->job_wake, &r->job_lock, cb_now_ns() + CB_NS / 2);
            continue;
        }
        save_job *j = &r->jobs[next++ % JOBS];
        j->state = CB_SAVE_RUNNING;
        r->progress = 0;
        bool hurry = next <= r->last_id;
        int waiting = r->last_id - j->id;
        cb_unlock(&r->job_lock);
        cb_thread_background(hurry);
        int64_t t = cb_now_ns();
        LOGN("clip %d: it is its turn after %.1f s; %d more waiting; %d threads for it%s", j->id, (double)(t - j->asked) / 1e9, waiting,
             cb_background_threads(), r->job_stop ? "; the recording has ended" : "");
        int e = fetch(r, j);
        if (e >= 0)
            e = run_job(r, j);
        int64_t done = cb_now_ns();
        cb_snapshot_free(&j->snap); /* before giving back, or it stays */
        cb_trim_memory();
        LOGN("clip %d: %s after %.1f s of work, %.1f s after it was asked for; giving back its memory took %.0f ms", j->id,
             e < 0 ? "failed" : "finished", (double)(done - t) / 1e9, (double)(done - j->asked) / 1e9, (double)(cb_now_ns() - done) / 1e6);
        cb_lock(&r->job_lock);
        j->state = e < 0 ? CB_SAVE_FAILED : CB_SAVE_DONE;
        ++*(e < 0 ? &r->failed_clips : &r->done);
        cb_snapshot copy = j->copy;
        cb_park *park = j->park;
        memset(&j->copy, 0, sizeof j->copy);
        memset(&j->about, 0, sizeof j->about);
        j->park = NULL;
        if (r->writing == j->id)
            r->park_stop = true;
        cb_unlock(&r->job_lock);
        cb_snapshot_free(&copy);
        if (e < 0 && e != AVERROR_INVALIDDATA && park)
        {
            if (e != AVERROR_EXIT)
                LOGW("what was recorded of it stays on the drive; Trophy tries again when it starts the next time");
            cb_park_leave(&park);
        }
        cb_park_done(&park);
        if (turn >= 0)
            cb_big_close(turn);
        cb_lock(&r->job_lock);
    }
    cb_unlock(&r->job_lock);
    return NULL;
}

/* An encoder for what the recorder gets now, with another bitrate. */
static cb_venc *another(cb_recorder *r, int percent)
{
    int64_t t = cb_now_ns();
    AVFrame *like = av_frame_alloc();
    cb_lock(&r->lock);
    int e = like ? cb_venc_like(r->venc, like) : AVERROR(ENOMEM);
    cb_unlock(&r->lock);
    cb_venc *v = e < 0 ? NULL : open_encoder(r, like, percent);
    av_frame_free(&like);
    LOGN("an encoder for %d%% of the bitrate %s after %.0f ms", percent, v ? "was ready" : "could not be opened", (double)(cb_now_ns() - t) / 1e6);
    return v;
}

/* How much of the usual bitrate to record the next clip with, so that there is room for some more. */
static int right_percent(cb_recorder *r)
{
    if (cb_recorder_percent)
        return cb_recorder_percent;
    if (!cb_config_ring_mb(r->cfg) || !strcmp(r->cfg->save_codec, "copy"))
        return 100;
    int64_t all = 0, parked = 0, unwritten = 0;
    cb_lock(&r->job_lock);
    for (int i = 0; i < JOBS; i++)
    {
        const save_job *j = &r->jobs[i];
        if (!pending(j))
            continue;
        all += j->bytes;
        *(j->park ? &parked : &unwritten) += j->bytes;
    }
    cb_unlock(&r->job_lock);
    cb_ring_stats now;
    cb_ring_get_stats(r->ring, &now);
    cb_lock(&r->lock);
    const int64_t clip = cb_venc_ctx(r->venc)->bit_rate / 8 * 100 / r->percent * r->cfg->seconds;
    cb_unlock(&r->lock);
    const int64_t drive = cb_park_budget(r->cfg->dir, parked) - unwritten;
    const int64_t left = FFMAX(drive, r->memory - all) - (int64_t)now.bytes;
    const int percent = left >= 3 * clip ? 100 : left >= clip * 3 / 2 ? 70
                                                                      : 50;
    if (percent < 100 || percent != r->percent)
        LOGN("room for %.1f GB of clips more, on the drive or in memory; one may take %.1f GB, so the next is recorded at %d%%",
             (double)left / 1e9, (double)clip / 1e9, percent);
    return percent;
}

/* Ends the clip before the next frame, so that the one after it can start with
 * that very frame. Its time, or CB_RING_ALL if that does not
 * work out; clips overlap then. */
static int64_t cut(cb_recorder *r, int percent)
{
    cb_venc *other = percent != r->percent ? another(r, percent) : NULL;
    int64_t deadline = cb_now_ns() + CUT_NS, soon = cb_now_ns() + CUT_NS / 4;
    cb_lock(&r->lock);
    r->cut_slot = -1;
    r->stood_in = false;
    r->standby = other;
    r->cut_wanted = !other;
    while (r->cut_slot < 0 && cb_now_ns() < deadline)
    {
        other = NULL;
        if (r->standby && cb_now_ns() >= soon) /* nothing moves on the screen */
        {
            other = r->standby;
            r->standby = NULL;
            r->cut_wanted = true;
        }
        if (other)
        {
            cb_unlock(&r->lock);
            cb_venc_free(&other);
            cb_lock(&r->lock);
            continue;
        }
        cb_wait_until(&r->cut_made, &r->lock, r->standby ? soon : deadline);
    }
    int64_t slot = r->cut_slot;
    const bool changed = r->stood_in;
    other = r->standby;
    r->standby = NULL;
    cb_unlock(&r->lock);
    cb_venc_free(&other);
    if (changed)
    {
        LOGN("recording at %d%% of the usual bitrate from here on, not %d%%", percent, (int)r->percent);
        r->percent = percent;
    }
    int64_t us = slot < 0 ? CB_RING_ALL
                          : cb_ring_wait_key(r->ring, av_rescale(slot, AV_TIME_BASE, r->cfg->fps), r->cfg->n_tracks + 1, deadline);
    if (us == CB_RING_ALL)
        LOGW("could not cut the recording exactly; the next clip will repeat the end of this one");
    return us;
}

/* With job_lock. */
static bool start_saver(cb_recorder *r)
{
    if (!r->saver_started && cb_thread_start(&r->saver, save_thread, r, "save"))
        return false;
    r->saver_started = true;
    if (!r->parker_started)
        r->parker_started = !cb_thread_start(&r->parker, park_thread, r, "park");
    return true;
}

bool cb_recorder_leave(cb_recorder *r)
{
    bool safe = false, lost = false;
    cb_park_hurry = true;
    cb_lock(&r->job_lock);
    r->leaving = true;
    while (!safe && !lost)
    {
        cb_signal(&r->park_wake);
        cb_unlock(&r->job_lock);
        cb_sleep_ms(20);
        cb_lock(&r->job_lock);
        safe = true;
        for (int i = 0; i < JOBS; i++)
        {
            const save_job *j = &r->jobs[i];
            if (!pending(j) || j->park)
                continue;
            safe = false;
            if (!r->parker_started || (!j->copy.n && r->writing != j->id))
                lost = true; /* there was no room for it */
        }
    }
    for (int i = 0; safe && i < JOBS; i++)
        if (r->jobs[i].state == CB_SAVE_RUNNING && r->jobs[i].before)
            cb_park_untry(r->jobs[i].park);
    if (!safe)
        r->leaving = cb_park_hurry = false;
    cb_unlock(&r->job_lock);
    return safe;
}

int cb_recorder_recover(cb_recorder *r)
{
    int n = 0;
    char (*paths)[1200] = calloc(MOST_FOUND, sizeof *paths);
    int found = paths ? cb_park_find(r->cfg->dir, paths, MOST_FOUND) : 0;
    cb_lock(&r->job_lock);
    for (int i = 0; i < found && n < CB_RECOVER_MOST; i++)
    {
        save_job *j = &r->jobs[(r->last_id + 1) % JOBS];
        memset(j, 0, sizeof *j);
        int e = cb_park_open(paths[i], &j->snap, &j->about, &j->park);
        if (e < 0)
        {
            if (e == AVERROR(EACCES))
                LOGN("a clip from before is being finished already");
            else
                LOGW("a clip from before could not be read: %s", av_err2str(e));
            continue;
        }
        if (!*j->about.codec)
            as_set_now(r->cfg, &j->about);
        j->bytes = cb_snapshot_size(&j->snap);
        j->asked = cb_now_ns();
        j->let_go = j->before = true;
        j->state = CB_SAVE_WAITING;
        j->id = ++r->last_id;
        n++;
        LOGN("clip %d: is from before, %.1f s, %.0f MB on the drive; called '%s' in '%s'", j->id,
             (double)cb_snapshot_us(&j->snap) / 1e6, (double)j->bytes / 1e6, j->about.name, j->about.folder);
        LOGN("it is saved as was set then: %s, %s, %s", j->about.codec, j->about.quality, j->about.effort);
    }
    if (n)
    {
        LOGI("%d clips were not done when Trophy ended the last time; finishing them now", n);
        start_saver(r);
        cb_signal(&r->job_wake);
    }
    cb_unlock(&r->job_lock);
    free(paths);
    return n;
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
    const int percent = r->percent;
    int64_t end = r->cfg->discard ? cut(r, right_percent(r)) : CB_RING_ALL;
    cb_lock(&r->job_lock);
    save_job *j = &r->jobs[(r->last_id + 1) % JOBS];
    int waiting = 0;
    int64_t unwritten = 0, held = 0; /* of what they need on the drive; what they take in memory */
    for (int i = 0; i < JOBS; i++)
    {
        const save_job *k = &r->jobs[i];
        waiting += pending(k) && !k->before;
        unwritten += pending(k) && !k->park ? k->bytes : 0;
        held += pending(k) && !k->let_go ? k->bytes : 0;
    }
    if (pending(j) || waiting >= MOST_WAITING)
    {
        snprintf(err, errn, "%d saves are already waiting", MOST_WAITING);
        goto out;
    }
    if (!start_saver(r))
    {
        snprintf(err, errn, "could not start a thread");
        goto out;
    }

    int secs = o->seconds > 0 && o->seconds < r->cfg->seconds ? o->seconds : r->cfg->seconds;
    int mb = o->max_mb ? o->max_mb : r->cfg->save_mb;
    memset(j, 0, sizeof *j);
    e = cb_ring_snapshot(r->ring, secs * 1000000LL, end, &j->snap);
    if (e < 0)
    {
        snprintf(err, errn, e == AVERROR(EAGAIN) ? "nothing recorded yet" : "out of memory");
        goto out;
    }
    const int64_t size = cb_snapshot_size(&j->snap);
    if (waiting && !cb_park_room(r->cfg->dir, unwritten + size))
    { /* it would stay in memory, and the recording fills as much again */
        cb_load l;
        cb_load_now(&l);
        if (held + 2 * size > r->memory && size > l.free / 2)
        {
            cb_snapshot_free(&j->snap);
            LOGN("no room: this clip has %.0f MB, those waiting take %.0f MB of memory, and %.0f MB of that are free", (double)size / 1e6,
                 (double)held / 1e6, (double)l.free / 1e6);
            snprintf(err, errn, "%d saves are already waiting, and neither the drive nor the memory has room for more", waiting);
            goto out;
        }
    }
    if (r->cfg->discard)
        cb_ring_discard(r->ring, &j->snap);
    struct tm now;
    cb_local_time(&now);
    cb_name_expand(r->cfg->name, &now, &o->focus, j->about.name, sizeof j->about.name);
    if (strcmp(r->cfg->game_folders, "off"))
        cb_name_clean(!strcmp(r->cfg->game_folders, "app") ? o->focus.app : o->focus.game,
                      j->about.folder, sizeof j->about.folder);
    j->about.max_bytes = mb > 0 ? mb * 1000000LL : 0;
    as_set_now(r->cfg, &j->about);
    j->bytes = cb_snapshot_size(&j->snap);
    j->asked = asked;
    j->about.n_st = r->cfg->n_tracks + 1;
    j->about.st[0].title = "video";
    for (int i = 0; i < r->cfg->n_tracks; i++)
        j->about.st[i + 1] = (cb_mux_stream){ cb_atrack_ctx(r->tracks[i]), r->cfg->tracks[i].name };
    if (cb_snapshot_clone(&j->snap, &j->copy) < 0)
        LOGW("out of memory; this clip is not put on the drive");
    j->percent = percent;
    j->state = CB_SAVE_WAITING;
    id = j->id = ++r->last_id;
    if (percent < 100)
        LOGN("clip %d: was recorded at %d%% of the usual bitrate, to save room", id, percent);
    int before = 0;
    for (int i = 0; i < JOBS; i++)
        before += i != id % JOBS && pending(&r->jobs[i]);
    LOGN("clip %d: asked for; %.1f s, %.0f MB in memory, at most %d MB as a file; %d before it; cutting took %.0f ms; called '%s' in '%s'", id,
         (double)cb_snapshot_us(&j->snap) / 1e6, (double)j->bytes / 1e6, mb > 0 ? mb : 0, before, (double)(cb_now_ns() - asked) / 1e6, j->about.name,
         j->about.folder);
    cb_signal(&r->job_wake);
    cb_signal(&r->park_wake);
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

bool cb_recorder_leaner(cb_recorder *r, int id)
{
    cb_lock(&r->job_lock);
    const save_job *j = &r->jobs[id % JOBS];
    const bool leaner = j->id == id && j->percent && j->percent < 100;
    cb_unlock(&r->job_lock);
    return leaner;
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
        n += pending(&r->jobs[i]);
    cb_unlock(&r->job_lock);
    return n;
}

void cb_recorder_finishing(cb_recorder *r, cb_finishing *f)
{
    memset(f, 0, sizeof *f);
    f->left = cb_recorder_saving(r);
    cb_lock(&r->job_lock);
    f->done = r->done;
    f->failed = r->failed_clips;
    for (int i = 0; i < JOBS; i++)
        if (r->jobs[i].state == CB_SAVE_RUNNING)
            f->percent = r->progress;
    strcpy(f->trouble, r->trouble);
    cb_unlock(&r->job_lock);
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
        s->direct = cb_venc_direct(r->venc);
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
        if (pending(&r->jobs[i]))
        {
            s->saving++;
            *(r->jobs[i].let_go ? &s->parked_bytes : &s->saving_bytes) += r->jobs[i].bytes;
        }
    strcpy(s->trouble, r->trouble);
    cb_unlock(&r->job_lock);
}
