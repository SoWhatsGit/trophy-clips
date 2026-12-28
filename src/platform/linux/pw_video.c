/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Receives a PipeWire video stream (screen or window). */
#include "core/os.h"
#include "platform/linux/internal.h"

#include <errno.h>
#include <libavutil/pixdesc.h>
#include <spa/buffer/meta.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>
#include <stdlib.h>
#include <string.h>

struct cb_pw_video
{
    struct pw_stream *stream;
    struct spa_hook listener;
    cb_recorder *rec;
    struct spa_video_info_raw info;
    enum AVPixelFormat fmt;
    AVFrame *frame;
    bool stopping;
};

static void on_state(void *ud, enum pw_stream_state old, enum pw_stream_state state,
                     const char *error)
{
    cb_pw_video *v = ud;
    LOGD("video stream: %s", pw_stream_state_as_string(state));
    if (v->stopping)
        return;
    if (state == PW_STREAM_STATE_ERROR)
    {
        char msg[256];
        snprintf(msg, sizeof msg, "screen capture failed: %s", error ? error : "unknown error");
        cb_recorder_fail(v->rec, msg);
    }
    else if (state == PW_STREAM_STATE_UNCONNECTED && old != PW_STREAM_STATE_UNCONNECTED)
    {
        cb_recorder_fail(v->rec, "screen capture ended");
    }
}

static void on_param(void *ud, uint32_t id, const struct spa_pod *param)
{
    cb_pw_video *v = ud;
    if (id != SPA_PARAM_Format || !param)
        return;
    if (spa_format_video_raw_parse(param, &v->info) < 0)
    {
        cb_recorder_fail(v->rec, "screen capture sent a format we cannot read");
        return;
    }
    /* Alpha carries nothing useful in a screen recording. */
    bool bgr = v->info.format == SPA_VIDEO_FORMAT_BGRx || v->info.format == SPA_VIDEO_FORMAT_BGRA;
    v->fmt = bgr ? AV_PIX_FMT_BGR0 : AV_PIX_FMT_RGB0;
    LOGD("video format %ux%u, %s", v->info.size.width, v->info.size.height,
         av_get_pix_fmt_name(v->fmt));

    uint8_t buf[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof buf);
    const struct spa_pod *params[] = {
        spa_pod_builder_add_object(&b,
                                   SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
                                   SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 2, 8),
                                   SPA_PARAM_BUFFERS_dataType,
                                   SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemFd) | (1 << SPA_DATA_MemPtr))),
        spa_pod_builder_add_object(&b,
                                   SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
                                   SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Header),
                                   SPA_PARAM_META_size, SPA_POD_Int(sizeof(struct spa_meta_header))),
        spa_pod_builder_add_object(&b,
                                   SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
                                   SPA_PARAM_META_type, SPA_POD_Id(SPA_META_VideoCrop),
                                   SPA_PARAM_META_size, SPA_POD_Int(sizeof(struct spa_meta_region))),
    };
    pw_stream_update_params(v->stream, params, SPA_N_ELEMENTS(params));
}

static void deliver(cb_pw_video *v, struct spa_buffer *b)
{
    struct spa_data *d = &b->datas[0];
    int64_t now = cb_now_ns(), ts = now;
    struct spa_meta_header *h = spa_buffer_find_meta_data(b, SPA_META_Header, sizeof *h);
    if (h)
    {
        if (h->flags & SPA_META_HEADER_FLAG_CORRUPTED)
            return;
        /* Compositors stamp frames with the monotonic clock; others may not. */
        if (h->pts > now - CB_NS && h->pts <= now)
            ts = h->pts;
    }
    /* Empty or corrupt buffers only carry metadata, such as cursor moves. */
    if (!d->data || !d->chunk->size || (d->chunk->flags & SPA_CHUNK_FLAG_CORRUPTED))
        return;

    uint32_t x = 0, y = 0, w = v->info.size.width, ht = v->info.size.height;
    struct spa_meta_region *crop = spa_buffer_find_meta_data(b, SPA_META_VideoCrop, sizeof *crop);
    if (crop && spa_meta_region_is_valid(crop) &&
        crop->region.position.x >= 0 && crop->region.position.y >= 0 &&
        crop->region.position.x + crop->region.size.width <= w &&
        crop->region.position.y + crop->region.size.height <= ht)
    {
        x = crop->region.position.x;
        y = crop->region.position.y;
        w = crop->region.size.width;
        ht = crop->region.size.height;
    }
    int stride = d->chunk->stride ? d->chunk->stride : (int)v->info.size.width * 4;
    if (w < 16 || ht < 16 || stride < (int)v->info.size.width * 4 ||
        d->chunk->offset + (uint64_t)stride * (y + ht) > d->maxsize)
        return;

    AVFrame *f = v->frame;
    f->width = (int)w;
    f->height = (int)ht;
    f->format = v->fmt;
    f->colorspace = AVCOL_SPC_RGB;
    f->color_range = AVCOL_RANGE_JPEG;
    f->linesize[0] = stride;
    f->data[0] = (uint8_t *)d->data + d->chunk->offset + (size_t)y * stride + x * 4;
    cb_recorder_video(v->rec, f, ts);
}

static void on_process(void *ud)
{
    cb_pw_video *v = ud;
    struct pw_buffer *b;
    while ((b = pw_stream_dequeue_buffer(v->stream)))
    {
        deliver(v, b->buffer);
        pw_stream_queue_buffer(v->stream, b);
    }
}

static const struct pw_stream_events events = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = on_state,
    .param_changed = on_param,
    .process = on_process,
};

cb_pw_video *cb_pw_video_start(struct pw_core *core, const cb_config *cfg, cb_recorder *rec,
                               uint32_t node, const char *target)
{
    cb_pw_video *v = calloc(1, sizeof *v);
    if (!v || !(v->frame = av_frame_alloc()))
    {
        free(v);
        return NULL;
    }
    v->rec = rec;
    struct pw_properties *props = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture",
        PW_KEY_MEDIA_ROLE, "Screen", PW_KEY_NODE_NAME, "trophy-clips.video", NULL);
    if (*target)
    {
        pw_properties_set(props, PW_KEY_TARGET_OBJECT, target);
        node = PW_ID_ANY;
    }
    v->stream = pw_stream_new(core, "Trophy video", props);
    if (!v->stream)
    {
        cb_pw_video_stop(&v);
        return NULL;
    }
    pw_stream_add_listener(v->stream, &v->listener, &events, v);

    uint8_t buf[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof buf);
    struct spa_fraction any = { 0, 1 }, top = { 1000, 1 }, fps = { cfg->fps, 1 }, one = { 1, 1 };
    const struct spa_pod *fmt = spa_pod_builder_add_object(&b,
                                                           SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
                                                           SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
                                                           SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
                                                           SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(5, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_RGBx, SPA_VIDEO_FORMAT_RGBA),
                                                           SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&SPA_RECTANGLE(1920, 1080), &SPA_RECTANGLE(16, 16), &SPA_RECTANGLE(16384, 16384)),
                                                           SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(&any, &any, &top),
                                                           SPA_FORMAT_VIDEO_maxFramerate, SPA_POD_CHOICE_RANGE_Fraction(&fps, &one, &fps));
    int r = pw_stream_connect(v->stream, PW_DIRECTION_INPUT, node,
                              PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS, &fmt, 1);
    if (r < 0)
    {
        LOGE("cannot connect to the video stream: %s", strerror(-r));
        cb_pw_video_stop(&v);
    }
    return v;
}

void cb_pw_video_stop(cb_pw_video **pv)
{
    cb_pw_video *v = *pv;
    if (!v)
        return;
    v->stopping = true;
    if (v->stream)
        pw_stream_destroy(v->stream);
    /* The frame only ever pointed into PipeWire's memory. */
    v->frame->data[0] = NULL;
    av_frame_free(&v->frame);
    free(v);
    *pv = NULL;
}
