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
#define PRESETS 5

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
    atomic_int *progress;
} job;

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
        }
        if ((r = av_buffersrc_add_frame(j->src, j->f)) < 0 || (r = drain_filter(j)) < 0)
            return r;
    }
    return r == AVERROR(EAGAIN) || r == AVERROR_EOF ? 0 : r;
}

static int run(job *j, const cb_snapshot *in)
{
    int r = 0;
    for (int i = 0; i < in->n && r >= 0; i++)
    {
        if (in->pkts[i]->stream_index != j->stream)
            continue;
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
    const char *preset[PRESETS]; /* slow to fast; the first three are the efforts */
    double speed[PRESETS];       /* roughly, next to each other */
    int crf[3];                  /* per quality */
    int crf_max;                 /* worst the search may use */
    double halving;              /* a CRF step that roughly halves the size */
} vcodec;

/* Measured with Counter-Strike 2 at 1440p60. At the same size, a step faster costs AV1 2 points of
 * VMAF, two steps 5; H.265 less than one a step, but 3 for the last. */
static const vcodec vcodecs[] = {
    { "av1", "libsvtav1", { "4", "6", "8", "9", "10" }, { .4, 1, 1.7, 2.3, 3.2 }, { 24, 32, 40 }, 63, 10 },
    { "hevc", "libx265", { "slow", "medium", "fast", "veryfast", "ultrafast" }, { .4, 1, 1.5, 1.9, 3.1 }, { 19, 23, 28 }, 51, 6 },
    { "h264", "libx264", { "veryslow", "slow", "medium", "veryfast", "ultrafast" }, { .5, 1, 1.5, 4, 8 }, { 18, 21, 26 }, 51, 6 },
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
        snprintf(params, sizeof params, "log-level=error:pools=%d", n);
        av_dict_set(&opts, "x265-params", params, 0);
    }
    else
    {
        x->thread_count = n;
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

/* Without `enc` it is a sample. */
static int try_video(const cb_snapshot *in, const AVCodecContext *from, const vcodec *vc,
                     int crf, int preset, int64_t limit, atomic_int *progress, plist *out,
                     AVCodecContext **enc, bool *gpu)
{
    job j = { .out = out, .limit = limit, .progress = progress, .gpu = *gpu, .sample = !enc };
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
                          int crf, int preset, int64_t limit, atomic_int *progress, plist *out,
                          AVCodecContext **enc, bool *gpu)
{
    int r = try_video(in, from, vc, crf, preset, limit, progress, out, enc, gpu);
    if (r < 0 && r != AVERROR(EFBIG) && *gpu)
    {
        LOGI("could not decode with the GPU (%s); using the processor", av_err2str(r));
        plist_free(out);
        *gpu = false;
        r = try_video(in, from, vc, crf, preset, limit, progress, out, enc, gpu);
    }
    return r;
}

/* ---- a look at a few short pieces, before minutes go into a try ---- */

#define PIECES 8 /* at most, and a sixth of the video */
#define PIECE 96 /* pictures: three of SVT-AV1's groups */

typedef struct
{
    double bytes, secs; /* what the whole video would take */
} guess;

/* 1 if there is a guess, 0 if the video is too short to be worth it. */
static int sample(const cb_snapshot *in, const AVCodecContext *from, const vcodec *vc, int crf,
                  int preset, int64_t pictures, bool *gpu, guess *g)
{
    int n = 0, k = 0, pieces = 0, r = 0;
    int64_t all = 0, taken = 0;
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
        for (next = at + PIECE; at < next; at++)
        {
            taken += v[at]->size;
            sub[k++] = v[at];
        }
    }
    if (!pieces)
        goto done;
    const cb_snapshot s = { .pkts = sub, .n = k };
    int64_t t = cb_now_ns();
    if ((r = compress_video(&s, from, vc, crf, preset, 0, NULL, &l, NULL, gpu)) < 0)
        goto done;
    /* Each piece starts with a whole picture, but in the clip there is one in five seconds. */
    double whole = 0, rest = 0, wholes = (double)pictures / (av_q2d(from->framerate) * 5) + 1;
    for (int i = 0; i < l.n; i++)
        *(l.p[i]->pts % PIECE ? &rest : &whole) += l.p[i]->size;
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
    const int quality = pick((const char *[]){ "high", "balanced", "small" }, o->quality);
    int preset = pick((const char *[]){ "slow", "normal", "fast" }, o->effort);
    /* Close enough to the limit: another try can take minutes, and a fifth more data is
     * hardly seen. Whoever asks for passes wants to get closer, whatever it takes. */
    const double full = o->passes ? 0.98 : 0.8;
    const vcodec *vc = choose(o->codec);
    AVCodecContext *enc[MAX_STREAMS] = { 0 }, *best = NULL;
    plist audio = { 0 }, video = { 0 };
    int64_t abytes = 0, vbytes = 0, last = snap->start;
    bool gpu = true;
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
    int crf = vc->crf[quality], too_big = crf - 1, fits = vc->crf_max + 1;
    /* How long it may take, in lengths of the clip. */
    const double budget = o->passes ? 1e9 : secs * (double[]){ 5, 3, 1 }[quality];
#define LEFT (budget - (cb_now_ns() - begun) / 1e9)
    const int64_t pictures = (int64_t)(secs * av_q2d(st[0].enc->framerate) + .5);
    guess g = { 0 };
    double step = vc->halving, was = 0; /* what halves this video, and the last sample's size */
    int at = 0;
    for (int i = 0; i < 5; i++)
    {
        if ((r = sample(snap, st[0].enc, vc, crf, preset, pictures, &gpu, &g)) <= 0)
            break;
        const int before = crf, slower = preset;
        const double size = log2(g.bytes);
        if (was && abs(crf - at) > 1 && (size < was) == (crf > at))
            step = av_clipd((crf - at) / (was - size), vc->halving / 3, vc->halving * 2);
        was = size;
        at = crf;
        /* A bit less than there is room for, as a miss costs a whole try. */
        const double off = room ? size - log2(room * .92) : 0;
        if (off > .08 || (off < -.25 && crf > vc->crf[quality]))
            crf = av_clip(crf + (int)ceil(step * off), vc->crf[quality], vc->crf_max);
        /* A higher CRF is faster too, but on a slow computer every sample takes long. */
        double takes = g.secs / (crf - before < 3 ? 1 : 1.3);
        for (; preset + 1 < PRESETS && takes > LEFT; preset++)
            takes *= vc->speed[preset] / vc->speed[preset + 1];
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
    for (int i = 0; i < ATTEMPTS && too_big + 1 < fits; i++)
    {
        plist l = { 0 };
        AVCodecContext *x = NULL;
        int64_t t = cb_now_ns();
        /* The worst quality is the last resort: take it even if it is over.
         * Always stop if this would only make the recording larger. */
        bool last_resort = crf == vc->crf_max;
        int64_t limit = room && !last_resort ? FFMIN(room, vbytes) : vbytes;
        LOGN("try %d: %s, crf %d, preset %s, at most %.1f MB, decoding on the %s; %.0f s left of %.0f", i + 1, vc->name, crf, vc->preset[preset],
             (double)limit / 1e6, gpu ? "graphics card if it can" : "processor", o->passes ? 0. : LEFT, o->passes ? 0. : budget);
        r = compress_video(snap, st[0].enc, vc, crf, preset, limit, progress, &l, &x, &gpu);
        double took = (cb_now_ns() - t) / 1e9;
        if (r == AVERROR(EFBIG))
        {
            /* It stopped part way, so how far it got says how far off it is. */
            double done = (double)FFMAX(l.n, 1) / vpkts;
            plist_free(&l);
            if (limit == vbytes)
            {
                LOGI("the recording is already as small as %s would make it", vc->name);
                r = 0;
                goto fail; /* keep everything as it is */
            }
            LOGI("crf %d does not fit (%.1f s)", crf, took);
            too_big = crf;
            crf += FFMAX(1, (int)ceil(vc->halving * log2(1 / done)));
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
