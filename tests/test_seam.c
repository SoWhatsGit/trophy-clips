/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Saves two clips in a row while recording, puts them end to end as a video
 * editor would, and looks for the seam: every frame carries its number, and the
 * sound is one steady tone. Usage: test_seam DIR [key=value ...] */
#include "core/atrack.h"
#include "core/os.h"
#include "core/recorder.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FPS 60
#define W 640
#define H 368
#define HZ 440
#define SIZE 64 /* of a square; there are 10, for the bits of the frame's number */
#define SECS 8

typedef struct
{
    int frame[SECS * FPS], frames;
    float *pcm;         /* where it plays, from time 0 on */
    int samples, first; /* the first sample there is */
} clip;

static cb_recorder *rec;
static int leaner; /* percent of the bitrate for the second clip */
static char paths[2][1024];
static int failed;

static void *save_twice(void *arg)
{
    for (int i = 0; i < 2; i++)
    {
        cb_sleep_ms(2200 + 137 * i);
        cb_recorder_percent = i ? 100 : leaner;
        int pct, id = cb_recorder_save(rec, &(cb_save_opts){ 0 }, paths[i], sizeof paths[i]);
        cb_save_state s = id < 0 ? CB_SAVE_FAILED : CB_SAVE_WAITING;
        /* the second clip starts while the first is written, so do not wait here */
        for (int k = 0; i && k < 2; k++)
            while (id > 0 && ((s = cb_recorder_save_state(rec, id - 1 + k, &pct, paths[k],
                                                          sizeof paths[k])) == CB_SAVE_WAITING ||
                              s == CB_SAVE_RUNNING))
                cb_sleep_ms(20);
        failed |= s == CB_SAVE_FAILED;
        if (id > 0 && cb_recorder_leaner(rec, id) != (i && leaner))
        {
            printf("clip %d is %sleaner\n", id, i && leaner ? "not " : "");
            failed = 1;
        }
    }
    return NULL;
}

static void feed(void)
{
    AVFrame *f = av_frame_alloc();
    f->format = AV_PIX_FMT_BGR0;
    f->width = W;
    f->height = H;
    if (av_frame_get_buffer(f, 0) < 0)
        abort();
    float pcm[CB_RATE / 100 * CB_CHANNELS];
    int64_t t0 = cb_now_ns(), sent = 0, start = t0;
    for (int n = 0; n < (SECS - 2) * FPS; n++)
    {
        int64_t due = t0 + n * CB_NS / FPS;
        while (cb_now_ns() < due)
            cb_sleep_ms(1);
        if (av_frame_make_writable(f) < 0)
            abort();
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++)
            {
                int bit = x / SIZE, on = y < H / 2 ? n >> bit & 1 : (x + 3 * n) / 8 & 1;
                ((uint32_t *)(f->data[0] + y * f->linesize[0]))[x] = on ? 0xe0e0e0 : 0x202020;
            }
        cb_recorder_video(rec, f, due + CB_NS / FPS / 2);
        if (!n)
            start = cb_now_ns();
        while (start + (sent + 1) * CB_NS / 100 <= cb_now_ns())
        {
            for (int i = 0; i < CB_RATE / 100; i++)
                pcm[2 * i] = pcm[2 * i + 1] =
                    0.5f * sinf((float)(2 * M_PI * ((sent * (CB_RATE / 100) + i) % (CB_RATE / 10)) * HZ / CB_RATE));
            cb_recorder_audio(rec, 0, pcm, CB_RATE / 100, start + sent++ * CB_NS / 100);
        }
    }
    av_frame_free(&f);
}

static int read_clip(const char *path, clip *c)
{
    AVFormatContext *in = NULL;
    AVPacket *p = av_packet_alloc();
    AVFrame *f = av_frame_alloc();
    if (avformat_open_input(&in, path, NULL, NULL) < 0 || in->nb_streams != 2)
        return -1;
    c->first = -1;
    c->pcm = calloc(SECS * CB_RATE, sizeof *c->pcm);
    AVCodecContext *dec[2];
    for (int i = 0; i < 2; i++)
    {
        dec[i] = avcodec_alloc_context3(avcodec_find_decoder(in->streams[i]->codecpar->codec_id));
        if (avcodec_parameters_to_context(dec[i], in->streams[i]->codecpar) < 0)
            return -1;
        dec[i]->pkt_timebase = in->streams[i]->time_base;
        if (avcodec_open2(dec[i], NULL, NULL) < 0)
            return -1;
    }
    for (bool eof = false; !eof;)
    {
        eof = av_read_frame(in, p) < 0;
        for (int i = 0; i < 2; i++)
        {
            if ((!eof && p->stream_index != i) || avcodec_send_packet(dec[i], eof ? NULL : p) < 0)
                continue;
            while (avcodec_receive_frame(dec[i], f) >= 0)
            {
                double t = f->best_effort_timestamp * av_q2d(in->streams[i]->time_base);
                if (i == 0)
                {
                    int n = 0;
                    for (int b = 0; b < W / SIZE; b++)
                    {
                        int at = b * SIZE + SIZE / 2;
                        bool deep = f->format != AV_PIX_FMT_YUV420P;
                        const uint8_t *row = f->data[0] + f->linesize[0] * (H / 4);
                        n |= (deep ? ((const uint16_t *)row)[at] > 512 : row[at] > 128) << b;
                    }
                    if (fabs(t * FPS - c->frames) > 0.1 && !failed)
                        printf("frame %d of the clip is shown at %.3f s\n", c->frames, t), failed = 1;
                    if (c->frames < SECS * FPS)
                        c->frame[c->frames++] = n;
                    continue;
                }
                /* Matroska rounds to milliseconds; players go on without a gap. */
                int at = (int)lrint(t * CB_RATE);
                if (abs(at - c->samples) < CB_RATE / 500)
                    at = c->samples;
                for (int k = 0; k < f->nb_samples; k++, at++)
                {
                    if (at < 0 || at >= SECS * CB_RATE)
                        continue;
                    if (c->first < 0)
                        c->first = at;
                    c->pcm[at] = f->format == AV_SAMPLE_FMT_FLTP ? ((float *)f->data[0])[k]
                               : f->format == AV_SAMPLE_FMT_FLT  ? ((float *)f->data[0])[2 * k]
                                                                 : ((int16_t *)f->data[0])[2 * k] / 32768.f;
                    c->samples = at + 1;
                }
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

int main(int argc, char **argv)
{
    cb_config c;
    cb_thread t;
    char err[256] = "";
    if (argc < 2)
        return 2;
#ifdef _WIN32
    _putenv_s("TROPHY_HOME", argv[1]);
#else
    char cache[1100]; /* only absolute ones count */
    snprintf(cache, sizeof cache, "%s%s", *argv[1] == '/' ? "" : "/proc/self/cwd/", argv[1]);
    setenv("XDG_CACHE_HOME", cache, 1);
#endif
    av_log_set_level(AV_LOG_ERROR);
    cb_config_defaults(&c);
    c.seconds = 30;
    c.fps = FPS;
    cb_config_set(&c, "dir", argv[1], err, sizeof err);
    strcpy(c.name, "seam");
    c.tracks[0] = (cb_track_cfg){ "tone", CB_SRC_MIC, "" };
    c.n_tracks = 1;
    for (int i = 2; i < argc; i++)
    {
        char *eq = strchr(argv[i], '=');
        if (eq)
            *eq = 0;
        if (eq && !strcmp(argv[i], "tight"))
        {
            cb_recorder_tight = 1;
            continue;
        }
        if (eq && !strcmp(argv[i], "leaner"))
        {
            leaner = atoi(eq + 1);
            continue;
        }
        if (!eq || cb_config_set(&c, argv[i], eq + 1, err, sizeof err))
        {
            fprintf(stderr, "%s: %s\n", argv[i], err);
            return 2;
        }
    }
    rec = cb_recorder_new(&c);
    if (!rec || cb_thread_start(&t, save_twice, NULL, "saves"))
        return 1;
    feed();
    cb_thread_join(t);
    cb_status st;
    cb_recorder_status(rec, &st);
    cb_recorder_free(&rec);
    if (failed)
    {
        printf("FAILED to save: %s; %s\n", paths[0], paths[1]);
        return 1;
    }

    static clip k[2];
    for (int i = 0; i < 2; i++)
    {
        if (read_clip(paths[i], &k[i]))
        {
            printf("FAILED: cannot read %s\n", paths[i]);
            return 1;
        }
        remove(paths[i]);
    }
    /* Not every frame arrives in time on a busy machine; the seam is what counts. */
    int a = k[0].frame[k[0].frames - 1], b = k[1].frame[0];
    printf("%s, %s in %s: %d frames up to %d, then %d frames from %d\n", c.save_codec, c.audio_codec,
           c.container, k[0].frames, a, k[1].frames, b);
    failed |= b != a + 1 || k[1].frames < FPS;

    /* The tone around the seam, against the same tone fitted to the second before. */
    int cut = (int)((int64_t)k[0].frames * CB_RATE / FPS), w = CB_RATE / 10;
    double s = 0, co = 0, worst = 0, usual = 0;
    int where = 0;
    for (int i = cut - 5 * w; i < cut - w; i++)
    {
        s += k[0].pcm[i] * sin(2 * M_PI * HZ * i / CB_RATE) / (2 * w);
        co += k[0].pcm[i] * cos(2 * M_PI * HZ * i / CB_RATE) / (2 * w);
    }
    /* What the codec does to the tone anyway */
    for (int i = cut - 5 * w; i < cut - w; i++)
        usual = fmax(usual, fabs(k[0].pcm[i] - s * sin(2 * M_PI * HZ * i / CB_RATE) -
                                 co * cos(2 * M_PI * HZ * i / CB_RATE)));
    for (int i = cut - w; i < cut + w; i++)
    {
        double x = i < cut ? k[0].pcm[i] : k[1].pcm[i - cut];
        double d = fabs(x - s * sin(2 * M_PI * HZ * i / CB_RATE) - co * cos(2 * M_PI * HZ * i / CB_RATE));
        if (d > worst)
        {
            worst = d;
            where = i - cut;
        }
    }
    printf("the tone is %.3f loud and off by at most %.3f (usually %.3f), %+.1f ms from the seam; the sound of the "
           "clips ends %+.1f ms from the cut and starts %+.1f ms after it\n",
           hypot(s, co), worst, usual,
           where * 1e3 / CB_RATE, (k[0].samples - cut) * 1e3 / CB_RATE, k[1].first * 1e3 / CB_RATE);
    failed |= hypot(s, co) < 0.4 || worst > 0.05;
    if (failed)
        printf("FAILED\n");
    return failed;
}
