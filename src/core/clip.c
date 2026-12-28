/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/clip.h"
#include "core/decoder.h"
#include "core/os.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FAIL(...) \
    do \
    { \
        snprintf(err, errn, __VA_ARGS__); \
        goto fail; \
    } while (0)

struct cb_clip
{
    AVFormatContext *f;
    AVCodecContext *dec;
    AVStream *st;
    AVPacket *pkt;
    AVFrame *frame, *copy; /* the picture, and once needed its copy from the GPU */
    struct SwsContext *sws;
    int64_t zero;      /* the file's first moment, in the stream's time base */
    int64_t at, shown; /* where the last seek went, and the last picture since */
    int flushing;
    bool gpu, proven, again; /* again: pictures up to `shown` come a second time */
    int pictures;
    cb_clip_info info;
};

/* ---- opening ---- */

static int open_file(AVFormatContext **f, const char *path, char *err, size_t errn)
{
    int r = avformat_open_input(f, path, NULL, NULL);
    if (r >= 0)
        r = avformat_find_stream_info(*f, NULL);
    if (r < 0)
        snprintf(err, errn, "cannot open the clip: %s", av_err2str(r));
    return r;
}

static int64_t file_start(const AVFormatContext *f, const AVStream *st)
{
    return f->start_time == AV_NOPTS_VALUE ? 0
                                           : av_rescale_q(f->start_time, AV_TIME_BASE_Q, st->time_base);
}

cb_clip *cb_clip_open(const char *path, char *err, size_t errn)
{
    cb_clip *c = calloc(1, sizeof *c);
    if (!c)
        FAIL("out of memory");
    av_log_set_level(AV_LOG_ERROR); /* what matters is returned */
    c->pkt = av_packet_alloc();
    c->frame = av_frame_alloc();
    c->copy = av_frame_alloc();
    if (!c->pkt || !c->frame || !c->copy)
        FAIL("out of memory");
    if (open_file(&c->f, path, err, errn) < 0)
        goto fail;
    int v = av_find_best_stream(c->f, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    if (v < 0)
        FAIL("there is no video in this file");
    c->st = c->f->streams[v];
    c->zero = file_start(c->f, c->st);
    c->at = c->zero;
    c->shown = AV_NOPTS_VALUE;
    c->gpu = true;
    if (!(c->dec = cb_decoder_open(c->st->codecpar, c->st->time_base, 0, &c->gpu)))
        FAIL("cannot play this kind of video (%s)", avcodec_get_name(c->st->codecpar->codec_id));

    cb_clip_info *i = &c->info;
    i->seconds = c->f->duration > 0 ? c->f->duration / (double)AV_TIME_BASE : 0;
    i->width = c->dec->width;
    i->height = c->dec->height;
    i->fps = av_q2d(av_guess_frame_rate(c->f, c->st, NULL));
    if (!(i->fps > 0))
        i->fps = 60;
    if (i->seconds <= 0 || i->seconds > CB_CLIP_MAX_SECONDS)
        FAIL("this works with clips of up to %d minutes", CB_CLIP_MAX_SECONDS / 60);
    for (unsigned k = 0; k < c->f->nb_streams; k++)
    {
        AVStream *st = c->f->streams[k];
        if (st->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && i->n_tracks < CB_CLIP_TRACKS)
        {
            const AVDictionaryEntry *t = av_dict_get(st->metadata, "title", NULL, 0);
            if (!t) /* where MP4 keeps it */
                t = av_dict_get(st->metadata, "handler_name", NULL, 0);
            char *name = i->track[i->n_tracks++];
            if (t && *t->value && strcmp(t->value, "SoundHandler"))
                snprintf(name, sizeof i->track[0], "%s", t->value);
            else
                snprintf(name, sizeof i->track[0], "Track %d", i->n_tracks);
        }
        if (st != c->st)
            st->discard = AVDISCARD_ALL;
    }
    return c;
fail:
    cb_clip_close(&c);
    return NULL;
}

void cb_clip_close(cb_clip **pc)
{
    cb_clip *c = *pc;
    if (!c)
        return;
    sws_freeContext(c->sws);
    avcodec_free_context(&c->dec);
    avformat_close_input(&c->f);
    av_packet_free(&c->pkt);
    av_frame_free(&c->frame);
    av_frame_free(&c->copy);
    free(c);
    *pc = NULL;
}

const cb_clip_info *cb_clip_get_info(const cb_clip *c)
{
    return &c->info;
}
int cb_clip_on_gpu(const cb_clip *c)
{
    return c->gpu;
}

/* ---- pictures ---- */

static int seek(cb_clip *c, int64_t ts)
{
    int r = av_seek_frame(c->f, c->st->index, ts, AVSEEK_FLAG_BACKWARD);
    avcodec_flush_buffers(c->dec);
    c->flushing = 0;
    return r;
}

int cb_clip_seek(cb_clip *c, double t)
{
    c->at = c->zero + llrint(FFMAX(t, 0) / av_q2d(c->st->time_base));
    c->shown = AV_NOPTS_VALUE;
    c->again = false;
    return seek(c, c->at);
}

/* The current picture in ordinary memory, or NULL. */
static const AVFrame *picture(cb_clip *c)
{
    if (!c->frame->hw_frames_ctx)
        return c->frame->data[0] ? c->frame : NULL;
    if (!c->copy->data[0] && cb_decoder_fetch(c->copy, c->frame, AV_PIX_FMT_NONE) < 0)
        return NULL;
    return c->copy;
}

/* 1, 0 at the end, or an AVERROR. */
static int decode(cb_clip *c)
{
    int r;
    while ((r = avcodec_receive_frame(c->dec, c->frame)) == AVERROR(EAGAIN) && !c->flushing)
    {
        r = av_read_frame(c->f, c->pkt);
        if (r == AVERROR_EOF)
        {
            c->flushing = 1;
            avcodec_send_packet(c->dec, NULL);
            continue;
        }
        if (r < 0)
            return r;
        if (c->pkt->stream_index == c->st->index)
            r = avcodec_send_packet(c->dec, c->pkt);
        av_packet_unref(c->pkt);
        /* One bad picture is no reason to stop, unless it is the GPU's fault. */
        if (r < 0 && (c->gpu || r != AVERROR_INVALIDDATA))
            return r;
    }
    if (r == AVERROR_EOF || r == AVERROR(EAGAIN))
        return 0;
    return r < 0 ? r : 1;
}

/* Goes on without the GPU, from the same place. */
static int leave_gpu(cb_clip *c)
{
    LOGI("the GPU cannot decode this clip; using the processor");
    av_frame_unref(c->frame);
    avcodec_free_context(&c->dec);
    c->gpu = false;
    if (!(c->dec = cb_decoder_open(c->st->codecpar, c->st->time_base, 0, &c->gpu)))
        return AVERROR_DECODER_NOT_FOUND;
    c->again = c->shown != AV_NOPTS_VALUE;
    return seek(c, c->again ? c->shown : c->at);
}

int cb_clip_next(cb_clip *c, double *t)
{
    int r;
    do
    {
        av_frame_unref(c->copy);
        r = decode(c);
        if (c->gpu)
        {
            if (r > 0 && cb_decoder_break_after && ++c->pictures > cb_decoder_break_after)
                r = AVERROR_EXTERNAL;
            /* The first one shows whether it works at all. */
            if (r < 0 || (!c->proven && (r == 0 || !picture(c))))
            {
                if ((r = leave_gpu(c)) < 0)
                    return r;
                av_frame_unref(c->copy);
                r = decode(c);
            }
            c->proven = true;
        }
        if (r <= 0)
            return r;
        c->frame->pts = c->frame->best_effort_timestamp;
    } while (c->again && c->frame->pts <= c->shown);
    c->again = false;
    c->shown = c->frame->pts;
    *t = (c->frame->pts - c->zero) * av_q2d(c->st->time_base);
    return 1;
}

/* Converts c->frame to `fmt` at w x h. */
static int convert(cb_clip *c, uint8_t *const *data, const int *stride, int w, int h,
                   enum AVPixelFormat fmt, int range)
{
    const AVFrame *f = picture(c);
    if (!f)
        return AVERROR(EINVAL);
    c->sws = sws_getCachedContext(c->sws, f->width, f->height, f->format, w, h, fmt,
                                  SWS_BILINEAR, NULL, NULL, NULL);
    if (!c->sws)
        return AVERROR(EINVAL);
    const int *bt709 = sws_getCoefficients(SWS_CS_ITU709);
    const int *in = f->colorspace == AVCOL_SPC_BT470BG || f->colorspace == AVCOL_SPC_SMPTE170M
                      ? sws_getCoefficients(SWS_CS_ITU601)
                      : bt709;
    sws_setColorspaceDetails(c->sws, in, f->color_range == AVCOL_RANGE_JPEG, bt709, range, 0,
                             1 << 16, 1 << 16);
    int r = sws_scale(c->sws, (const uint8_t *const *)f->data, f->linesize, 0, f->height, data,
                      stride);
    return r < 0 ? r : 0;
}

int cb_clip_draw(cb_clip *c, uint8_t *pixels, int w, int h, int stride)
{
    return convert(c, (uint8_t *[4]){ pixels }, (int[4]){ stride }, w, h, AV_PIX_FMT_BGR0, 1);
}

/* ---- sound ---- */

typedef struct
{
    AVCodecContext *dec;
    SwrContext *swr;
    int64_t zero, cap;
} listener;

static int hear(cb_clip_sound *s, int i, listener *l, const AVFrame *f)
{
    int max = swr_get_out_samples(l->swr, f ? f->nb_samples : 0);
    if (max <= 0)
        return max;
    int64_t at = s->frames[i];
    if (f && f->pts != AV_NOPTS_VALUE)
    {
        int64_t t = av_rescale_q(f->pts - l->zero, l->dec->pkt_timebase,
                                 (AVRational){ 1, CB_CLIP_RATE });
        /* Where the track starts, or goes on after a hole. */
        if (!at || t - at > CB_CLIP_RATE / 10)
            at = FFMAX(t, at);
    }
    if (at + max > (int64_t)CB_CLIP_RATE * (CB_CLIP_MAX_SECONDS + 60))
        return AVERROR(EFBIG);
    if (at + max > l->cap)
    {
        int64_t cap = FFMAX(l->cap * 2, at + max + CB_CLIP_RATE * 10);
        int16_t *p = realloc(s->pcm[i], (size_t)cap * 4);
        if (!p)
            return AVERROR(ENOMEM);
        s->pcm[i] = p;
        l->cap = cap;
    }
    memset(s->pcm[i] + s->frames[i] * 2, 0, (size_t)(at - s->frames[i]) * 4);
    uint8_t *out = (uint8_t *)(s->pcm[i] + at * 2);
    int n = swr_convert(l->swr, &out, max, f ? (const uint8_t **)f->extended_data : NULL,
                        f ? f->nb_samples : 0);
    if (n > 0)
        s->frames[i] = at + n;
    return n;
}

int cb_clip_sound_load(cb_clip_sound *s, const char *path, char *err, size_t errn)
{
    AVFormatContext *f = NULL;
    AVPacket *pkt = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    listener l[CB_CLIP_TRACKS] = { 0 };
    int of[CB_CLIP_TRACKS], ok = -1, r = 0;
    memset(s, 0, sizeof *s);
    if (!pkt || !frame)
        FAIL("out of memory");
    if (open_file(&f, path, err, errn) < 0)
        goto fail;
    for (unsigned k = 0; k < f->nb_streams; k++)
    {
        AVStream *st = f->streams[k];
        if (st->codecpar->codec_type != AVMEDIA_TYPE_AUDIO || s->n == CB_CLIP_TRACKS)
        {
            st->discard = AVDISCARD_ALL;
            continue;
        }
        listener *x = &l[s->n];
        AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
        x->zero = file_start(f, st);
        bool gpu = false;
        if (!(x->dec = cb_decoder_open(st->codecpar, st->time_base, 1, &gpu)))
            FAIL("cannot play this kind of sound (%s)", avcodec_get_name(st->codecpar->codec_id));
        r = swr_alloc_set_opts2(&x->swr, &stereo, AV_SAMPLE_FMT_S16, CB_CLIP_RATE,
                                &x->dec->ch_layout, x->dec->sample_fmt, x->dec->sample_rate, 0, NULL);
        if (r < 0 || (r = swr_init(x->swr)) < 0)
            FAIL("cannot convert the sound: %s", av_err2str(r));
        of[s->n++] = (int)k;
    }
    for (bool end = !s->n; !end;)
    {
        end = av_read_frame(f, pkt) < 0;
        for (int i = 0; i < s->n && r >= 0; i++)
        {
            if (!end && pkt->stream_index != of[i])
                continue;
            avcodec_send_packet(l[i].dec, end ? NULL : pkt);
            while (r >= 0 && avcodec_receive_frame(l[i].dec, frame) >= 0)
                r = hear(s, i, &l[i], frame);
            if (end && r >= 0)
                r = hear(s, i, &l[i], NULL);
        }
        av_packet_unref(pkt);
        if (r < 0)
            FAIL("cannot read the sound: %s", av_err2str(r));
    }
    ok = 0;
fail:
    for (int i = 0; i < CB_CLIP_TRACKS; i++)
    {
        avcodec_free_context(&l[i].dec);
        swr_free(&l[i].swr);
    }
    if (ok < 0)
        cb_clip_sound_free(s);
    avformat_close_input(&f);
    av_packet_free(&pkt);
    av_frame_free(&frame);
    return ok;
}

void cb_clip_sound_free(cb_clip_sound *s)
{
    for (int i = 0; i < s->n; i++)
        free(s->pcm[i]);
    memset(s, 0, sizeof *s);
}

void cb_clip_sound_mix(const cb_clip_sound *s, unsigned tracks, const int *volume, int64_t at,
                       int16_t *out, int frames)
{
    for (int k = 0; k < frames; k++, at++)
        for (int ch = 0; ch < 2; ch++)
        {
            int v = 0;
            for (int i = 0; i < s->n; i++)
                if ((tracks >> i & 1) && at >= 0 && at < s->frames[i])
                    v += s->pcm[i][at * 2 + ch] * (volume ? volume[i] : 100) / 100;
            out[k * 2 + ch] = (int16_t)av_clip_int16(v);
        }
}

/* ---- cutting ---- */

/* Someone is waiting for this copy, so the GPU goes first. The original has
 * the good compression. No VAAPI: an AMD GPU hung on a small clip, which took
 * the whole desktop's graphics down for a moment. */
typedef struct
{
    const char *name;
    enum AVPixelFormat fmt;
    const char *opts;
    int constant_quality; /* or a bitrate to aim for */
} h264_encoder;

static const h264_encoder h264_encoders[] = {
    { "h264_nvenc", AV_PIX_FMT_YUV420P,
      "preset=p5:tune=hq:rc=vbr:cq=21:spatial-aq=1:rc-lookahead=20:bf=3", 1 },
    { "h264_amf", AV_PIX_FMT_NV12, "usage=transcoding:quality=quality:rc=vbr_peak", 0 },
    { "h264_qsv", AV_PIX_FMT_NV12, "preset=medium", 0 },
    { "libx264", AV_PIX_FMT_YUV420P, "preset=faster:crf=20", 1 },
    { "libopenh264", AV_PIX_FMT_YUV420P, "rc_mode=bitrate", 0 }, /* Fedora has no libx264 */
};
enum
{
    N_H264 = sizeof h264_encoders / sizeof *h264_encoders,
    SOFTWARE = N_H264 - 2 /* the first that needs no GPU */
};

typedef struct
{
    AVFormatContext *f;
    AVCodecContext *video, *audio;
    AVFrame *pic, *snd;
    int encoder; /* the first one to try, then the one in use */
    AVPacket *pkt;
    int64_t from, to, next; /* sound: the part, and how far it is, in samples */
    const cb_clip_sound *sound;
    unsigned tracks;
    const int *volume;
    int64_t source; /* bits per second of the part's video, as it is */
} writer;

static int write_packets(writer *w, AVCodecContext *enc, int stream)
{
    int r;
    while ((r = avcodec_receive_packet(enc, w->pkt)) >= 0)
    {
        w->pkt->stream_index = stream;
        av_packet_rescale_ts(w->pkt, enc->time_base, w->f->streams[stream]->time_base);
        if ((r = av_interleaved_write_frame(w->f, w->pkt)) < 0)
            return r;
    }
    return r == AVERROR(EAGAIN) || r == AVERROR_EOF ? 0 : r;
}

/* Sound up to the given sample. */
static int write_sound(writer *w, int64_t upto)
{
    int r = 0;
    upto = FFMIN(upto, w->to);
    while (w->audio && w->next < upto && r >= 0)
    {
        int16_t pcm[4096 * 2];
        int n = (int)FFMIN(FFMIN(w->audio->frame_size, 4096), w->to - w->next);
        cb_clip_sound_mix(w->sound, w->tracks, w->volume, w->next, pcm, n);
        if ((r = av_frame_make_writable(w->snd)) < 0)
            break;
        for (int ch = 0; ch < 2; ch++)
            for (int i = 0; i < n; i++)
                ((float *)w->snd->data[ch])[i] = pcm[i * 2 + ch] / 32768.f;
        w->snd->nb_samples = n;
        w->snd->pts = w->next - w->from;
        w->next += n;
        if ((r = avcodec_send_frame(w->audio, w->snd)) >= 0)
            r = write_packets(w, w->audio, 1);
    }
    return r;
}

static int add_stream(writer *w, AVCodecContext *enc)
{
    AVStream *st = avformat_new_stream(w->f, NULL);
    if (!st)
        return AVERROR(ENOMEM);
    st->time_base = enc->time_base;
    st->avg_frame_rate = enc->framerate;
    return avcodec_parameters_from_context(st->codecpar, enc);
}

static int try_encoder(writer *w, const cb_clip *c, const h264_encoder *e, int64_t rate)
{
    const AVCodec *codec = avcodec_find_encoder_by_name(e->name);
    if (!codec)
        return AVERROR_ENCODER_NOT_FOUND;
    AVCodecContext *x = w->video = avcodec_alloc_context3(codec);
    if (!x)
        return AVERROR(ENOMEM);
    x->width = c->frame->width & ~1;
    x->height = c->frame->height & ~1;
    x->pix_fmt = e->fmt;
    x->time_base = c->st->time_base;
    x->framerate = av_d2q(c->info.fps, 100000);
    x->gop_size = (int)(c->info.fps * 2); /* so that viewers can skip around */
    x->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    x->colorspace = AVCOL_SPC_BT709;
    x->color_primaries = AVCOL_PRI_BT709;
    x->color_trc = AVCOL_TRC_BT709;
    x->color_range = AVCOL_RANGE_MPEG;
    x->rc_max_rate = rate;
    x->rc_buffer_size = (int)(rate * 2);
    /* About 31 Mb/s for 1440p at 60 fps, but not many times what the clip has:
     * that would only be larger. H.264 needs more than the newer formats. */
    enum AVCodecID from = c->st->codecpar->codec_id;
    double most = w->source * (from == AV_CODEC_ID_AV1 ? 2.5 : from == AV_CODEC_ID_HEVC ? 2
                                                                                        : 1.25);
    x->bit_rate = e->constant_quality ? 0
                                      : (int64_t)FFMIN3(rate * .9, FFMAX(most, 2000000),
                                                        x->width * (double)x->height * c->info.fps * .14);
    AVDictionary *opts = NULL;
    int r = av_dict_parse_string(&opts, e->opts, "=", ":", 0);
    if (r >= 0)
        r = avcodec_open2(x, codec, &opts);
    av_dict_free(&opts);
    if (r < 0)
        avcodec_free_context(&w->video);
    return r;
}

static int open_encoder(writer *w, const cb_clip *c, int64_t rate)
{
    const char *only = getenv("TROPHY_SHARE_ENCODER"); /* for tests */
    int r = AVERROR_ENCODER_NOT_FOUND;
    for (; w->encoder < N_H264; w->encoder++)
    {
        const h264_encoder *e = &h264_encoders[w->encoder];
        if (only && *only && strcmp(only, e->name))
            continue;
        av_log_set_level(w->encoder < SOFTWARE ? AV_LOG_QUIET : AV_LOG_ERROR);
        r = try_encoder(w, c, e, rate);
        av_log_set_level(AV_LOG_ERROR);
        if (r >= 0)
            return r;
    }
    w->encoder = SOFTWARE;
    return r;
}

static int encode_picture(writer *w, cb_clip *c, int64_t pts)
{
    AVFrame *f = w->pic;
    int r = av_frame_make_writable(f);
    if (r >= 0)
        r = convert(c, f->data, f->linesize, f->width, f->height, f->format, 0);
    f->pts = pts;
    if (r >= 0)
        r = avcodec_send_frame(w->video, f);
    return r < 0 ? r : write_packets(w, w->video, 0);
}

/* Called with the first picture, which tells what the encoder has to be. */
static int start_writing(writer *w, const cb_clip *c, const cb_clip_cut *cut, double seconds,
                         const char *tmp)
{
    const AVCodec *aac = avcodec_find_encoder(AV_CODEC_ID_AAC);
    int r = avformat_alloc_output_context2(&w->f, NULL, "mp4", tmp);
    if (r < 0)
        return r;
    if (!aac)
        return AVERROR_ENCODER_NOT_FOUND;
    const int64_t sound_bps = w->tracks ? 192000 : 0;
    /* Held back only where the file would become too large: bursts can use up
     * the buffer, two seconds' worth, once on top of the steady rate. */
    int64_t rate = 80000000;
    if (cut->max_bytes)
        rate = FFMIN(rate, (int64_t)((cut->max_bytes * 0.98 * 8 - sound_bps * seconds) / (seconds + 2)));
    if (rate < 100000)
        return AVERROR(EFBIG);
    if ((r = open_encoder(w, c, rate)) < 0 || (r = add_stream(w, w->video)) < 0)
        return r;

    if (w->tracks)
    {
        AVCodecContext *a = w->audio = avcodec_alloc_context3(aac);
        if (!a)
            return AVERROR(ENOMEM);
        a->sample_rate = CB_CLIP_RATE;
        a->sample_fmt = AV_SAMPLE_FMT_FLTP;
        a->ch_layout = (AVChannelLayout)AV_CHANNEL_LAYOUT_STEREO;
        a->bit_rate = sound_bps;
        a->time_base = (AVRational){ 1, CB_CLIP_RATE };
        a->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        if ((r = avcodec_open2(a, aac, NULL)) < 0 || (r = add_stream(w, a)) < 0)
            return r;
        w->snd->format = a->sample_fmt;
        w->snd->ch_layout = a->ch_layout;
        w->snd->nb_samples = a->frame_size;
        if ((r = av_frame_get_buffer(w->snd, 0)) < 0)
            return r;
    }
    w->pic->format = w->video->pix_fmt;
    w->pic->width = w->video->width;
    w->pic->height = w->video->height;
    if ((r = av_frame_get_buffer(w->pic, 0)) < 0 ||
        (r = avio_open(&w->f->pb, tmp, AVIO_FLAG_WRITE)) < 0)
        return r;
    /* The index goes first, so that it plays while it still loads. */
    AVDictionary *opts = NULL;
    av_dict_set(&opts, "movflags", "+faststart", 0);
    r = avformat_write_header(w->f, &opts);
    av_dict_free(&opts);
    return r;
}

/* Bits per second of the video in this part. Reads, but decodes nothing. */
static int64_t source_rate(cb_clip *c, double start, double end)
{
    const double tb = av_q2d(c->st->time_base);
    int64_t bytes = 0;
    cb_clip_seek(c, start);
    while (av_read_frame(c->f, c->pkt) >= 0)
    {
        double t = (c->pkt->pts - c->zero) * tb, dt = (c->pkt->dts - c->zero) * tb;
        bool ours = c->pkt->stream_index == c->st->index, past = ours && dt >= end;
        if (ours && t >= start && t < end)
            bytes += c->pkt->size;
        av_packet_unref(c->pkt);
        if (past)
            break;
    }
    return (int64_t)(bytes * 8 / (end - start));
}

/* 0, or -1 with a message in err. *encoder: the first to try; the one used. */
static int export(const cb_clip_cut *cut, int *encoder, char *err, size_t errn)
{
    char tmp[1024] = "";
    cb_clip_sound sound = { 0 };
    writer w = { .sound = &sound, .tracks = cut->tracks, .volume = cut->volume, .encoder = *encoder };
    cb_clip *c = NULL;
    int r = 0, ok = -1;
    int64_t first = 0;
    double t;
    err[0] = 0;

    if (snprintf(tmp, sizeof tmp, "%s.part", cut->to) >= (int)sizeof tmp)
    {
        tmp[0] = 0;
        FAIL("the file name is too long");
    }
    if (cut->end - cut->start < 0.05)
        FAIL("choose a longer part");
    if (!(c = cb_clip_open(cut->from, err, errn)))
        goto fail;
    if (cut->tracks && cb_clip_sound_load(&sound, cut->from, err, errn))
        goto fail;
    w.pic = av_frame_alloc();
    w.snd = av_frame_alloc();
    w.pkt = av_packet_alloc();
    if (!w.pic || !w.snd || !w.pkt)
        FAIL("out of memory");

    w.source = source_rate(c, cut->start, FFMIN(cut->end, c->info.seconds));
    if ((r = cb_clip_seek(c, cut->start)) < 0)
        goto broken;
    const double half = 0.5 / c->info.fps, seconds = cut->end - cut->start;
    while ((r = cb_clip_next(c, &t)) > 0 && t < cut->end - half)
    {
        if (t < cut->start - half)
            continue;
        if (!w.f)
        {
            first = c->frame->pts;
            w.from = w.next = llrint(FFMAX(t, 0) * CB_CLIP_RATE);
            w.to = llrint(FFMIN(cut->end, c->info.seconds) * CB_CLIP_RATE);
            if ((r = start_writing(&w, c, cut, seconds, tmp)) < 0)
                goto broken;
        }
        if ((r = encode_picture(&w, c, c->frame->pts - first)) < 0 ||
            (r = write_sound(&w, llrint(t * CB_CLIP_RATE))) < 0)
            goto broken;
        if (cut->progress && cut->progress(cut->ud, (int)((t - cut->start) * 100 / seconds)))
            goto fail;
    }
    if (r < 0)
        goto broken;
    if (!w.f)
        FAIL("there is no picture in this part");
    if ((r = avcodec_send_frame(w.video, NULL)) < 0 || (r = write_packets(&w, w.video, 0)) < 0 ||
        (r = write_sound(&w, w.to)) < 0)
        goto broken;
    if (w.audio && ((r = avcodec_send_frame(w.audio, NULL)) < 0 ||
                    (r = write_packets(&w, w.audio, 1)) < 0))
        goto broken;
    if ((r = av_write_trailer(w.f)) < 0 || (r = avio_closep(&w.f->pb)) < 0)
        goto broken;
    if (cut->max_bytes && cb_file_size(tmp) > cut->max_bytes)
        FAIL("this part does not fit; choose a shorter one");
    if ((r = cb_replace_file(tmp, cut->to)) < 0)
    {
        r = AVERROR(-r);
        goto broken;
    }
    ok = 0;
    goto fail;
broken:
    if (r == AVERROR(EFBIG))
        FAIL("this part does not fit; choose a shorter one");
    FAIL("cannot make the copy: %s", av_err2str(r));
fail:
    *encoder = w.encoder;
    if (w.f && w.f->pb)
        avio_closep(&w.f->pb);
    if (ok < 0 && w.f)
        remove(tmp);
    avformat_free_context(w.f);
    avcodec_free_context(&w.video);
    avcodec_free_context(&w.audio);
    av_frame_free(&w.pic);
    av_frame_free(&w.snd);
    av_packet_free(&w.pkt);
    cb_clip_sound_free(&sound);
    cb_clip_close(&c);
    return ok;
}

int cb_clip_export(const cb_clip_cut *cut, char *err, size_t errn)
{
    int encoder = 0, r = export(cut, &encoder, err, errn);
    /* GPUs differ in how well they keep to a limit, or fail halfway. */
    if (r < 0 && *err && encoder < SOFTWARE)
    {
        encoder = SOFTWARE;
        r = export(cut, &encoder, err, errn);
    }
    LOGD("copied with %s", h264_encoders[encoder].name);
    return r;
}
