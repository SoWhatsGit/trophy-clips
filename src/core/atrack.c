/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/atrack.h"
#include "core/os.h"

#include <libavutil/channel_layout.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MS(n) ((n) * CB_RATE / 1000)
/* Timestamps jitter, and sound cards drift against the system clock. Only
 * correct a running source once the error could be noticed. */
#define TOLERANCE MS(40)
/* How far behind the clock a source may be before it counts as silent, and
 * how far behind to stay when filling in, since audio may still be in flight. */
#define STALL MS(500)
#define STALL_KEEP MS(250)

struct cb_atrack
{
    cb_mutex lock;
    AVCodecContext *ctx;
    AVFrame *frame;
    AVPacket *pkt;
    cb_ring *ring;
    int index;
    int64_t t0_ns;
    int64_t next; /* position of the next sample to be appended */
    bool aligned; /* whether the source is running, so only jitter is left */
    float *buf;   /* one encoder frame, interleaved */
    int fill;
};

static const struct
{
    const char *cfg, *encoder;
    enum AVSampleFormat fmt;
} codecs[] = {
    { "aac", "aac", AV_SAMPLE_FMT_FLTP },
    { "opus", "libopus", AV_SAMPLE_FMT_FLT },
    { "flac", "flac", AV_SAMPLE_FMT_S16 },
};

cb_atrack *cb_atrack_open(const cb_config *cfg, int index, int64_t t0, cb_ring *ring)
{
    cb_atrack *t = calloc(1, sizeof *t);
    if (!t)
        return NULL;
    cb_mutex_init(&t->lock);
    t->ring = ring;
    t->index = index;
    t->t0_ns = t0;

    int k = 0;
    while (strcmp(codecs[k].cfg, cfg->audio_codec))
        k++;
    const AVCodec *codec = avcodec_find_encoder_by_name(codecs[k].encoder);
    if (!codec)
    {
        LOGE("this FFmpeg has no %s encoder", codecs[k].encoder);
        goto fail;
    }
    AVCodecContext *x = t->ctx = avcodec_alloc_context3(codec);
    if (!x)
        goto fail;
    x->sample_rate = CB_RATE;
    x->sample_fmt = codecs[k].fmt;
    x->time_base = (AVRational){ 1, CB_RATE };
    x->bit_rate = cfg->audio_kbps * 1000LL;
    x->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    av_channel_layout_default(&x->ch_layout, CB_CHANNELS);
    int r = avcodec_open2(x, codec, NULL);
    if (r < 0)
    {
        LOGE("%s: %s", codecs[k].encoder, av_err2str(r));
        goto fail;
    }

    t->frame = av_frame_alloc();
    t->pkt = av_packet_alloc();
    t->buf = malloc(x->frame_size * CB_CHANNELS * sizeof *t->buf);
    if (!t->frame || !t->pkt || !t->buf)
        goto fail;
    t->frame->format = x->sample_fmt;
    t->frame->sample_rate = CB_RATE;
    t->frame->nb_samples = x->frame_size;
    if (av_channel_layout_copy(&t->frame->ch_layout, &x->ch_layout) < 0 ||
        av_frame_get_buffer(t->frame, 0) < 0)
        goto fail;
    return t;
fail:
    cb_atrack_free(&t);
    return NULL;
}

void cb_atrack_free(cb_atrack **pt)
{
    cb_atrack *t = *pt;
    if (!t)
        return;
    avcodec_free_context(&t->ctx);
    av_frame_free(&t->frame);
    av_packet_free(&t->pkt);
    cb_mutex_destroy(&t->lock);
    free(t->buf);
    free(t);
    *pt = NULL;
}

const AVCodecContext *cb_atrack_ctx(const cb_atrack *t)
{
    return t->ctx;
}

static int encode(cb_atrack *t)
{
    int n = t->ctx->frame_size;
    int r = av_frame_make_writable(t->frame);
    if (r < 0)
        return r;
    if (t->ctx->sample_fmt == AV_SAMPLE_FMT_FLTP)
    {
        for (int c = 0; c < CB_CHANNELS; c++)
        {
            float *d = (float *)t->frame->data[c];
            for (int i = 0; i < n; i++)
                d[i] = t->buf[i * CB_CHANNELS + c];
        }
    }
    else if (t->ctx->sample_fmt == AV_SAMPLE_FMT_FLT)
    {
        memcpy(t->frame->data[0], t->buf, n * CB_CHANNELS * sizeof(float));
    }
    else
    {
        int16_t *d = (int16_t *)t->frame->data[0];
        for (int i = 0; i < n * CB_CHANNELS; i++)
            d[i] = (int16_t)lrintf(fminf(fmaxf(t->buf[i], -1.f), 1.f) * 32767.f);
    }
    t->frame->pts = t->next - n;
    r = avcodec_send_frame(t->ctx, t->frame);
    while (r >= 0)
    {
        r = avcodec_receive_packet(t->ctx, t->pkt);
        if (r == AVERROR(EAGAIN))
            return 0;
        if (r < 0)
            break;
        t->pkt->stream_index = t->index;
        t->pkt->time_base = t->ctx->time_base;
        r = cb_ring_push(t->ring, t->pkt);
    }
    return r;
}

/* samples == NULL appends silence */
static int append(cb_atrack *t, const float *samples, int64_t n)
{
    while (n > 0)
    {
        int take = (int)FFMIN(n, t->ctx->frame_size - t->fill);
        float *dst = t->buf + t->fill * CB_CHANNELS;
        size_t bytes = take * CB_CHANNELS * sizeof *dst;
        if (samples)
        {
            memcpy(dst, samples, bytes);
            samples += take * CB_CHANNELS;
        }
        else
        {
            memset(dst, 0, bytes);
        }
        t->fill += take;
        t->next += take;
        n -= take;
        if (t->fill == t->ctx->frame_size)
        {
            t->fill = 0;
            int r = encode(t);
            if (r < 0)
                return r;
        }
    }
    return 0;
}

static int64_t position(const cb_atrack *t, int64_t ns)
{
    return av_rescale(ns - t->t0_ns, CB_RATE, CB_NS);
}

int cb_atrack_push(cb_atrack *t, const float *samples, int n, int64_t ts)
{
    int r = 0;
    cb_lock(&t->lock);
    int64_t gap = position(t, ts) - t->next;
    if (!t->aligned || gap > TOLERANCE || gap < -TOLERANCE)
    {
        if (t->aligned)
            LOGD("audio stream %d: off by %.1f ms at %.2f s", t->index, gap * 1e3 / CB_RATE,
                 (double)t->next / CB_RATE);
        if (gap > 0)
        {
            r = append(t, NULL, gap);
        }
        else
        { /* already covered */
            int64_t skip = FFMIN(-gap, n);
            samples += skip * CB_CHANNELS;
            n -= (int)skip;
        }
        t->aligned = n > 0;
    }
    if (r >= 0)
        r = append(t, samples, n);
    cb_unlock(&t->lock);
    return r;
}

int cb_atrack_tick(cb_atrack *t, int64_t now)
{
    int r = 0;
    cb_lock(&t->lock);
    int64_t behind = position(t, now) - t->next;
    if (behind > STALL)
    {
        r = append(t, NULL, behind - STALL_KEEP);
        t->aligned = false;
    }
    cb_unlock(&t->lock);
    return r;
}
