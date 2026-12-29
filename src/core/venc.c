/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/venc.h"
#include "core/gpu.h"
#include "core/os.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <libavutil/hwcontext_d3d11va.h>
#endif
#include <libavcodec/bsf.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavutil/cpu.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/log.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum
{
    IN_BGR0,
    IN_VAAPI,
    IN_YUV420P,
    IN_NV12,
    IN_D3D11
} input_kind;

typedef struct
{
    const char *codec, *family, *name;
    input_kind input;
    const char *opts; /* encoder private options */
} candidate;

/* In order of preference within a codec. */
static const candidate candidates[] = {
    { "h264", "nvenc", "h264_nvenc", IN_BGR0, "preset=p4:tune=hq:rc=vbr:spatial-aq=1:delay=0:forced-idr=1" },
    { "h264", "amf", "h264_amf", IN_NV12, "usage=lowlatency_high_quality:rc=vbr_peak:quality=balanced:forced_idr=1" },
    { "h264", "qsv", "h264_qsv", IN_NV12, "preset=medium:async_depth=4:forced_idr=1" },
    { "h264", "vaapi", "h264_vaapi", IN_VAAPI, "rc_mode=VBR" },
    /* Otherwise it holds back frames, up to a second of them where there are many
     * threads, and a clip would lack its last moments. */
    { "h264", "software", "libx264", IN_NV12, "preset=superfast:tune=zerolatency:forced-idr=1" },
    { "hevc", "nvenc", "hevc_nvenc", IN_BGR0, "preset=p4:tune=hq:rc=vbr:spatial-aq=1:delay=0:forced-idr=1" },
    { "hevc", "amf", "hevc_amf", IN_NV12, "usage=lowlatency_high_quality:rc=vbr_peak:quality=balanced:forced_idr=1" },
    { "hevc", "qsv", "hevc_qsv", IN_NV12, "preset=medium:async_depth=4:forced_idr=1" },
    { "hevc", "vaapi", "hevc_vaapi", IN_VAAPI, "rc_mode=VBR" },
    { "hevc", "software", "libx265", IN_YUV420P, "preset=ultrafast:forced-idr=1:x265-params=log-level=error" },
    { "av1", "nvenc", "av1_nvenc", IN_BGR0, "preset=p4:tune=hq:rc=vbr:spatial-aq=1:delay=0:forced-idr=1" },
    { "av1", "amf", "av1_amf", IN_NV12, "usage=lowlatency_high_quality:rc=vbr_peak:quality=balanced:forced_idr=1" },
    { "av1", "qsv", "av1_qsv", IN_NV12, "preset=medium:async_depth=4:forced_idr=1" },
    { "av1", "vaapi", "av1_vaapi", IN_VAAPI, "rc_mode=VBR" },
    { "av1", "software", "libsvtav1", IN_YUV420P,
      /* low delay needs a third of the memory, and only does constant bitrate */
      "preset=12:svtav1-params=rc=2\\:pred-struct=1\\:force-key-frames=1\\:lp=4" },
};
#define N_CAND (int)(sizeof candidates / sizeof *candidates)

struct cb_venc
{
    const candidate *cand;
    enum AVPixelFormat fed; /* what the first captured frame was */
    AVCodecContext *ctx;
    AVBufferRef *hw_dev;
    AVBufferPool *pool;
    AVPacket *pkt;
    AVBufferRef *about;     /* for the packets, see cb_packet_enc */
    int opened_w, opened_h; /* the captured frames' size then */

    AVFilterGraph *graph;
    AVFilterContext *src, *sink;
    int in_w, in_h, in_fmt;
    bool d3d11; /* NVENC without CUDA */
};

/* NVENC takes NV12 just as well, and would turn RGB into YUV on the part of the GPU
 * that games need. */
static input_kind input(const cb_venc *v, const candidate *c)
{
    if (v->d3d11)
        return IN_D3D11;
    return c->input == IN_BGR0 && v->fed == AV_PIX_FMT_NV12 ? IN_NV12 : c->input;
}

static void graph_free(cb_venc *v)
{
    avfilter_graph_free(&v->graph);
    v->src = v->sink = NULL;
}

static int graph_open(cb_venc *v, const AVFrame *in, int out_w, int out_h)
{
    char args[256], desc[256];
    graph_free(v);
    if (!(v->graph = avfilter_graph_alloc()))
        return AVERROR(ENOMEM);
    v->graph->nb_threads = 2;

    snprintf(args, sizeof args,
             "video_size=%dx%d:pix_fmt=%d:time_base=1/1000000:pixel_aspect=1/1:"
             "colorspace=%d:range=%d",
             in->width, in->height, in->format,
             in->colorspace, in->color_range);
    switch (input(v, v->cand))
    {
    case IN_BGR0:
        snprintf(desc, sizeof desc, "scale=%d:%d:flags=bilinear,format=bgr0", out_w, out_h);
        break;
    case IN_VAAPI:
        snprintf(desc, sizeof desc, "hwupload,scale_vaapi=w=%d:h=%d:format=nv12:"
                                    "out_color_matrix=bt709:out_range=tv",
                 out_w, out_h);
        break;
    case IN_YUV420P:
    case IN_NV12:
    case IN_D3D11: /* uploaded after this */
        snprintf(desc, sizeof desc, "scale=%d:%d:flags=bilinear:out_color_matrix=bt709:"
                                    "out_range=tv,format=%s",
                 out_w, out_h,
                 input(v, v->cand) == IN_YUV420P ? "yuv420p" : "nv12");
        break;
    }

    int r = avfilter_graph_create_filter(&v->src, avfilter_get_by_name("buffer"), "in", args,
                                         NULL, v->graph);
    if (r >= 0)
        r = avfilter_graph_create_filter(&v->sink, avfilter_get_by_name("buffersink"), "out",
                                         NULL, NULL, v->graph);
    /* Filters look for their GPU while initialising, so create them, hand them
     * the device, and only then let the rest happen. */
    AVFilterGraphSegment *seg = NULL;
    AVFilterInOut *ins = NULL, *outs = NULL;
    if (r >= 0)
        r = avfilter_graph_segment_parse(v->graph, desc, 0, &seg);
    if (r >= 0)
        r = avfilter_graph_segment_create_filters(seg, 0);
    for (unsigned i = 0; r >= 0 && v->hw_dev && i < v->graph->nb_filters; i++)
        if (!(v->graph->filters[i]->hw_device_ctx = av_buffer_ref(v->hw_dev)))
            r = AVERROR(ENOMEM);
    if (r >= 0)
        r = avfilter_graph_segment_apply(seg, 0, &ins, &outs);
    if (r >= 0)
        r = avfilter_link(v->src, 0, ins->filter_ctx, ins->pad_idx);
    if (r >= 0)
        r = avfilter_link(outs->filter_ctx, outs->pad_idx, v->sink, 0);
    avfilter_graph_segment_free(&seg);
    avfilter_inout_free(&ins);
    avfilter_inout_free(&outs);
    if (r >= 0)
        r = avfilter_graph_config(v->graph, NULL);
    if (r < 0)
    {
        graph_free(v);
        return r;
    }
    v->in_w = in->width;
    v->in_h = in->height;
    v->in_fmt = in->format;
    return 0;
}

static void no_free(void *opaque, uint8_t *data)
{
}

/* The encoder takes this layout as is: only copy it out of capture memory. */
static int copy_frame(cb_venc *v, const AVFrame *in, AVFrame *out)
{
    int size = av_image_get_buffer_size(in->format, in->width, in->height, 64);
    if (!v->pool && !(v->pool = av_buffer_pool_init((size_t)size, NULL)))
        return AVERROR(ENOMEM);
    if (!(out->buf[0] = av_buffer_pool_get(v->pool)))
        return AVERROR(ENOMEM);
    out->width = in->width;
    out->height = in->height;
    out->format = in->format;
    av_image_fill_arrays(out->data, out->linesize, out->buf[0]->data, in->format, in->width,
                         in->height, 64);
    /* Where a GPU left it, the usual way of reading takes twice as long. */
    const uint8_t *px[4] = { in->data[0], in->data[1] };
    ptrdiff_t from[4] = { in->linesize[0], in->linesize[1] }, to[4] = { out->linesize[0], out->linesize[1] };
    av_image_copy_uc_from(out->data, to, px, from, in->format, in->width, in->height);
    return av_frame_copy_props(out, in);
}

void cb_venc_shrink(cb_venc *v)
{
    av_buffer_pool_uninit(&v->pool); /* what is in use goes when it is done */
}

/* Into the GPU's memory; `in` is not needed any more after this. */
static int upload(cb_venc *v, const AVFrame *in, AVFrame *out)
{
    int r = av_hwframe_get_buffer(v->ctx->hw_frames_ctx, out, 0);
    if (r >= 0)
        r = av_hwframe_transfer_data(out, in, 0);
    return r < 0 ? r : av_frame_copy_props(out, in);
}

static int convert(cb_venc *v, const AVFrame *in, AVFrame *out);

int cb_venc_convert(cb_venc *v, const AVFrame *in, AVFrame *out)
{
    if (!v->d3d11)
        return convert(v, in, out);
    if (in->format == AV_PIX_FMT_NV12 && in->width == v->ctx->width && in->height == v->ctx->height)
        return upload(v, in, out);
    AVFrame *f = av_frame_alloc();
    int r = f ? convert(v, in, f) : AVERROR(ENOMEM);
    if (r >= 0)
        r = upload(v, f, out);
    av_frame_free(&f);
    return r;
}

static int convert(cb_venc *v, const AVFrame *in, AVFrame *out)
{
    int r;
    bool resized = in->width != v->ctx->width || in->height != v->ctx->height;
    if (!resized && in->format == v->ctx->pix_fmt)
        return copy_frame(v, in, out);

    if (!v->graph || in->width != v->in_w || in->height != v->in_h || in->format != v->in_fmt)
    {
        if (resized)
            LOGI("scaling %dx%d capture to %dx%d", in->width, in->height,
                 v->ctx->width, v->ctx->height);
        if ((r = graph_open(v, in, v->ctx->width, v->ctx->height)) < 0)
            return r;
    }
    /* Every graph converts or uploads, and does so before returning, so it can
     * read capture memory directly: a do-nothing buffer avoids a copy. */
    AVFrame *tmp = av_frame_alloc();
    if (!tmp)
        return AVERROR(ENOMEM);
    tmp->width = in->width;
    tmp->height = in->height;
    tmp->format = in->format;
    tmp->colorspace = in->colorspace;
    tmp->color_range = in->color_range;
    tmp->sample_aspect_ratio = (AVRational){ 1, 1 };
    for (int i = 0; i < 2; i++) /* NV12 has two parts */
    {
        tmp->data[i] = in->data[i];
        tmp->linesize[i] = in->linesize[i];
    }
    tmp->buf[0] = av_buffer_create(in->data[0], (size_t)in->linesize[0] * in->height,
                                   no_free, NULL, AV_BUFFER_FLAG_READONLY);
    r = tmp->buf[0] ? av_buffersrc_add_frame(v->src, tmp) : AVERROR(ENOMEM);
    av_frame_free(&tmp);
    return r < 0 ? r : av_buffersink_get_frame(v->sink, out);
}

static int open_vaapi_device(cb_venc *v, int number)
{
    char node[32];
    snprintf(node, sizeof node, "/dev/dri/renderD%d", number);
    return av_hwdevice_ctx_create(&v->hw_dev, AV_HWDEVICE_TYPE_VAAPI, node, NULL, 0);
}

/* NVENC takes Direct3D 11 textures too. With CUDA in the program, which FFmpeg uses
 * otherwise, a game loses 6 to 10% of its frames on a busy GPU, whatever is encoded. */
static int open_d3d11(cb_venc *v, AVCodecContext *x)
{
#ifdef _WIN32
    AVDictionary *opts = NULL;
    int r = av_dict_set(&opts, "vendor_id", "0x10de", 0); /* the screen may hang on another GPU */
    if (r >= 0)
        r = av_hwdevice_ctx_create(&v->hw_dev, AV_HWDEVICE_TYPE_D3D11VA, NULL, opts, 0);
    av_dict_free(&opts);
    if (r < 0)
        return r;
    if (!(x->hw_frames_ctx = av_hwframe_ctx_alloc(v->hw_dev)))
        return AVERROR(ENOMEM);
    AVHWFramesContext *f = (AVHWFramesContext *)x->hw_frames_ctx->data;
    f->format = AV_PIX_FMT_D3D11;
    f->sw_format = AV_PIX_FMT_NV12;
    f->width = x->width;
    f->height = x->height;
    ((AVD3D11VAFramesContext *)f->hwctx)->BindFlags = D3D11_BIND_RENDER_TARGET;
    return av_hwframe_ctx_init(x->hw_frames_ctx);
#else
    (void)v, (void)x;
    return AVERROR(ENOSYS);
#endif
}

static int try_open(cb_venc *v, const cb_config *cfg, const candidate *c, int w, int h, int dev)
{
    const AVCodec *codec = avcodec_find_encoder_by_name(c->name);
    if (!codec)
        return AVERROR_ENCODER_NOT_FOUND;
    v->cand = c;
    v->d3d11 = !strcmp(c->family, "nvenc") && !strcmp(cfg->nvidia, "d3d11");
    int r;
    if (c->input == IN_VAAPI && (r = open_vaapi_device(v, dev)) < 0)
        return r;

    AVCodecContext *x = v->ctx = avcodec_alloc_context3(codec);
    if (!x)
        return AVERROR(ENOMEM);
    x->width = w & ~1;
    x->height = h & ~1;
    x->time_base = (AVRational){ 1, cfg->fps };
    x->framerate = (AVRational){ cfg->fps, 1 };
    x->sample_aspect_ratio = (AVRational){ 1, 1 };
    x->gop_size = cfg->fps * cfg->keyint;
    x->max_b_frames = 0;
    int kbps = cb_config_video_kbps(cfg);
    if (cfg->max_mb) /* all that memory would be a waste */
        kbps = FFMIN(kbps, FFMAX(cb_config_plenty_kbps(w, h, cfg->fps), 20000));
    x->bit_rate = kbps * 1000LL;
    if (strcmp(c->name, "libsvtav1"))
    { /* which only takes a maximum in CRF mode */
        x->rc_max_rate = x->bit_rate * 3 / 2;
        x->rc_buffer_size = (int)FFMIN(x->bit_rate * 2, INT32_MAX);
    }
    /* Left alone it cuts each picture into as many slices as there are processors, and
     * most of that is overhead: 4 threads for 1080p at 60 fps do with half the work. */
    if (!strcmp(c->name, "libx264"))
        x->thread_count = FFMIN(av_cpu_count(), av_clip((int)(w * (double)h * cfg->fps / 31e6), 2, 16));
    x->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    /* NVENC turns RGB into YUV itself, always with the BT.601 matrix. Say so,
     * or players show shifted colours. */
    x->colorspace = input(v, c) == IN_BGR0 ? AVCOL_SPC_SMPTE170M : AVCOL_SPC_BT709;
    x->color_primaries = AVCOL_PRI_BT709;
    x->color_trc = AVCOL_TRC_BT709;
    x->color_range = AVCOL_RANGE_MPEG;
    x->pix_fmt = input(v, c) == IN_BGR0  ? AV_PIX_FMT_BGR0
               : input(v, c) == IN_VAAPI ? AV_PIX_FMT_VAAPI
               : input(v, c) == IN_NV12  ? AV_PIX_FMT_NV12
               : input(v, c) == IN_D3D11 ? AV_PIX_FMT_D3D11
                                         : AV_PIX_FMT_YUV420P;

    if (c->input == IN_VAAPI)
    {
        /* The encoder needs the pool its frames will come from, so set up the
         * converter first. */
        AVFrame probe = { .width = w, .height = h, .format = AV_PIX_FMT_BGR0, .colorspace = AVCOL_SPC_RGB, .color_range = AVCOL_RANGE_JPEG };
        if (v->fed == AV_PIX_FMT_NV12)
        {
            probe.format = AV_PIX_FMT_NV12;
            probe.colorspace = AVCOL_SPC_BT709;
            probe.color_range = AVCOL_RANGE_MPEG;
        }
        if ((r = graph_open(v, &probe, x->width, x->height)) < 0)
            return r;
        x->hw_frames_ctx = av_buffer_ref(av_buffersink_get_hw_frames_ctx(v->sink));
        if (!x->hw_frames_ctx)
            return AVERROR(ENOMEM);
    }

    if (v->d3d11 && (r = open_d3d11(v, x)) < 0)
        return r;

    AVDictionary *opts = NULL;
    r = av_dict_parse_string(&opts, c->opts, "=", ":", 0);
    if (r >= 0 && cfg->light && !strcmp(c->name, "libx264"))
        r = av_dict_set(&opts, "preset", "ultrafast", 0);
    if (r >= 0)
        r = avcodec_open2(x, codec, &opts);
    av_dict_free(&opts);
    return r;
}

static void reset(cb_venc *v)
{
    graph_free(v);
    avcodec_free_context(&v->ctx);
    av_buffer_unref(&v->hw_dev);
    av_buffer_pool_uninit(&v->pool);
}

/* Tries one candidate, on every GPU if that makes sense. */
static int open_candidate(cb_venc *v, const cb_config *cfg, const candidate *c, int w, int h)
{
    int r = AVERROR(ENODEV);
    int gpu[CB_MAX_GPUS] = { 0 };
    int devs = c->input == IN_VAAPI ? cb_gpu_order("/sys/class/drm", gpu) : 1;
    int level = av_log_get_level();
    if (cb_log_level < CB_DEBUG) /* failing is routine while looking around */
        av_log_set_level(AV_LOG_QUIET);
    for (int d = 0; d < devs; d++)
    {
        if ((r = try_open(v, cfg, c, w, h, gpu[d])) >= 0)
        {
            if (c->input == IN_VAAPI)
                LOGI("using the GPU at /dev/dri/renderD%d", gpu[d]);
            break;
        }
        LOGN("%s does not work here: %s", c->name, av_err2str(r));
        reset(v);
        /* Not every encoder takes a bitrate that only memory limits. */
        cb_config less = *cfg;
        less.max_mb = 0;
        less.bitrate_kbps = 100000;
        if (cfg->max_mb && r != AVERROR_ENCODER_NOT_FOUND && cb_config_video_kbps(cfg) > 100000)
        {
            if ((r = try_open(v, &less, c, w, h, gpu[d])) >= 0)
                break;
            reset(v);
        }
    }
    av_log_set_level(level);
    if (r < 0 && !strcmp(c->family, "nvenc") && !strcmp(cfg->nvidia, "d3d11"))
    {
        cb_config usual = *cfg;
        strcpy(usual.nvidia, "cuda");
        if (open_candidate(v, &usual, c, w, h) >= 0)
        {
            LOGW("%s does not take pictures through Direct3D 11 here (%s); using CUDA", c->name, av_err2str(r));
            return 0;
        }
    }
    return r;
}

static bool wanted(const cb_config *cfg, const candidate *c)
{
    if (!strcmp(cfg->encoder, c->name))
        return true;
    /* GPUs tend to refuse H.264 beyond 4096 pixels, but take HEVC. */
    bool any = !strcmp(cfg->codec, "auto") && strcmp(c->codec, "av1");
    return (any || !strcmp(cfg->codec, c->codec)) &&
           (!strcmp(cfg->encoder, "auto") || !strcmp(cfg->encoder, c->family));
}

cb_venc *cb_venc_open(const cb_config *cfg, int w, int h, enum AVPixelFormat format)
{
    cb_venc *v = calloc(1, sizeof *v);
    if (!v || !(v->pkt = av_packet_alloc()))
    {
        free(v);
        return NULL;
    }
    v->fed = format;
    v->opened_w = w;
    v->opened_h = h;
    /* If the recording is the clip, the format that looks best at its size, but
     * AV1 last: not every video editor opens it. */
    if (!strcmp(cfg->save_codec, "copy") && !strcmp(cfg->codec, "auto"))
    {
        static const char *const best[] = { "hevc", "h264", "av1" };
        for (int k = 0; k < 3; k++)
        {
            cb_config one = *cfg;
            strcpy(one.codec, best[k]);
            for (int i = 0; i < N_CAND; i++)
                if (wanted(&one, &candidates[i]) && strcmp(candidates[i].family, "software") &&
                    open_candidate(v, cfg, &candidates[i], w, h) >= 0)
                    return v;
        }
    }
    cb_config last = *cfg;
    for (int again = 0; again < 2; again++)
    {
        for (int software = 0; software < 2; software++) /* any GPU first */
            for (int i = 0; i < N_CAND; i++)
                if (wanted(&last, &candidates[i]) &&
                    software == (strcmp(candidates[i].family, "software") == 0) &&
                    open_candidate(v, cfg, &candidates[i], w, h) >= 0)
                    return v;
        /* Fedora comes with nothing but AV1, for AMD GPUs and for the processor. */
        if (strcmp(cfg->codec, "auto"))
            break;
        strcpy(last.codec, "av1");
    }
    LOGE("no working encoder for codec=%s encoder=%s at %dx%d; see `trophy-clips encoders`",
         cfg->codec, cfg->encoder, w, h);
    cb_venc_free(&v);
    return NULL;
}

void cb_venc_free(cb_venc **pv)
{
    cb_venc *v = *pv;
    if (!v)
        return;
    reset(v);
    av_buffer_unref(&v->about);
    av_packet_free(&v->pkt);
    free(v);
    *pv = NULL;
}

const char *cb_venc_name(const cb_venc *v)
{
    return v->cand->name;
}
bool cb_venc_d3d11(const cb_venc *v)
{
    return v->d3d11;
}
const AVCodecContext *cb_venc_ctx(const cb_venc *v)
{
    return v->ctx;
}

bool cb_venc_fits(const cb_venc *v, int w, int h)
{
    return w == v->opened_w && h == v->opened_h;
}

static void free_about(void *opaque, uint8_t *data)
{
    AVCodecContext *x = (AVCodecContext *)data;
    avcodec_free_context(&x);
}

int cb_venc_real_headers(AVCodecParameters *par, const AVPacket *first)
{
    if (par->codec_id != AV_CODEC_ID_HEVC && par->codec_id != AV_CODEC_ID_H264)
        return 0;
    const AVBitStreamFilter *filter = av_bsf_get_by_name("extract_extradata");
    if (!filter)
        return 0;
    AVBSFContext *b = NULL;
    AVPacket *p = av_packet_clone(first);
    int r = p ? av_bsf_alloc(filter, &b) : AVERROR(ENOMEM);
    if (r >= 0 && (r = avcodec_parameters_copy(b->par_in, par)) >= 0 && (r = av_bsf_init(b)) >= 0 &&
        (r = av_bsf_send_packet(b, p)) >= 0 && (r = av_bsf_receive_packet(b, p)) >= 0)
    {
        size_t size = 0;
        const uint8_t *found = av_packet_get_side_data(p, AV_PKT_DATA_NEW_EXTRADATA, &size);
        uint8_t *own = found ? av_mallocz(size + AV_INPUT_BUFFER_PADDING_SIZE) : NULL;
        if (own)
        {
            memcpy(own, found, size);
            av_freep(&par->extradata);
            par->extradata = own;
            par->extradata_size = (int)size;
        }
        else if (found)
            r = AVERROR(ENOMEM);
    }
    av_bsf_free(&b);
    av_packet_free(&p);
    return r < 0 ? r : 0;
}

/* A context that is not open, so that footage in memory does not keep an encoder busy. */
static AVBufferRef *describe(const AVCodecContext *from, const AVPacket *first)
{
    AVCodecContext *x = avcodec_alloc_context3(NULL);
    AVCodecParameters *par = avcodec_parameters_alloc();
    AVBufferRef *b = NULL;
    if (x && par && avcodec_parameters_from_context(par, from) >= 0 &&
        cb_venc_real_headers(par, first) >= 0 && avcodec_parameters_to_context(x, par) >= 0)
    {
        x->time_base = from->time_base;
        x->framerate = from->framerate;
        b = av_buffer_create((uint8_t *)x, sizeof *x, free_about, NULL, AV_BUFFER_FLAG_READONLY);
    }
    avcodec_parameters_free(&par);
    if (!b)
        avcodec_free_context(&x);
    return b;
}

int cb_venc_encode(cb_venc *v, AVFrame *f, int64_t pts, bool key, cb_ring *ring)
{
    if (f)
    {
        f->pts = pts;
        f->duration = 1;
        f->pict_type = key ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
    }
    int r = avcodec_send_frame(v->ctx, f);
    while (r >= 0)
    {
        r = avcodec_receive_packet(v->ctx, v->pkt);
        if (r == AVERROR(EAGAIN) || (r == AVERROR_EOF && !f))
            return 0;
        if (r < 0)
            break;
        v->pkt->stream_index = 0;
        v->pkt->time_base = v->ctx->time_base;
        v->pkt->duration = 1;
        av_buffer_unref(&v->pkt->opaque_ref);
        if ((!v->about && !(v->about = describe(v->ctx, v->pkt))) ||
            !(v->pkt->opaque_ref = av_buffer_ref(v->about)))
        {
            av_packet_unref(v->pkt);
            return AVERROR(ENOMEM);
        }
        r = cb_ring_push(ring, v->pkt);
    }
    return r;
}

void cb_venc_list(const cb_config *cfg, void (*cb)(const char *, const char *, int))
{
    for (int i = 0; i < N_CAND; i++)
    {
        cb_venc v = { 0 };
        int ok = open_candidate(&v, cfg, &candidates[i], 1920, 1080) >= 0;
        reset(&v);
        cb(candidates[i].codec, candidates[i].name, ok);
    }
}
