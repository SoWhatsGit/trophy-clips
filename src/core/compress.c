/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/compress.h"
#include "core/decoder.h"
#include "core/os.h"

#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavutil/cpu.h>
#include <libavutil/opt.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_STREAMS 16
#define ATTEMPTS 9
int cb_compress_tries;
#define PRESETS 7

typedef struct
{
    AVPacket **p;
    int n, cap;
    int64_t bytes;
} plist;

static void plist_free(plist *l)
{
    for (int i = 0; i < l->n; i++)
        av_packet_free(&l->p[i]);
    free(l->p);
    memset(l, 0, sizeof *l);
}

static int plist_add(plist *l, AVPacket *src)
{
    if (l->n == l->cap)
    {
        int cap = l->cap ? l->cap * 2 : 1024;
        AVPacket **p = realloc(l->p, cap * sizeof *p);
        if (!p)
            return AVERROR(ENOMEM);
        l->p = p;
        l->cap = cap;
    }
    AVPacket *k = av_packet_alloc();
    if (!k)
        return AVERROR(ENOMEM);
    av_packet_move_ref(k, src);
    cb_packet_fit(k);
    l->p[l->n++] = k;
    l->bytes += k->size;
    return 0;
}

/* Container bookkeeping: generous for MP4 and Matroska alike. */
static int64_t overhead(int packets)
{
    return 4096 + packets * 16LL;
}

int64_t cb_snapshot_size(const cb_snapshot *s)
{
    int64_t n = overhead(s->n);
    for (int i = 0; i < s->n; i++)
        n += s->pkts[i]->size;
    return n;
}

typedef struct pace pace;

typedef struct
{
    const AVCodecContext *from; /* what encoded the recording */
    AVCodecContext *dec, *enc;
    AVFilterGraph *graph;
    AVFilterContext *src, *sink;
    AVFrame *f, *copy; /* copy: from the GPU */
    AVPacket *pkt;
    bool gpu;
    int stream, decoded;
    bool sample;     /* pieces put together: pictures are numbered anew */
    int64_t sampled; /* how many so far */
    plist *out;
    int64_t limit; /* give up once the output is larger; 0: never */
    int64_t until; /* or at this time; 0: never */
    pace *pace;    /* NULL: one quality for all of it */
    atomic_int *progress;
} job;

static int next_leg(job *j, int64_t pts);

static void job_free(job *j)
{
    avcodec_free_context(&j->dec);
    avcodec_free_context(&j->enc);
    avfilter_graph_free(&j->graph);
    av_frame_free(&j->f);
    av_frame_free(&j->copy);
    av_packet_free(&j->pkt);
}

static int open_decoder(job *j, const AVCodecContext *from)
{
    AVCodecParameters *par = avcodec_parameters_alloc();
    j->from = from;
    j->f = av_frame_alloc();
    j->copy = av_frame_alloc();
    j->pkt = av_packet_alloc();
    int r = par && j->f && j->copy && j->pkt ? 0 : AVERROR(ENOMEM);
    if (r >= 0)
        r = avcodec_parameters_from_context(par, from);
    /* Four threads: each holds on to frames. */
    if (r >= 0 && !(j->dec = cb_decoder_open(par, from->time_base, 4, &j->gpu)))
        r = AVERROR_DECODER_NOT_FOUND;
    avcodec_parameters_free(&par);
    return r;
}

static int drain_encoder(job *j)
{
    int r;
    while ((r = avcodec_receive_packet(j->enc, j->pkt)) >= 0)
    {
        j->pkt->stream_index = j->stream;
        j->pkt->time_base = j->enc->time_base;
        if ((r = plist_add(j->out, j->pkt)) < 0)
            return r;
        if (j->limit && j->out->bytes > j->limit)
            return AVERROR(EFBIG);
    }
    return r == AVERROR(EAGAIN) || r == AVERROR_EOF ? 0 : r;
}

static int drain_filter(job *j)
{
    int r;
    while ((r = av_buffersink_get_frame(j->sink, j->f)) >= 0)
    {
        j->f->pict_type = AV_PICTURE_TYPE_NONE;
        if (j->sample)
            j->f->pts = j->sampled++;
        r = j->until && cb_now_ns() > j->until ? AVERROR(ETIMEDOUT) : j->pace ? next_leg(j, j->f->pts)
                                                                              : 0;
        if (r >= 0)
            r = avcodec_send_frame(j->enc, j->f);
        av_frame_unref(j->f);
        if (r < 0 || (r = drain_encoder(j)) < 0)
            return r;
    }
    return r == AVERROR(EAGAIN) || r == AVERROR_EOF ? 0 : r;
}

static int drain_decoder(job *j)
{
    int r;
    while ((r = avcodec_receive_frame(j->dec, j->f)) >= 0)
    {
        j->decoded++;
        if (j->gpu)
        {
            if (cb_decoder_break_after && j->decoded > cb_decoder_break_after)
                return AVERROR_EXTERNAL;
            if ((r = cb_decoder_fetch(j->copy, j->f, AV_PIX_FMT_NV12)) < 0)
                return r;
            av_frame_unref(j->f);
            av_frame_move_ref(j->f, j->copy);
        }
        j->f->pts = j->f->best_effort_timestamp;
        if (j->dec->codec_type == AVMEDIA_TYPE_VIDEO)
        {
            /* BT.601 goes by two names; the graph wants the one it was told. */
            j->f->colorspace = j->from->colorspace;
            j->f->color_range = j->from->color_range;
            j->f->chroma_location = AVCHROMA_LOC_UNSPECIFIED;
            /* Some AMD cards encode AV1 only in blocks of 64x16, and 1080p with 1082 lines: what is too much is at the
             * bottom and on the right. */
            if (j->f->width >= j->from->width && j->f->height >= j->from->height)
            {
                j->f->width = j->from->width;
                j->f->height = j->from->height;
            }
        }
        if ((r = av_buffersrc_add_frame(j->src, j->f)) < 0 || (r = drain_filter(j)) < 0)
            return r;
    }
    return r == AVERROR(EAGAIN) || r == AVERROR_EOF ? 0 : r;
}

/* The recording needs the graphics card now, so the processor decodes from here on, which has to be a keyframe. `scale`, the
 * first in the graph, takes frames of another format as they come. */
static int spare_card(job *j, int percent)
{
    AVCodecParameters *par = avcodec_parameters_alloc();
    int r = par ? avcodec_send_packet(j->dec, NULL) : AVERROR(ENOMEM);
    if (r >= 0 && (r = drain_decoder(j)) >= 0 && (r = avcodec_parameters_from_context(par, j->from)) >= 0)
    {
        avcodec_free_context(&j->dec);
        j->gpu = false;
        cb_background_workers(true);
        j->dec = cb_decoder_open(par, j->from->time_base, 4, &j->gpu);
        cb_background_workers(false);
        r = j->dec ? 0 : AVERROR_DECODER_NOT_FOUND;
        LOGN("the recording needs the graphics card, so the processor decodes from %d%% of it on", percent);
    }
    avcodec_parameters_free(&par);
    return r;
}

static int run(job *j, const cb_snapshot *in)
{
    int r = 0;
    for (int i = 0; i < in->n && r >= 0; i++)
    {
        if (in->pkts[i]->stream_index != j->stream)
            continue;
        if (j->gpu && in->pkts[i]->flags & AV_PKT_FLAG_KEY && cb_decoder_spared() && (r = spare_card(j, (int)(i * 100LL / in->n))) < 0)
            break;
        if ((r = avcodec_send_packet(j->dec, in->pkts[i])) >= 0)
            r = drain_decoder(j);
        if (i == 30)
            cb_background_settle();
        if (j->progress)
            atomic_store(j->progress, (int)(i * 100LL / in->n));
    }
    if (r >= 0 && (r = avcodec_send_packet(j->dec, NULL)) >= 0)
        r = drain_decoder(j);
    if (r >= 0 && (r = av_buffersrc_add_frame(j->src, NULL)) >= 0)
        r = drain_filter(j);
    if (r >= 0 && (r = avcodec_send_frame(j->enc, NULL)) >= 0)
        r = drain_encoder(j);
    return r;
}

static int open_graph(job *j, const char *src, const char *args, const char *sink, const char *desc)
{
    AVFilterInOut *in = NULL, *out = NULL;
    if (!(j->graph = avfilter_graph_alloc()))
        return AVERROR(ENOMEM);
    j->graph->nb_threads = 2; /* plenty for `scale` */
    int r = avfilter_graph_create_filter(&j->src, avfilter_get_by_name(src), "in", args, NULL,
                                         j->graph);
    if (r >= 0)
        r = avfilter_graph_create_filter(&j->sink, avfilter_get_by_name(sink), "out", NULL, NULL,
                                         j->graph);
    if (r >= 0)
        r = avfilter_graph_parse2(j->graph, desc, &in, &out);
    if (r >= 0)
        r = avfilter_link(j->src, 0, in->filter_ctx, in->pad_idx);
    if (r >= 0)
        r = avfilter_link(out->filter_ctx, out->pad_idx, j->sink, 0);
    avfilter_inout_free(&in);
    avfilter_inout_free(&out);
    return r < 0 ? r : avfilter_graph_config(j->graph, NULL);
}

/* ---- audio ---- */

static int compress_audio(const cb_snapshot *in, const AVCodecContext *from, int stream,
                          int64_t bps, plist *out, AVCodecContext **enc)
{
    job j = { .stream = stream, .out = out };
    char args[160], desc[160];
    /* FLAC cannot be made small, so it becomes AAC. */
    const AVCodec *codec = avcodec_find_encoder_by_name(
        from->codec_id == AV_CODEC_ID_OPUS ? "libopus" : "aac");
    int r = open_decoder(&j, from);
    if (r >= 0 && !(j.enc = avcodec_alloc_context3(codec)))
        r = AVERROR(ENOMEM);
    if (r < 0)
        goto done;
    bool opus = from->codec_id == AV_CODEC_ID_OPUS;
    j.enc->sample_rate = from->sample_rate;
    j.enc->sample_fmt = opus ? AV_SAMPLE_FMT_FLT : AV_SAMPLE_FMT_FLTP;
    j.enc->time_base = (AVRational){ 1, from->sample_rate };
    j.enc->bit_rate = bps;
    j.enc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    if ((r = av_channel_layout_copy(&j.enc->ch_layout, &from->ch_layout)) < 0 ||
        (r = avcodec_open2(j.enc, codec, NULL)) < 0)
        goto done;
    snprintf(args, sizeof args, "time_base=1/%d:sample_rate=%d:sample_fmt=%s:channel_layout=stereo",
             from->sample_rate, from->sample_rate, av_get_sample_fmt_name(j.dec->sample_fmt));
    snprintf(desc, sizeof desc, "aformat=sample_fmts=%s,asetnsamples=n=%d:p=1",
             av_get_sample_fmt_name(j.enc->sample_fmt), j.enc->frame_size);
    if ((r = open_graph(&j, "abuffer", args, "abuffersink", desc)) >= 0)
        r = run(&j, in);
    if (r >= 0)
    {
        *enc = j.enc;
        j.enc = NULL;
    }
done:
    job_free(&j);
    return r;
}

/* ---- video ---- */

/* Slow, efficient encoders. Software ones on purpose: per megabyte they look
 * clearly better than the GPU's. */
typedef struct
{
    const char *codec, *name;
    int presets;
    const char *preset[PRESETS]; /* slow to fast */
    double speed[PRESETS];       /* roughly, next to each other */
    int effort[3];               /* which of them are the efforts */
    int level[3];                /* so many presets faster with High, Medium and Low */
    int crf;                     /* what every level aims for; the size limit may ask for more */
    int crf_max;                 /* worst the search may use */
    double halving;              /* a CRF step that roughly halves the size */
} vcodec;

/* Measured with Counter-Strike 2 at 1440p60: at the same size, a step faster costs H.265 less than one point of VMAF,
 * but 3 for the last. AV1 with Apex Legends at 1440p120, 8.3 Mbit/s, presets 4 to 9: 94.3, 93.9, 93.2, 92.5, 91.6, 89.9
 * (the worst 1% of the frames: 87.7, 86.8, 85.7, 84.5, 82.8, 81.0). In its two hardest stretches, at 9 Mbit/s, 4, 6, 7, 8 and 9: 83.4, 81.2, 80.2,
 * 78.5, 75.5, and the AV1 of an RX 9070 67.7. 10 bits, tune=0 and variance boost gained nothing. */
static const vcodec vcodecs[] = {
    { "av1", "libsvtav1", 7, { "4", "5", "6", "7", "8", "9", "10" }, { .43, .65, 1, 1.35, 1.7, 2.7, 3.7 }, { 0, 2, 4 }, { 0, 1, 3 }, 24, 63, 10 },
    { "hevc", "libx265", 5, { "slow", "medium", "fast", "veryfast", "ultrafast" }, { .4, 1, 1.5, 1.9, 3.1 }, { 0, 1, 2 }, { 0, 1, 2 }, 19, 51, 6 },
    { "h264", "libx264", 5, { "veryslow", "slow", "medium", "veryfast", "ultrafast" }, { .5, 1, 1.5, 4, 8 }, { 0, 1, 2 }, { 0, 1, 2 }, 18, 51, 6 },
};

/* Some distributions leave x264 and x265 out of their FFmpeg. Another format beats
 * a clip that ignores the size limit; AV1 comes last, as editors like it least. */
static const vcodec *choose(const char *codec)
{
    static const char *const order[] = { "hevc", "h264", "av1" };
    const vcodec *vc = vcodecs, *wanted;
    while (strcmp(vc->codec, codec))
        vc++;
    wanted = vc;
    for (int i = 0; i < 3 && !avcodec_find_encoder_by_name(vc->name); i++)
        for (vc = vcodecs; strcmp(vc->codec, order[i]);)
            vc++;
    if (vc != wanted)
        LOGW("this FFmpeg has no %s; using %s", wanted->name, vc->name);
    return vc;
}

static int pick(const char *const *names, const char *name)
{
    int i = 0;
    while (strcmp(names[i], name))
        i++;
    return i;
}

static int workers(void)
{
    int n = cb_background_threads();
    return n ? n : av_clip(av_cpu_count() / 4, 2, 8);
}

static int open_video_encoder(job *j, const AVCodecContext *from, const vcodec *vc, int crf,
                              int preset)
{
    const AVCodec *codec = avcodec_find_encoder_by_name(vc->name);
    if (!codec)
        return AVERROR_ENCODER_NOT_FOUND;
    AVCodecContext *x = j->enc = avcodec_alloc_context3(codec);
    if (!x)
        return AVERROR(ENOMEM);
    x->width = from->width;
    x->height = from->height;
    x->pix_fmt = AV_PIX_FMT_YUV420P;
    x->sample_aspect_ratio = (AVRational){ 1, 1 };
    x->time_base = from->time_base;
    x->framerate = from->framerate;
    x->gop_size = (int)(av_q2d(x->framerate) * 5);
    x->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    x->colorspace = AVCOL_SPC_BT709;
    x->color_primaries = AVCOL_PRI_BT709;
    x->color_trc = AVCOL_TRC_BT709;
    x->color_range = AVCOL_RANGE_MPEG;
    AVDictionary *opts = NULL;
    av_dict_set(&opts, "preset", vc->preset[preset], 0);
    av_dict_set_int(&opts, "crf", crf, 0);
    const int n = workers();
    char params[64];
    if (!strcmp(vc->name, "libsvtav1"))
    {
        /* A level, not a number: 2 keeps about three cores busy, and 3 six. */
        snprintf(params, sizeof params, "lp=%d", n >= 6 ? 3 : n >= 3 ? 2
                                                                     : 1);
        av_dict_set(&opts, "svtav1-params", params, 0);
    }
    else if (!strcmp(vc->name, "libx265"))
    {
        snprintf(params, sizeof params, "log-level=error:info=0:pools=%d", n); /* info: a note with the CRF, see next_leg */
        av_dict_set(&opts, "x265-params", params, 0);
    }
    else
    {
        x->thread_count = n;
        av_dict_set(&opts, "x264-params", "stitchable=1", 0); /* the CRF not in the headers, see next_leg */
    }
    int r = avcodec_open2(x, codec, &opts);
    av_dict_free(&opts);
    return r;
}

/* Leaves what is needed to write the video. An encoder that is done still holds on to a
 * gigabyte, and there may be more tries. */
static int close_encoder(AVCodecContext **enc)
{
    AVCodecContext *x = avcodec_alloc_context3(NULL);
    AVCodecParameters *par = avcodec_parameters_alloc();
    int r = x && par ? avcodec_parameters_from_context(par, *enc) : AVERROR(ENOMEM);
    if (r >= 0)
        r = avcodec_parameters_to_context(x, par);
    avcodec_parameters_free(&par);
    if (r < 0)
    {
        avcodec_free_context(&x);
        return r;
    }
    x->time_base = (*enc)->time_base;
    x->framerate = (*enc)->framerate;
    avcodec_free_context(enc);
    *enc = x;
    return 0;
}

/* ---- filling the limit ----
 *
 * No look at a few pieces tells the size of all of it better than to 10 or 15%, and a second try takes minutes. So the
 * video is made in legs of a few seconds, each by an encoder of its own, and the CRF of the next one makes up for what
 * the ones before took too much or too little. A step is about 7% of the size, which nobody sees, and it takes one at a
 * time. Every leg starts with a keyframe, which would be there anyway.
 *
 * For that it has to know what is still to come. The recording does not tell: its bitrate is the same for a menu and for a
 * fight. So the samples say where the clip is hard, and after a try that did not fit, what every leg took. Without, a clip that
 * began calmly and ended in a fight spent too much at first, and the next try did the same, up to eight times. */

#define LEGS 400
#define PIECES 8 /* of a sample: at most, and a sixth of the video */
#define PIECE 96 /* frames: three of SVT-AV1's groups */

/* How much more or less than the recording the frames around there take. */
typedef struct
{
    int n;
    int64_t at[PIECES]; /* pts */
    double ratio[PIECES];
} relief;

struct pace
{
    const vcodec *vc;
    int preset, crf, best; /* crf: of this leg; best: never lower */
    double step;           /* a CRF step that halves the size */
    double target, most_bytes;
    double guessed;        /* what all would take with the first leg's CRF; 0: not known */
    double trust;          /* as if so much of the video had been seen for that */
    int first;             /* CRF */
    int64_t start, length; /* pts */
    int leg, legs;
    double weight[LEGS], all; /* what each leg should take, next to the others */
    double took[LEGS];        /* what those that are done would have taken with the first CRF */
    int64_t before;           /* bytes of the legs that are done */
    double seen, seen_weight; /* what they would have taken with the first CRF */
    int least, most;          /* CRF, for the log */
};

static double ratio_at(const relief *h, int64_t pts)
{
    int i = 0;
    while (i < h->n && h->at[i] < pts)
        i++;
    if (!i || i == h->n)
        return h->n ? h->ratio[i ? i - 1 : 0] : 1;
    const double way = (double)(pts - h->at[i - 1]) / (double)FFMAX(h->at[i] - h->at[i - 1], 1);
    return h->ratio[i - 1] + (h->ratio[i] - h->ratio[i - 1]) * way;
}

static void pace_set(pace *p, const cb_snapshot *in, const AVCodecContext *from, double secs, const relief *h)
{
    const double fps = av_q2d(from->framerate);
    /* Whole groups of 5 seconds, see open_video_encoder. */
    int groups = secs < 100 ? 1 : 2;
    while (secs / (5 * groups) > LEGS - 1)
        groups *= 2;
    p->start = in->start;
    p->length = (int64_t)(fps * 5) * groups;
    p->legs = p->leg = 0;
    p->all = p->seen = p->seen_weight = 0;
    p->before = 0;
    p->least = p->most = p->first = p->crf;
    memset(p->weight, 0, sizeof p->weight);
    for (int i = 0; i < in->n; i++)
    {
        if (in->pkts[i]->stream_index)
            continue;
        int64_t k = av_clip64((in->pkts[i]->pts - p->start) / p->length, 0, LEGS - 1);
        const double w = in->pkts[i]->size * ratio_at(h, in->pkts[i]->pts);
        p->weight[k] += w;
        p->all += w;
        p->legs = FFMAX(p->legs, (int)k + 1);
    }
}

/* It did not fit: what all of it would take with the first CRF, and in `weight` what each leg would. `n` frames came out, and `bytes`. */
static double pace_learn(pace *p, int64_t bytes, int n)
{
    /* The leg it ended in, as far as it got. */
    const double part = (double)(n - p->leg * p->length) / (double)p->length;
    int known = p->leg;
    if (part > .2 && known < LEGS)
        p->took[known++] = (double)(bytes - p->before) * exp2((p->crf - p->first) / p->step) / FFMIN(part, 1);
    /* The rest is like the last ones were, next to what was expected of them. */
    double more = 0, than = 0;
    for (int i = FFMAX(known - 2, 0); i < known; i++)
    {
        more += p->took[i];
        than += p->weight[i];
    }
    p->all = 0;
    for (int i = 0; i < p->legs; i++)
        p->all += p->weight[i] = i < known ? p->took[i] : p->weight[i] * (than > 0 ? more / than : 1);
    return p->all;
}

/* The CRF for the next leg, now that `bytes` are there. */
static int pace_crf(pace *p, int64_t bytes)
{
    const double w = p->weight[p->leg];
    p->took[p->leg] = (double)(bytes - p->before) * exp2((p->crf - p->first) / p->step);
    p->seen += p->took[p->leg];
    p->seen_weight += w;
    p->before = bytes;
    double left = p->all;
    for (int i = 0; i <= p->leg; i++)
        left -= p->weight[i];
    const double trust = p->guessed ? p->trust : 0;
    double each = (p->seen + p->guessed * trust) / FFMAX(p->seen_weight + p->all * trust, 1);
    double need = each * left, have = p->target - (double)bytes, last = p->most_bytes - (double)bytes;
    int crf = have > 0 && need > 0 ? p->first + (int)ceil(p->step * log2(need / have) - .3) : p->vc->crf_max;
    crf = av_clip(crf, p->crf - 1, p->crf + 1);
    /* Slowly, unless it would not fit at all. */
    if (last <= 0 || need * exp2((p->first - crf) / p->step) > last)
        crf = av_clip(last > 0 && need > 0 ? p->first + (int)ceil(p->step * log2(need / last)) : p->vc->crf_max, crf, crf + 4);
    return av_clip(crf, p->best, p->vc->crf_max);
}

/* Before the frame `pts`: the next encoder, if a leg is done. */
static int next_leg(job *j, int64_t pts)
{
    pace *p = j->pace;
    if (p->leg + 1 >= p->legs || pts < p->start + (p->leg + 1) * p->length)
        return 0;
    int r = avcodec_send_frame(j->enc, NULL);
    if (r < 0 || (r = drain_encoder(j)) < 0)
        return r;
    const int before = p->crf;
    p->crf = pace_crf(p, j->out->bytes);
    p->leg++;
    AVCodecContext *old = j->enc;
    cb_background_workers(true);
    for (;;)
    {
        j->enc = NULL;
        r = open_video_encoder(j, j->from, p->vc, p->crf, p->preset);
        /* All legs share the headers in the file. */
        if (r < 0 || (j->enc->extradata_size == old->extradata_size &&
                      !memcmp(j->enc->extradata, old->extradata, (size_t)old->extradata_size)))
            break;
        if (p->crf == before)
        {
            r = AVERROR_BUG;
            break;
        }
        LOGN("%s needs other headers for crf %d than for %d; it stays", p->vc->name, p->crf, before);
        p->crf = before;
        avcodec_free_context(&j->enc);
    }
    cb_background_workers(false);
    avcodec_free_context(&old);
    p->least = FFMIN(p->least, p->crf);
    p->most = FFMAX(p->most, p->crf);
    return r;
}

/* Without `enc` it is a sample, which may give up with ETIMEDOUT. */
static int try_video(const cb_snapshot *in, const AVCodecContext *from, const vcodec *vc,
                     int crf, int preset, int64_t limit, int64_t until, pace *pace, atomic_int *progress, plist *out,
                     AVCodecContext **enc, bool *gpu)
{
    *gpu = *gpu && !cb_decoder_spared();
    job j = { .out = out, .limit = limit, .until = until, .pace = pace, .progress = progress, .gpu = *gpu, .sample = !enc };
    char args[256], desc[160];
    cb_background_workers(true);
    int r = open_decoder(&j, from);
    *gpu = j.gpu;
    if (r < 0 || (r = open_video_encoder(&j, from, vc, crf, preset)) < 0)
        goto done;
    /* The decoder knows its pixel format only after a frame; all of ours
     * produce 4:2:0, and `scale` adapts if that ever changes. */
    snprintf(args, sizeof args, "video_size=%dx%d:pix_fmt=%d:time_base=%d/%d:pixel_aspect=1/1:"
                                "colorspace=%d:range=%d",
             from->width, from->height, j.gpu ? AV_PIX_FMT_NV12 : AV_PIX_FMT_YUV420P,
             from->time_base.num, from->time_base.den, from->colorspace, from->color_range);
    /* `fps` repeats pictures where the recorder had to skip some: video editors
     * like to take the frame rate for constant, and the sound would drift. */
    int k = snprintf(desc, sizeof desc, "scale=out_color_matrix=bt709:out_range=tv,format=yuv420p");
    if (enc)
        snprintf(desc + k, sizeof desc - (size_t)k, ",fps=%d/%d", from->framerate.num, from->framerate.den);
    r = open_graph(&j, "buffer", args, "buffersink", desc);
    cb_background_workers(false);
    if (r >= 0)
        r = run(&j, in);
    if (r >= 0 && j.gpu && !j.decoded)
        r = AVERROR_EXTERNAL;
    if (r >= 0)
        *gpu = j.gpu;
    if (enc && r >= 0 && (r = close_encoder(&j.enc)) >= 0)
    {
        *enc = j.enc;
        j.enc = NULL;
    }
done:
    cb_background_workers(false);
    job_free(&j);
    return r;
}

/* *gpu: whether to decode with one; false afterwards if that did not work. */
static int compress_video(const cb_snapshot *in, const AVCodecContext *from, const vcodec *vc,
                          int crf, int preset, int64_t limit, int64_t until, pace *pace, atomic_int *progress, plist *out,
                          AVCodecContext **enc, bool *gpu)
{
    const struct pace fresh = pace ? *pace : (struct pace){ 0 };
    int r = try_video(in, from, vc, crf, preset, limit, until, pace, progress, out, enc, gpu);
    if (r < 0 && r != AVERROR(EFBIG) && r != AVERROR(ETIMEDOUT) && *gpu)
    {
        LOGI("could not decode with the GPU (%s); using the processor", av_err2str(r));
        plist_free(out);
        *gpu = false;
        if (pace)
            *pace = fresh;
        r = try_video(in, from, vc, crf, preset, limit, until, pace, progress, out, enc, gpu);
    }
    return r;
}

/* ---- a look at a few short pieces, before minutes go into a try ---- */

typedef struct
{
    double bytes, secs; /* what the whole video would take */
    relief where;       /* and where it is hard */
} guess;

/* 1 if there is a guess, 0 if the video is too short to be worth it. ETIMEDOUT if it took more than `most_secs` (0: whatever it
 * takes); then g->secs is about right, and there is no size. */
static int sample(const cb_snapshot *in, const AVCodecContext *from, const vcodec *vc, int crf,
                  int preset, int64_t pictures, double most_secs, bool *gpu, guess *g)
{
    int n = 0, k = 0, pieces = 0, r = 0;
    int64_t all = 0, taken = 0;
    relief where = { 0 };
    double was[PIECES] = { 0 };
    plist l = { 0 };
    AVPacket **v = malloc((size_t)in->n * sizeof *v), **sub = malloc(PIECES * PIECE * sizeof *sub);
    if (!v || !sub)
    {
        r = AVERROR(ENOMEM);
        goto done;
    }
    for (int i = 0; i < in->n; i++)
        if (in->pkts[i]->stream_index == 0)
        {
            v[n++] = in->pkts[i];
            all += in->pkts[i]->size;
        }
    const int most = FFMIN(PIECES, n / (6 * PIECE));
    if (most < 2)
        goto done;
    for (int next = 0; pieces < most; pieces++)
    {
        int at = FFMAX(next, (int)((int64_t)n * pieces / most));
        while (at < n && !(v[at]->flags & AV_PKT_FLAG_KEY))
            at++;
        if (at + PIECE > n)
            break;
        where.at[pieces] = v[at + PIECE / 2]->pts;
        for (next = at + PIECE; at < next; at++)
        {
            taken += v[at]->size;
            was[pieces] += v[at]->size;
            sub[k++] = v[at];
        }
    }
    if (!pieces)
        goto done;
    const cb_snapshot s = { .pkts = sub, .n = k };
    int64_t t = cb_now_ns();
    r = compress_video(&s, from, vc, crf, preset, 0, most_secs > 0 ? t + (int64_t)(most_secs * 1e9) : 0, NULL, NULL, &l, NULL, gpu);
    if (r == AVERROR(ETIMEDOUT))
    {
        /* Encoders hold on to frames at first, which makes them look slower than they are. */
        g->secs = (double)pictures / FFMAX(l.n + 32, 32) * (double)(cb_now_ns() - t) / 1e9;
        LOGN("a sample with crf %d, preset %s: too slow, after %d of %d frames in %.0f s", crf, vc->preset[preset], l.n, k, (double)(cb_now_ns() - t) / 1e9);
    }
    if (r < 0)
        goto done;
    /* Each piece starts with a whole picture, but in the clip there is one in five seconds. */
    double whole = 0, rest = 0, wholes = (double)pictures / (av_q2d(from->framerate) * 5) + 1;
    const double apart = av_q2d(from->framerate) * 5;
    for (int i = 0; i < l.n; i++)
    {
        const int64_t at = l.p[i]->pts;
        *(at % PIECE ? &rest : &whole) += l.p[i]->size;
        if (at >= 0 && at < (int64_t)pieces * PIECE)
            where.ratio[at / PIECE] += l.p[i]->size * (at % PIECE ? 1 : FFMIN(PIECE / apart, 1)) / FFMAX(was[at / PIECE], 1);
    }
    where.n = pieces;
    g->where = where;
    /* What was hard to record is hard to compress, so the recording tells how the pieces
     * compare to all of it. */
    g->bytes = (whole / pieces * wholes + rest / (k - pieces) * ((double)pictures - wholes)) *
               ((double)all / n) / ((double)taken / k);
    g->secs = (double)pictures / k * (double)(cb_now_ns() - t) / 1e9;
    LOGN("a sample with crf %d, preset %s: %.1f MB in %.0f s", crf, vc->preset[preset], g->bytes / 1e6, g->secs);
    r = 1;
done:
    plist_free(&l);
    free(v);
    free(sub);
    return r;
}

/* ---- */

/* So much of the limit is aimed for. */
#define FILL .96

/* Between a CRF that is too big and one that fits, the estimate can be far off
 * if the size changes in a jump. Staying off the edges narrows it down anyway. */
static int narrow(int crf, int too_big, int fits)
{
    int gap = fits - too_big, edge = FFMAX(1, gap / 4);
    return gap < 2 ? fits : av_clip(crf, too_big + edge, fits - edge);
}

int cb_compress(cb_snapshot *snap, cb_mux_stream *st, int n_st, const cb_compress_opts *o,
                atomic_int *progress, char *err, size_t errn)
{
    const int64_t max_bytes = o->max_bytes;
    const int level = pick((const char *[]){ "high", "balanced", "small" }, o->quality);
    /* Close enough to the limit: another try can take minutes, and a fifth more data is
     * hardly seen. Whoever asks for passes wants to get closer, whatever it takes. */
    const double full = o->passes ? 0.98 : 0.8;
    const vcodec *vc = choose(o->codec);
    /* The level is about the work alone: all aim for the same quality, and for the same size if there is a limit. */
    int preset = FFMIN(vc->effort[pick((const char *[]){ "slow", "normal", "fast" }, o->effort)] + vc->level[level], vc->presets - 1);
    AVCodecContext *enc[MAX_STREAMS] = { 0 }, *best = NULL;
    plist audio = { 0 }, video = { 0 };
    int64_t abytes = 0, vbytes = 0, last = snap->start;
    bool gpu = !cb_decoder_spared();
    int apkts = 0, vpkts = 0, r = 0;

    for (int i = 0; i < snap->n; i++)
    {
        AVPacket *p = snap->pkts[i];
        if (p->stream_index)
        {
            abytes += p->size;
            apkts++;
        }
        else
        {
            vbytes += p->size;
            vpkts++;
            last = FFMAX(last, p->pts);
        }
    }
    const int64_t begun = cb_now_ns();
    double secs = FFMAX((last - snap->start + 1) * av_q2d(snap->start_tb), 0.1);
    int n_audio = n_st - 1;

    /* Sound may take a fifth of the file before it has to shrink too. */
    bool shrink_audio = max_bytes && n_audio && abytes > max_bytes / 5;
    if (shrink_audio)
    {
        int64_t bps = (int64_t)(max_bytes / 5 * 8 / secs / n_audio);
        bps = FFMIN(FFMAX(bps, 32000), 128000);
        for (int i = 1; i < n_st && r >= 0; i++)
            r = compress_audio(snap, st[i].enc, i, bps, &audio, &enc[i]);
        if (r < 0)
        {
            snprintf(err, errn, "could not compress the audio: %s", av_err2str(r));
            goto fail;
        }
        abytes = audio.bytes;
        apkts = audio.n;
    }

    /* Never 0, which would mean no limit. */
    int64_t room = max_bytes ? FFMAX(max_bytes - abytes - overhead(apkts + vpkts), 1) : 0;

    /* Constant quality spends bits where the picture needs them. To meet a
     * size, look for the lowest CRF (best quality) that fits. The resolution
     * and frame rate are never touched. */
    int crf = vc->crf, too_big = crf - 1, fits = vc->crf_max + 1;
    /* How long it may take, in lengths of the clip: enough for presets 5, 7 and 9 of AV1 at 1440p120 on 8 threads of a 7950X3D. */
    const double budget = o->passes ? 1e9 : secs * (double[]){ 6, 2.5, 1.5 }[level];
#define LEFT (budget - (cb_now_ns() - begun) / 1e9)
    const int64_t pictures = (int64_t)(secs * av_q2d(st[0].enc->framerate) + .5);
    guess g = { 0 };
    double step = vc->halving, was = 0; /* what halves this video, and the last sample's size */
    int at = 0, guess_crf = -1;
    bool slowed = level || strcmp(o->effort, "normal"); /* only "High" takes its time */
    for (int i = 0; i < 6; i++)
    {
        const bool fastest = preset + 1 == vc->presets;
        if (fastest && !room) /* nothing left to choose */
            break;
        /* A sample is a sixth of the clip at most. If it takes a fifth of the time that is left, all of it takes too long. */
        r = sample(snap, st[0].enc, vc, crf, preset, pictures, fastest || o->passes ? 0 : FFMAX(LEFT * .2, 1), &gpu, &g);
        if (r == AVERROR(ETIMEDOUT))
        {
            r = 0;
            double takes = g.secs;
            do
                takes *= vc->speed[preset] / vc->speed[preset + 1];
            while (++preset + 1 < vc->presets && takes > LEFT);
            slowed = true;
            was = 0;
            continue;
        }
        if (r <= 0)
            break;
        const int before = crf, slower = preset;
        const double size = log2(g.bytes);
        if (was && abs(crf - at) > 1 && (size < was) == (crf > at))
            step = av_clipd((crf - at) / (was - size), vc->halving / 3, vc->halving * 2);
        was = size;
        at = guess_crf = crf;
        /* The rest is made up for on the way, see `pace`. */
        const double off = room ? size - log2(room * FILL) : 0;
        if (off > .08 || (off < -.12 && crf > vc->crf))
            crf = av_clip(crf + (int)ceil(step * off), vc->crf, vc->crf_max);
        /* A higher CRF is faster too, but on a slow computer every sample takes long. */
        double takes = g.secs / (crf - before < 3 ? 1 : 1.3);
        for (; preset + 1 < vc->presets && takes > LEFT; preset++)
            takes *= vc->speed[preset] / vc->speed[preset + 1];
        /* The limit costs quality, so whatever time there is goes into getting some back. */
        while (!slowed && preset <= slower && preset && room && crf > vc->crf &&
               takes * vc->speed[preset] / vc->speed[preset - 1] < LEFT * .8)
        {
            takes *= vc->speed[preset] / vc->speed[preset - 1];
            preset--;
        }
        slowed = true;
        if (preset != slower)
            was = 0; /* sizes do not compare */
        /* So close that another look would not tell more. */
        if (preset == slower && (abs(crf - before) < 2 || (step != vc->halving && abs(crf - before) < 4)))
            break;
    }
    if (r < 0)
    {
        snprintf(err, errn, "could not compress the video: %s", av_err2str(r));
        goto fail;
    }
    struct pace learned = { 0 }; /* from a try that did not fit */
    for (int i = 0; i < ATTEMPTS && too_big + 1 < fits; i++)
    {
        plist l = { 0 };
        AVCodecContext *x = NULL;
        int64_t t = cb_now_ns();
        cb_compress_tries++;
        /* The worst quality is the last resort: take it even if it is over.
         * Always stop if this would only make the recording larger. */
        bool last_resort = crf == vc->crf_max;
        int64_t limit = room && !last_resort ? FFMIN(room, vbytes) : vbytes;
        LOGN("try %d: %s, crf %d, preset %s, at most %.1f MB, decoding on the %s; %.0f s left of %.0f", i + 1, vc->name, crf, vc->preset[preset],
             (double)limit / 1e6, gpu ? "graphics card if it can" : "processor", o->passes ? 0. : LEFT, o->passes ? 0. : budget);
        struct pace p = { .vc = vc, .preset = preset, .crf = crf, .best = vc->crf, .step = step, .target = room * FILL, .trust = .1, .most_bytes = room * .985 };
        if (guess_crf >= 0)
            p.guessed = g.bytes * exp2((guess_crf - crf) / step);
        pace_set(&p, snap, st[0].enc, secs, &g.where);
        if (learned.all > 0)
        {
            memcpy(p.weight, learned.weight, sizeof p.weight);
            p.all = learned.all;
            p.guessed = learned.all * exp2((learned.first - crf) / step);
            /* Calm legs say nothing about the fight that was measured. */
            p.trust = 2;
        }
        r = compress_video(snap, st[0].enc, vc, crf, preset, limit, 0, room && p.legs > 1 ? &p : NULL, progress, &l, &x, &gpu);
        double took = (cb_now_ns() - t) / 1e9;
        if (r == AVERROR(EFBIG))
        {
            /* It stopped part way, so how far it got says how far off it is. */
            const int out = l.n;
            const int64_t gone = l.bytes;
            double done = (double)FFMAX(out, 1) / vpkts;
            plist_free(&l);
            if (limit == vbytes)
            {
                LOGI("the recording is already as small as %s would make it", vc->name);
                r = 0;
                goto fail; /* keep everything as it is */
            }
            LOGI("crf %d does not fit (%.1f s)", crf, took);
            too_big = crf;
            int more = (int)ceil(vc->halving * log2(1 / done));
            if (room && p.legs > 1)
            {
                const double all = pace_learn(&p, gone, out);
                more = (int)ceil(step * log2(all / (room * FILL)) - .3);
                LOGN("it came to leg %d of %d, with crf %d to %d; now that it is known where the clip is hard, crf %d should do", p.leg + 1, p.legs,
                     p.least, p.most, av_clip(crf + FFMAX(more, 1), 0, vc->crf_max));
                learned = p;
            }
            crf += FFMAX(1, more);
            crf = best ? narrow(crf, too_big, fits) : FFMIN(crf, fits - 1);
            continue;
        }
        if (r < 0)
        {
            plist_free(&l);
            snprintf(err, errn, "could not compress the video: %s", av_err2str(r));
            goto fail;
        }
        LOGI("compressed %.1f MB of video to %.1f MB with %s, crf %d (%.1f s)", vbytes / 1e6,
             l.bytes / 1e6, vc->name, crf, took);
        if (room && p.legs > 1)
            LOGN("that is %.0f%% of the room, in %d legs with crf %d to %d", 100. * (double)l.bytes / (double)room, p.legs, p.least, p.most);
        plist_free(&video);
        avcodec_free_context(&best);
        video = l;
        best = x;
        fits = crf;
        if (!room || l.bytes > room * full || (o->passes && i + 1 >= o->passes))
            break;
        /* The quality asked for was fine already, or there is nothing in between. */
        if (too_big + 1 >= fits || took > LEFT)
            break;
        crf = narrow(crf - (int)(vc->halving * log2((double)room / l.bytes)), too_big, fits);
        if (crf == fits)
            break;
    }
    r = 0;
    if (!best)
    {
        snprintf(err, errn, "could not get the clip down to %.1f MB", max_bytes / 1e6);
        r = AVERROR(ENOSPC);
        goto fail;
    }

    /* Swap the packets in. Audio that was left alone moves over. */
    int total = video.n + (shrink_audio ? audio.n : apkts), n = 0;
    AVPacket **pkts = calloc(total, sizeof *pkts);
    if (!pkts)
    {
        snprintf(err, errn, "out of memory");
        r = AVERROR(ENOMEM);
        goto fail;
    }
    for (int i = 0; i < video.n; i++)
        pkts[n++] = video.p[i];
    for (int i = 0; i < audio.n; i++)
        pkts[n++] = audio.p[i];
    for (int i = 0; i < snap->n; i++)
    {
        if (!shrink_audio && snap->pkts[i]->stream_index)
            pkts[n++] = snap->pkts[i];
        else
            av_packet_free(&snap->pkts[i]);
    }
    free(video.p);
    free(audio.p);
    free(snap->pkts);
    snap->pkts = pkts;
    snap->n = n;
    st[0].enc = best;
    for (int i = 1; i < n_st; i++)
        if (enc[i])
            st[i].enc = enc[i];
    return 0;
fail:
    plist_free(&audio);
    plist_free(&video);
    avcodec_free_context(&best);
    for (int i = 0; i < n_st; i++)
        avcodec_free_context(&enc[i]);
    return r;
}
