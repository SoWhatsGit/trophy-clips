/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/decoder.h"
#include "core/gpu.h"
#include "core/os.h"

#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SPARE_NS (300 * CB_NS)

int cb_decoder_break_after;
static atomic_llong spare_until;

bool cb_decoder_spare(void)
{
    const int64_t now = cb_now_ns();
    return atomic_exchange(&spare_until, now + SPARE_NS) <= now;
}

bool cb_decoder_spared(void)
{
    return cb_now_ns() < atomic_load(&spare_until);
}

static const enum AVHWDeviceType types[] = {
#ifdef _WIN32
    AV_HWDEVICE_TYPE_D3D11VA,
#else
    AV_HWDEVICE_TYPE_CUDA,
    AV_HWDEVICE_TYPE_VAAPI,
#endif
};

static int open_device(AVBufferRef **dev, enum AVHWDeviceType type)
{
    if (type != AV_HWDEVICE_TYPE_VAAPI)
        return av_hwdevice_ctx_create(dev, type, NULL, NULL, 0);
    int gpu[CB_MAX_GPUS], n = cb_gpu_order("/sys/class/drm", gpu), r = AVERROR(ENODEV);
    for (int i = 0; i < n && r < 0; i++)
    {
        char node[32];
        snprintf(node, sizeof node, "/dev/dri/renderD%d", gpu[i]);
        r = av_hwdevice_ctx_create(dev, type, node, NULL, 0);
    }
    return r;
}

static enum AVPixelFormat gpu_format(const AVCodec *codec, enum AVHWDeviceType type)
{
    const AVCodecHWConfig *h;
    for (int i = 0; (h = avcodec_get_hw_config(codec, i)); i++)
        if (h->device_type == type && (h->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX))
            return h->pix_fmt;
    return AV_PIX_FMT_NONE;
}

/* Fails rather than let FFmpeg go on without the GPU, which for AV1 it cannot. */
static enum AVPixelFormat pick(AVCodecContext *d, const enum AVPixelFormat *f)
{
    enum AVPixelFormat want = (enum AVPixelFormat)(intptr_t)d->opaque;
    while (*f != AV_PIX_FMT_NONE && *f != want)
        f++;
    return *f;
}

static AVCodecContext *open_with(const AVCodec *codec, const AVCodecParameters *par,
                                 AVRational time_base, int threads, enum AVHWDeviceType type)
{
    AVCodecContext *d = codec ? avcodec_alloc_context3(codec) : NULL;
    if (!d || avcodec_parameters_to_context(d, par) < 0)
        goto fail;
    d->pkt_timebase = time_base;
    d->thread_count = threads;
    if (type != AV_HWDEVICE_TYPE_NONE)
    {
        enum AVPixelFormat fmt = gpu_format(codec, type);
        if (fmt == AV_PIX_FMT_NONE || open_device(&d->hw_device_ctx, type) < 0)
            goto fail;
        d->opaque = (void *)(intptr_t)fmt;
        d->get_format = pick;
        d->thread_count = 1;
        d->extra_hw_frames = 2; /* one is being looked at */
    }
    if (avcodec_open2(d, codec, NULL) >= 0)
        return d;
fail:
    avcodec_free_context(&d);
    return NULL;
}

AVCodecContext *cb_decoder_open(const AVCodecParameters *par, AVRational time_base, int threads,
                                bool *gpu)
{
    const char *only = getenv("TROPHY_DECODER"); /* for tests: cuda, vaapi, d3d11va, software, pretend */
    AVCodecContext *d = NULL;
    const bool pretend = *gpu && only && !strcmp(only, "pretend");
    /* Small pictures are no work, and not every GPU copes with them. */
    if (*gpu && par->codec_type == AVMEDIA_TYPE_VIDEO && par->width >= 640 && par->height >= 360)
    {
        /* The usual AV1 decoder, dav1d, is only for processors. */
        const AVCodec *codec = par->codec_id == AV_CODEC_ID_AV1
                                 ? avcodec_find_decoder_by_name("av1")
                                 : avcodec_find_decoder(par->codec_id);
        int level = av_log_get_level();
        if (cb_log_level < CB_DEBUG)
            av_log_set_level(AV_LOG_QUIET);
        for (size_t i = 0; !d && i < sizeof types / sizeof *types; i++)
        {
            const char *name = av_hwdevice_get_type_name(types[i]);
            if (only && *only && strcmp(only, name))
                continue;
            if ((d = open_with(codec, par, time_base, threads, types[i])))
                LOGN("decoding %s with %s", avcodec_get_name(par->codec_id), name);
        }
        av_log_set_level(level);
    }
    *gpu = d != NULL || pretend;
    return d ? d : open_with(avcodec_find_decoder(par->codec_id), par, time_base, threads, AV_HWDEVICE_TYPE_NONE);
}

/* For "pretend": the processor's 4:2:0 in the shape that a GPU gives. */
static int rearrange(AVFrame *to, const AVFrame *from)
{
    to->format = AV_PIX_FMT_NV12;
    to->width = from->width;
    to->height = from->height;
    int r = av_frame_get_buffer(to, 0);
    if (r < 0)
        return r;
    av_image_copy_plane(to->data[0], to->linesize[0], from->data[0], from->linesize[0], from->width, from->height);
    for (int y = 0; y < (from->height + 1) / 2; y++)
        for (int x = 0; x < (from->width + 1) / 2; x++)
            for (int k = 0; k < 2; k++)
                to->data[1][y * to->linesize[1] + 2 * x + k] = from->data[1 + k][y * from->linesize[1 + k] + x];
    return 0;
}

int cb_decoder_fetch(AVFrame *to, const AVFrame *from, enum AVPixelFormat format)
{
    to->format = format;
    int r = from->hw_frames_ctx ? av_hwframe_transfer_data(to, from, 0) : rearrange(to, from);
    if (r >= 0)
        r = av_frame_copy_props(to, from);
    if (r < 0)
        av_frame_unref(to);
    return r;
}
