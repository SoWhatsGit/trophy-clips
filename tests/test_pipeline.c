/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Feeds the recorder a flash and a beep at the same instant every second, then
 * decodes what was saved and checks that they still coincide. Halfway through,
 * the picture changes size, which makes it two clips with nothing lost in between,
 * and the audio source drops out for 300 ms.
 *
 *   test_pipeline DIR [key=value ...]     settings as in the config file
 *
 * With stall=1 the whole process stands still for a while instead, so that the
 * recorder falls behind. "Efficient" must have a frame for every moment nevertheless;
 * "Instant" (save_codec=copy) is saved with the gap, and at once. */
#include "core/atrack.h"
#include "core/os.h"
#include "core/diary.h"
#include "core/health.h"
#include "core/recorder.h"

#include <libavformat/avformat.h>
#include <libavutil/log.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <signal.h>
#include <unistd.h>
#endif

#define SECONDS 6
#define FPS 60

static void sleep_until(int64_t ns)
{
    int64_t left;
    while ((left = ns - cb_now_ns()) > 0)
        cb_sleep_ms((int)(left / 1000000));
}

/* The first 100 ms of every second */
static bool on(double t)
{
    return fmod(t + 1e-6, 1.0) < 0.1;
}

static void stand_still(int ms)
{
#ifndef _WIN32
    pid_t us = getpid();
    if (!fork())
    {
        kill(us, SIGSTOP);
        cb_sleep_ms(ms);
        kill(us, SIGCONT);
        _exit(0);
    }
#endif
}

static void feed(cb_recorder *r, bool stall)
{
    AVFrame *f = av_frame_alloc();
    float pcm[2 * CB_RATE / FPS];
    int n = CB_RATE / FPS;
    int64_t t0 = cb_now_ns();
    for (int i = 0; i < SECONDS * FPS && !cb_recorder_failed(r); i++)
    {
        double t = (double)i / FPS;
        int64_t ts = t0 + av_rescale(i, CB_NS, FPS);
        sleep_until(ts);
        if (stall && i == 2 * FPS)
            stand_still(1700);
        if (!stall && i == FPS) /* as graphics drivers do; nothing may be lost */
            cb_recorder_hold_ms = 300;
        bool second = i >= SECONDS * FPS / 2 && !stall;
        int w = second ? 1000 : 1280, h = second ? 600 : 720;
        if (f->width != w)
        {
            av_frame_unref(f);
            f->width = w;
            f->height = h;
            f->format = AV_PIX_FMT_BGR0;
            f->colorspace = AVCOL_SPC_RGB;
            f->color_range = AVCOL_RANGE_JPEG;
            if (av_frame_get_buffer(f, 0) < 0)
                abort();
        }
        memset(f->data[0], on(t) ? 255 : 0, (size_t)f->linesize[0] * h);
        cb_recorder_video(r, f, ts);
        if (t >= 3.4 && t < 3.7)
            continue;
        for (int k = 0; k < n; k++)
        {
            double at = t + (double)k / CB_RATE;
            pcm[2 * k] = pcm[2 * k + 1] = on(at) ? 0.5f * sinf(2 * 3.14159265358979 * 1000 * at) : 0;
        }
        cb_recorder_audio(r, 0, pcm, n, ts);
    }
    av_frame_free(&f);
}

typedef struct
{
    double at[SECONDS + 2];
    int n;
    bool was;
    double end;
    int w, h;
} onsets;

static void see(onsets *o, bool now, double t)
{
    /* Containers round times, so a level can seem to flicker at an edge. */
    bool again = o->n && t - o->at[o->n - 1] < 0.5;
    if (now && !o->was && !again && o->n < SECONDS + 2)
        o->at[o->n++] = t;
    o->was = now;
}

static double level(const AVFrame *f, int k)
{
    if (f->format == AV_SAMPLE_FMT_FLTP)
        return ((float *)f->data[0])[k];
    if (f->format == AV_SAMPLE_FMT_FLT)
        return ((float *)f->data[0])[2 * k];
    if (f->format == AV_SAMPLE_FMT_S16)
        return ((int16_t *)f->data[0])[2 * k] / 32768.0;
    abort();
}

static int analyse(const char *path, onsets *v, onsets *a)
{
    AVFormatContext *in = NULL;
    AVCodecContext *dec[2] = { 0 };
    AVPacket *p = av_packet_alloc();
    AVFrame *f = av_frame_alloc();
    double quiet_since = 0;
    if (avformat_open_input(&in, path, NULL, NULL) < 0 || in->nb_streams != 2)
        return -1;
    for (int i = 0; i < 2; i++)
    {
        dec[i] = avcodec_alloc_context3(avcodec_find_decoder(in->streams[i]->codecpar->codec_id));
        if (avcodec_parameters_to_context(dec[i], in->streams[i]->codecpar) < 0 ||
            avcodec_open2(dec[i], NULL, NULL) < 0)
            return -1;
        dec[i]->pkt_timebase = in->streams[i]->time_base;
    }
    for (bool eof = false; !eof;)
    {
        eof = av_read_frame(in, p) < 0;
        for (int i = 0; i < 2; i++)
        {
            if (!eof && p->stream_index != i)
                continue;
            if (avcodec_send_packet(dec[i], eof ? NULL : p) < 0)
                return -1;
            while (avcodec_receive_frame(dec[i], f) >= 0)
            {
                double t = f->best_effort_timestamp * av_q2d(in->streams[i]->time_base);
                if (i == 0)
                {
                    see(v, f->data[0][f->linesize[0] * (f->height / 2) + f->width / 2] > 128, t);
                    v->end = t + 1.0 / FPS;
                    v->w = f->width;
                    v->h = f->height;
                    continue;
                }
                for (int k = 0; k < f->nb_samples; k++)
                {
                    double at = t + (double)k / CB_RATE;
                    if (fabs(level(f, k)) > 0.1)
                        quiet_since = at;
                    see(a, at - quiet_since < 0.02 && at > 0.02, at);
                }
                a->end = t + (double)f->nb_samples / CB_RATE;
            }
        }
        av_packet_unref(p);
    }
    for (int i = 0; i < 2; i++)
        avcodec_free_context(&dec[i]);
    avformat_close_input(&in);
    av_packet_free(&p);
    av_frame_free(&f);
    return 0;
}

/* How many pictures a clip has, and how many moments without one; or -1. */
static int count(const char *path, int *missing)
{
    AVFormatContext *in = NULL;
    AVPacket *p = av_packet_alloc();
    int n = 0;
    int64_t last = 0;
    if (avformat_open_input(&in, path, NULL, NULL) < 0)
        return -1;
    for (; av_read_frame(in, p) >= 0; av_packet_unref(p))
        if (!p->stream_index)
        {
            last = FFMAX(last, llrint(p->pts * av_q2d(in->streams[0]->time_base) * FPS));
            n++;
        }
    *missing = (int)last + 1 - n;
    avformat_close_input(&in);
    av_packet_free(&p);
    return n;
}

int main(int argc, char **argv)
{
    bool stall = false;
    cb_config c;
    char err[256] = "", path[1024];
    if (argc < 2)
        return 2;
    cb_log_level = CB_DEBUG;
    av_log_set_level(AV_LOG_ERROR);
    cb_config_defaults(&c);
    c.seconds = 5;
    c.fps = FPS;
    cb_config_set(&c, "dir", argv[1], err, sizeof err);
    c.tracks[0] = (cb_track_cfg){ "beep", CB_SRC_MIC, "" };
    c.n_tracks = 1;
    for (int i = 2; i < argc; i++)
    {
        char *eq = strchr(argv[i], '=');
        if (eq)
            *eq = 0;
        if (!strcmp(argv[i], "stall"))
        {
            stall = true;
            continue;
        }
        if (!eq || cb_config_set(&c, argv[i], eq + 1, err, sizeof err))
        {
            fprintf(stderr, "%s: %s\n", argv[i], err);
            return 2;
        }
    }
    char clip[2][1200];
    cb_config_set(&c, "name", "pipeline", err, sizeof err);
    cb_config_set(&c, "game_folders", "off", err, sizeof err);
    for (int i = 0; i < 2; i++)
    {
        snprintf(clip[i], sizeof clip[i], "%s/pipeline%s.%s", argv[1], i ? "_2" : "", c.container);
        remove(clip[i]);
    }
    /* The diary, somewhere else than the user's. */
    snprintf(path, sizeof path, "%s%s/state", *argv[1] == '/' ? "" : "/proc/self/cwd/", argv[1]);
#ifdef _WIN32
    snprintf(path, sizeof path, "%s/state", argv[1]);
    _putenv_s("TROPHY_HOME", path);
#else
    setenv("XDG_STATE_HOME", path, 1);
    setenv("XDG_CACHE_HOME", path, 1);
#endif
    cb_diary_open("recorder", true);
    cb_diary_begin();
    cb_recorder *r = cb_recorder_new(&c);
    cb_health *health = cb_health_start(r, argv[1]);
    feed(r, stall);
    cb_sleep_ms(300);
    int damaged = cb_recorder_check(r);
    if (damaged)
    {
        fprintf(stderr, "what was recorded cannot be decoded (%d)\n", damaged);
        return 1;
    }
    int pct, id = cb_recorder_save(r, &(cb_save_opts){ 0 }, path, sizeof path);
    cb_save_state state = CB_SAVE_FAILED;
    while (id > 0 && (state = cb_recorder_save_state(r, id, &pct, path, sizeof path),
                      state == CB_SAVE_WAITING || state == CB_SAVE_RUNNING))
        cb_sleep_ms(20);
    int bad = state != CB_SAVE_DONE;
    cb_status st;
    cb_recorder_status(r, &st);
    cb_recorder_finish(r);
    cb_health_stop(&health);
    cb_recorder_free(&r);
    cb_diary_end();
    if (bad)
    {
        fprintf(stderr, "save failed: %s\n", path);
        return 1;
    }

    if (stall)
    {
        int missing = 0, n = count(path, &missing);
        printf("dropped %lld while recording; the clip has %d pictures and lacks %d\n",
               (long long)st.dropped, n, missing);
        const bool copy = !strcmp(c.save_codec, "copy");
        bad = !st.dropped || n < 2 * FPS || (copy ? missing != st.dropped : missing);
        if (bad)
            printf("FAILED\n");
        return bad;
    }

    onsets v[2] = { 0 }, a[2] = { 0 };
    static const int size[2][2] = { { 1280, 720 }, { 1000, 600 } };
    printf("%s: dropped %lld\n", st.encoder ? st.encoder : "?", (long long)st.dropped);
    bad |= st.dropped > 5;
    for (int k = 0; k < 2; k++)
    {
        int missing = 0;
        if (analyse(clip[k], &v[k], &a[k]) || count(clip[k], &missing) < 0)
        {
            fprintf(stderr, "cannot read back %s\n", clip[k]);
            return 1;
        }
        printf("%dx%d: video %.3f s, audio %.3f s, %d pictures missing\n", v[k].w, v[k].h, v[k].end, a[k].end,
               missing);
        bad |= v[k].w != size[k][0] || v[k].h != size[k][1] || (missing && !st.dropped);
        /* One begins just as the picture changes, and AAC spreads that by 2 ms. */
        while (a[k].n && a[k].at[a[k].n - 1] > a[k].end - 0.01)
            a[k].n--;
        /* The clip may start in the middle of a flash, so compare from the end. */
        int n = v[k].n < a[k].n ? v[k].n : a[k].n;
        bad |= n < 1 + k;
        /* The last moments count most: the encoder must not still be holding them. */
        if (a[k].end - v[k].end > 0.15)
        {
            printf("the picture ends %.2f s before the sound\n", a[k].end - v[k].end);
            bad = 1;
        }
        for (int i = 1; i <= n; i++)
        {
            double tv = v[k].at[v[k].n - i], ta = a[k].at[a[k].n - i];
            if (tv < 0.05)
                break;
            printf("  flash %.3f  beep %.3f  apart %+.1f ms\n", tv, ta, (ta - tv) * 1e3);
            bad |= fabs(ta - tv) > 0.025;
        }
    }
    /* Put end to end, the flashes around the change are as far apart as they were. */
    if (v[0].n && v[1].n)
    {
        double apart = v[0].end - v[0].at[v[0].n - 1] + v[1].at[v[1].n - 1];
        printf("%.3f s from the last flash before the change to the last one after it\n", apart);
        bad |= fabs(apart - round(apart)) > 0.025;
    }
    if (bad)
        printf("FAILED: %d and %d flashes, %d and %d beeps\n", v[0].n, v[1].n, a[0].n, a[1].n);
    return bad;
}
