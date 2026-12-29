/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Receives a PipeWire video stream (screen or window). The desktop is asked for pictures in
 * the GPU's memory first: fetching them itself and leaving the colours to the processor
 * costs many times as much. */
#include "core/os.h"
#include "platform/linux/internal.h"
#include "platform/linux/reader.h"

#include <drm_fourcc.h>
#include <drm_mode.h>
#include <errno.h>
#include <fcntl.h>
#include <libavutil/pixdesc.h>
#include <spa/buffer/meta.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#define MODIFIERS 48
#define CHECK_NS 2000000L /* how often to see whether the GPU is done */

struct cb_pw_video
{
    struct pw_stream *stream;
    struct spa_hook listener;
    cb_recorder *rec;
    struct spa_video_info_raw info;
    enum AVPixelFormat fmt;
    AVFrame *frame;
    bool stopping;
    const cb_config *cfg;

    /* for pictures in the GPU's memory */
    cb_reader *reader; /* NULL: not possible here */
    bool on_gpu;       /* that is what was agreed on */
    struct pw_loop *loop;
    struct spa_source *timer;
    struct pw_buffer *held[CB_READER_SLOTS]; /* until the GPU has read them; oldest first */
    int bad;
};

static const struct
{
    enum spa_video_format spa;
    uint32_t drm;
} formats[] = {
    { SPA_VIDEO_FORMAT_BGRx, DRM_FORMAT_XRGB8888 },
    { SPA_VIDEO_FORMAT_BGRA, DRM_FORMAT_ARGB8888 },
    { SPA_VIDEO_FORMAT_RGBx, DRM_FORMAT_XBGR8888 },
    { SPA_VIDEO_FORMAT_RGBA, DRM_FORMAT_ABGR8888 },
};

/* The GPU that shows the desktop, which is where its pictures are. */
static bool desktop_gpu(char *node, size_t n)
{
    for (int c = 0; c < 8; c++)
    {
        char path[32];
        snprintf(path, sizeof path, "/dev/dri/card%d", c);
        int fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0)
            continue;
        bool shows = false;
        drmModeRes *res = drmModeGetResources(fd);
        for (int i = 0; res && i < res->count_crtcs && !shows; i++)
        {
            drmModeCrtc *m = drmModeGetCrtc(fd, res->crtcs[i]);
            shows = m && m->mode_valid;
            drmModeFreeCrtc(m);
        }
        drmModeFreeResources(res);
        char *name = shows ? drmGetRenderDeviceNameFromFd(fd) : NULL;
        close(fd);
        if (name)
        {
            snprintf(node, n, "%s", name);
            drmFree(name);
            return true;
        }
    }
    return false;
}

/* What we take, best first; how many. */
static uint32_t offer(cb_pw_video *v, struct spa_pod_builder *b, const struct spa_pod **out)
{
    struct spa_fraction any = { 0, 1 }, top = { 1000, 1 }, fps = { v->cfg->fps, 1 }, one = { 1, 1 };
    uint32_t n = 0;
    for (size_t gpu = v->reader ? 0 : 1; gpu < 2; gpu++)
    {
        for (size_t f = 0; f < SPA_N_ELEMENTS(formats); f++)
        {
            struct spa_pod_frame object, choice;
            spa_pod_builder_push_object(b, &object, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
            spa_pod_builder_add(b, SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
                                SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
                                SPA_FORMAT_VIDEO_format, SPA_POD_Id(formats[f].spa), 0);
            if (!gpu)
            {
                uint64_t mods[MODIFIERS + 1];
                int k = cb_reader_modifiers(v->reader, formats[f].drm, mods, MODIFIERS);
                mods[k++] = DRM_FORMAT_MOD_INVALID; /* the driver knows */
                spa_pod_builder_prop(b, SPA_FORMAT_VIDEO_modifier, SPA_POD_PROP_FLAG_MANDATORY | SPA_POD_PROP_FLAG_DONT_FIXATE);
                spa_pod_builder_push_choice(b, &choice, SPA_CHOICE_Enum, 0);
                for (int i = -1; i < k; i++) /* the first is the default */
                    spa_pod_builder_long(b, (int64_t)mods[i < 0 ? 0 : i]);
                spa_pod_builder_pop(b, &choice);
            }
            spa_pod_builder_add(b, SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&SPA_RECTANGLE(1920, 1080), &SPA_RECTANGLE(16, 16), &SPA_RECTANGLE(16384, 16384)),
                                SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(&any, &any, &top),
                                SPA_FORMAT_VIDEO_maxFramerate, SPA_POD_CHOICE_RANGE_Fraction(&fps, &one, &fps), 0);
            out[n++] = spa_pod_builder_pop(b, &object);
        }
    }
    return n;
}

/* Hands on what the GPU has finished, or everything, and gives the buffers back. */
static void hand_on(cb_pw_video *v, bool all)
{
    while (v->reader && cb_reader_waiting(v->reader) && cb_reader_hand_on(v->reader, all))
    {
        if (v->held[0])
            pw_stream_queue_buffer(v->stream, v->held[0]);
        memmove(v->held, v->held + 1, sizeof v->held - sizeof *v->held);
        v->held[CB_READER_SLOTS - 1] = NULL;
    }
}

static void on_timer(void *ud, uint64_t times)
{
    cb_pw_video *v = ud;
    cb_reader_use(v->reader, true);
    hand_on(v, false);
    if (cb_reader_waiting(v->reader))
        pw_loop_update_timer(v->loop, v->timer, &(struct timespec){ 0, CHECK_NS }, NULL, false);
    cb_reader_use(v->reader, false);
}

static void on_state(void *ud, enum pw_stream_state old, enum pw_stream_state state,
                     const char *error)
{
    cb_pw_video *v = ud;
    LOGN("video stream: %s", pw_stream_state_as_string(state));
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
    if (v->reader && cb_reader_use(v->reader, true))
    {
        hand_on(v, true); /* the buffers are about to change */
        cb_reader_use(v->reader, false);
    }
    v->on_gpu = v->reader && v->info.flags & SPA_VIDEO_FLAG_MODIFIER;
    LOGN("video format %ux%u, %s, %s", v->info.size.width, v->info.size.height,
         av_get_pix_fmt_name(v->fmt), v->on_gpu ? "on the GPU" : "in memory");

    uint8_t buf[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof buf);
    const struct spa_pod *params[] = {
        spa_pod_builder_add_object(&b,
                                   SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
                                   SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 2, 8),
                                   SPA_PARAM_BUFFERS_dataType,
                                   SPA_POD_CHOICE_FLAGS_Int(v->on_gpu ? 1 << SPA_DATA_DmaBuf : (1 << SPA_DATA_MemFd) | (1 << SPA_DATA_MemPtr))),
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

/* Whether the GPU reads the buffer now, which must stay with us until it has. */
static bool take_picture(cb_pw_video *v, struct pw_buffer *pb, uint32_t x, uint32_t y, uint32_t w,
                         uint32_t h, int64_t ts)
{
    const struct spa_buffer *b = pb->buffer;
    cb_dmabuf d = { v->info.size.width, v->info.size.height, 0, b->n_datas < 4 ? b->n_datas : 4, v->info.modifier, { 0 }, { 0 }, { -1, -1, -1, -1 } };
    for (size_t f = 0; f < SPA_N_ELEMENTS(formats); f++)
        if (formats[f].spa == v->info.format)
            d.fourcc = formats[f].drm;
    for (uint32_t i = 0; i < d.n_planes; i++)
    {
        d.fd[i] = (int)b->datas[i].fd;
        d.offset[i] = b->datas[i].chunk->offset;
        d.pitch[i] = (uint32_t)b->datas[i].chunk->stride;
    }
    if (cb_reader_waiting(v->reader) == CB_READER_SLOTS)
    { /* the GPU is busy; what comes too late is worth less than what is new */
        cb_reader_hand_on(v->reader, true);
        pw_stream_queue_buffer(v->stream, v->held[0]);
        memmove(v->held, v->held + 1, sizeof v->held - sizeof *v->held);
    }
    cb_place at = { x, y, w, h, 0, 0, (int)w, (int)h, DRM_MODE_ROTATE_0, 1 };
    int n;
    if (cb_reader_begin(v->reader, (int)w, (int)h) || (n = cb_reader_waiting(v->reader), cb_reader_add(v->reader, &d, &at)))
    {
        /* Then as before, in memory */
        if (++v->bad == 3)
        {
            uint8_t buf[8192];
            struct spa_pod_builder pb2 = SPA_POD_BUILDER_INIT(buf, sizeof buf);
            const struct spa_pod *params[2 * SPA_N_ELEMENTS(formats)];
            LOGW("the GPU cannot read the desktop's pictures; using a slower way");
            hand_on(v, true);
            cb_reader_use(v->reader, false);
            cb_reader_free(&v->reader);
            pw_stream_update_params(v->stream, params, offer(v, &pb2, params));
        }
        return false;
    }
    cb_reader_end(v->reader, 0, 0, ts);
    v->held[n] = pb;
    pw_loop_update_timer(v->loop, v->timer, &(struct timespec){ 0, CHECK_NS }, NULL, false);
    return true;
}

/* Whether the buffer must be kept. */
static bool deliver(cb_pw_video *v, struct pw_buffer *pb)
{
    struct spa_buffer *b = pb->buffer;
    struct spa_data *d = &b->datas[0];
    int64_t now = cb_now_ns(), ts = now;
    struct spa_meta_header *h = spa_buffer_find_meta_data(b, SPA_META_Header, sizeof *h);
    if (h)
    {
        if (h->flags & SPA_META_HEADER_FLAG_CORRUPTED)
            return false;
        /* Compositors stamp frames with the monotonic clock; others may not. */
        if (h->pts > now - CB_NS && h->pts <= now)
            ts = h->pts;
    }
    /* Empty or corrupt buffers only carry metadata, such as cursor moves. */
    if ((v->on_gpu ? d->fd < 0 : !d->data || !d->chunk->size) || (d->chunk->flags & SPA_CHUNK_FLAG_CORRUPTED))
        return false;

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
    if (v->on_gpu)
        return v->reader && w >= 16 && ht >= 16 && take_picture(v, pb, x, y, w, ht, ts);
    int stride = d->chunk->stride ? d->chunk->stride : (int)v->info.size.width * 4;
    if (w < 16 || ht < 16 || stride < (int)v->info.size.width * 4 ||
        d->chunk->offset + (uint64_t)stride * (y + ht) > d->maxsize)
        return false;

    AVFrame *f = v->frame;
    f->width = (int)w;
    f->height = (int)ht;
    f->format = v->fmt;
    f->colorspace = AVCOL_SPC_RGB;
    f->color_range = AVCOL_RANGE_JPEG;
    f->linesize[0] = stride;
    f->data[0] = (uint8_t *)d->data + d->chunk->offset + (size_t)y * stride + x * 4;
    cb_recorder_video(v->rec, f, ts);
    return false;
}

static void on_process(void *ud)
{
    cb_pw_video *v = ud;
    struct pw_buffer *b;
    if (v->reader)
        cb_reader_use(v->reader, true);
    while ((b = pw_stream_dequeue_buffer(v->stream)))
        if (!deliver(v, b))
            pw_stream_queue_buffer(v->stream, b);
    if (v->reader)
        cb_reader_use(v->reader, false);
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
    v->cfg = cfg;
    char gpu[64];
    if (desktop_gpu(gpu, sizeof gpu))
        v->reader = cb_reader_open(gpu, rec, cfg->direct);
    v->loop = pw_context_get_main_loop(pw_core_get_context(core));
    if (v->reader && !(v->timer = pw_loop_add_timer(v->loop, on_timer, v)))
        cb_reader_free(&v->reader);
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

    uint8_t buf[8192];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof buf);
    const struct spa_pod *params[2 * SPA_N_ELEMENTS(formats)];
    uint32_t n = offer(v, &b, params);
    if (v->reader)
        cb_reader_use(v->reader, false);
    int r = pw_stream_connect(v->stream, PW_DIRECTION_INPUT, node,
                              PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS, params, n);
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
    if (v->timer)
        pw_loop_destroy_source(v->loop, v->timer);
    if (v->stream)
        pw_stream_destroy(v->stream);
    cb_reader_free(&v->reader);
    /* The frame only ever pointed into PipeWire's memory. */
    v->frame->data[0] = NULL;
    av_frame_free(&v->frame);
    free(v);
    *pv = NULL;
}
