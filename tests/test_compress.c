/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Records a busy made-up picture and saves it under a size limit, with
 * different numbers of passes, and at the bitrate that instant saving picks. */
#include "core/compress.h"
#include "core/config.h"
#include "core/decoder.h"
#include "core/mux.h"
#include "core/os.h"
#include "core/venc.h"

#include <libavformat/avformat.h>
#include <libavutil/intreadwrite.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum
{
    W = 640,
    H = 360,
    FPS = 30,
    SECONDS = 3
};

static int failures;
#define CHECK(x) \
    do \
    { \
        if (!(x)) \
        { \
            fprintf(stderr, "%s:%d: failed: %s\n", __FILE__, __LINE__, #x); \
            failures++; \
        } \
    } while (0)

/* A coarse pattern that slides, under noise that is new in every picture and
 * gets stronger to the right, so that less quality is always less data. */
static int calm_until, busy_until; /* frames: much moves between them, and there is hardly any noise */
static void draw(AVFrame *f, int n)
{
    static unsigned seed = 1;
    static int jump[H / 16 + 1][W / 16 + 1];
    const bool fight = n >= calm_until && n < busy_until;
    for (int y = 0; busy_until && y <= H / 16; y++)
        for (int x = 0; x <= W / 16; x++)
        {
            seed = seed * 1664525 + 1013904223;
            jump[y][x] = fight ? (int)(seed >> 26) - 32 : 0;
        }
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
        {
            uint8_t *p = f->data[0] + y * f->linesize[0] + x * 4;
            seed = seed * 1664525 + 1013904223;
            int noise = ((int)(seed >> 24) - 128) * x / (W * 2) / (busy_until ? 8 : 1) + jump[y / 16][x / 16];
            int v = 110 + (((x + n * 5) / 24 * 37 + (y + n * 2) / 24 * 91) & 63) + noise;
            p[0] = (uint8_t)v;
            p[1] = (uint8_t)(v + (x >> 4));
            p[2] = (uint8_t)(v + (y >> 3));
            p[3] = 255;
        }
}

/* hole: how many pictures to leave out after the first second */
static int record(const cb_config *c, int hole, cb_venc **v, cb_snapshot *s)
{
    cb_ring *ring = cb_ring_new((c->seconds + 5) * 1000000LL, (size_t)1 << 28);
    AVFrame *in = av_frame_alloc();
    in->format = AV_PIX_FMT_BGR0;
    in->width = W;
    in->height = H;
    in->colorspace = AVCOL_SPC_RGB;
    in->color_range = AVCOL_RANGE_JPEG;
    int e = av_frame_get_buffer(in, 0);
    if (!(*v = cb_venc_open(c, &(AVFrame){ .width = W, .height = H, .format = AV_PIX_FMT_BGR0 })))
        e = -1;
    for (int n = 0; e >= 0 && n < c->fps * c->seconds; n++)
    {
        if (n >= FPS && n < FPS + hole)
            continue;
        AVFrame *f = av_frame_alloc();
        draw(in, n);
        if ((e = cb_venc_convert(*v, in, f)) >= 0)
            e = cb_venc_encode(*v, f, n, false, ring);
        av_frame_free(&f);
    }
    if (e >= 0)
        e = cb_ring_snapshot(ring, 60 * 1000000LL, CB_RING_ALL, s);
    av_frame_free(&in);
    cb_ring_free(&ring);
    return e;
}

/* The first frame of a clip. */
static AVFrame *first_frame(const cb_snapshot *s, const AVCodecContext *from)
{
    AVCodecParameters *par = avcodec_parameters_alloc();
    AVCodecContext *x = avcodec_alloc_context3(avcodec_find_decoder(from->codec_id));
    AVFrame *f = av_frame_alloc();
    int e = avcodec_parameters_from_context(par, from);
    if (e >= 0 && (e = avcodec_parameters_to_context(x, par)) >= 0)
        e = avcodec_open2(x, NULL, NULL);
    for (int i = 0; e >= 0 && i <= s->n; i++)
        if ((e = avcodec_send_packet(x, i < s->n ? s->pkts[i] : NULL)) >= 0 && (e = avcodec_receive_frame(x, f)) != AVERROR(EAGAIN))
            break;
        else
            e = 0;
    avcodec_free_context(&x);
    avcodec_parameters_free(&par);
    return f;
}

#ifdef _WIN32
#define setenv(name, value, over) _putenv_s(name, value)
#endif

static atomic_int spared_at;

/* The recording falls behind when a third of the clip is done. */
static void *spare_later(void *arg)
{
    atomic_int *progress = arg;
    while (*progress < 30)
        cb_sleep_ms(1);
    spared_at = (int)*progress;
    CHECK(cb_decoder_spare() && !cb_decoder_spare());
    return NULL;
}

/* Makes a packet larger with what means nothing: zeros after a unit of H.264 or H.265, and for AV1, which Fedora has
 * instead, a unit for padding. */
static void pad(AVPacket *p, int size, enum AVCodecID id)
{
    const int had = p->size, more = size - had;
    CHECK(av_grow_packet(p, more) >= 0);
    uint8_t *d = p->data + had;
    memset(d, 0, (size_t)more);
    if (id != AV_CODEC_ID_AV1)
        return;
    d[0] = 15 << 3 | 2; /* padding, and its size follows: seven bits in each byte */
    for (int i = 0; i < 4; i++)
        d[1 + i] = (uint8_t)((more - 5) >> 7 * i & 127) | (i < 3 ? 128 : 0);
    d[more - 1] = 128; /* ends with a one */
}

/* A clip that is calm and ends in a fight, out of a recording whose bitrate is the same throughout, as those of graphics
 * cards are: two tries at most, or three with AV1. It took up to eight, as each planned like the one before. */
static void fights(const cb_config *c, int only)
{
    char err[256] = "";
    const bool h264 = avcodec_find_encoder_by_name("libx264");
    /* AV1 would need less than half of 8 MB at its best. */
    const int64_t limit = (int64_t)(h264 ? 8 : 2) << 20;
    for (int k = 0; k < 3; k++)
    {
        if (only >= 0 && k != only)
            continue;
        static const int from[] = { 48, 52, 20 }, to[] = { 59, 60, 31 };
        cb_venc *v = NULL;
        cb_snapshot s = { 0 };
        cb_config l = *c;
        l.seconds = 60;
        calm_until = from[k] * FPS;
        busy_until = to[k] * FPS;
        CHECK(record(&l, 0, &v, &s) >= 0);
        busy_until = 0;
        int most = 0;
        for (int i = 0; i < s.n; i++)
            most = FFMAX(most, s.pkts[i]->size);
        for (int i = 0; i < s.n; i++)
            pad(s.pkts[i], most + 16, cb_venc_ctx(v)->codec_id);
        cb_mux_stream st = { cb_venc_ctx(v), "video" };
        cb_compress_opts o = { "h264", "high", "fast", 0, limit };
        cb_compress_tries = 0;
        CHECK(cb_compress(&s, &st, 1, &o, NULL, err, sizeof err) >= 0);
        printf("a fight from %d to %d s: %lld of %lld bytes, %d tries\n", from[k], to[k], (long long)cb_snapshot_size(&s), (long long)limit,
               cb_compress_tries);
        CHECK(cb_snapshot_size(&s) <= limit && cb_snapshot_size(&s) > limit * 3 / 4);
        CHECK(cb_compress_tries <= (h264 ? 2 : 3) && s.n == FPS * l.seconds);
        if (st.enc != cb_venc_ctx(v))
            avcodec_free_context((AVCodecContext **)&st.enc);
        cb_snapshot_free(&s);
        cb_venc_free(&v);
    }
}

int main(int argc, char **argv)
{
    cb_config c;
    char err[256] = "";
    cb_log_level = CB_DEBUG;
    av_log_set_level(AV_LOG_ERROR);
    cb_config_defaults(&c);
    c.fps = FPS;
    c.seconds = SECONDS;
    c.single = 1;
    c.bitrate_kbps = 20000;
    strcpy(c.encoder, "software");
    CHECK(cb_config_resolve(&c, err, sizeof err) == 0);

    if (argc > 1 && !strcmp(argv[1], "fights")) /* takes as long as the rest */
    {
        fights(&c, argc > 2 ? atoi(argv[2]) : -1);
        return failures != 0;
    }

    /* Compressing: always under the limit, and closer to it with more passes. */
    static const struct
    {
        int passes;
        const char *effort, *codec;
    } how[] = {
        { 0, "fast", "av1" },
        { 1, "fast", "av1" },
        { 5, "fast", "av1" },
        { 1, "slow", "av1" },
        { 0, "normal", "hevc" },
    };
    int64_t size[5] = { 0 }, limit = 0;
    for (int i = 0; i < 5; i++)
    {
        cb_venc *v = NULL;
        cb_snapshot s = { 0 };
        if (record(&c, 0, &v, &s) < 0)
        {
            fprintf(stderr, "cannot record\n");
            return 1;
        }
        int64_t before = cb_snapshot_size(&s);
        limit = before / 6;
        cb_mux_stream st = { cb_venc_ctx(v), "video" };
        atomic_int progress = 0;
        cb_compress_opts o = { how[i].codec, "high", how[i].effort, how[i].passes, limit };
        CHECK(cb_compress(&s, &st, 1, &o, &progress, err, sizeof err) >= 0);
        size[i] = cb_snapshot_size(&s);
        printf("%s, passes %d, %s: %lld of %lld bytes, from %lld\n", how[i].codec, how[i].passes, how[i].effort,
               (long long)size[i], (long long)limit, (long long)before);
        CHECK(size[i] <= limit && size[i] > limit / 4);
        if (st.enc != cb_venc_ctx(v))
            avcodec_free_context((AVCodecContext **)&st.enc);
        cb_snapshot_free(&s);
        cb_venc_free(&v);
    }
    /* Older versions of SVT-AV1 go in larger steps. */
    CHECK(size[0] > limit * 0.7 && size[2] > limit * 0.7 && size[2] >= size[1]);

    /* Pictures the recorder had to skip are filled in. */
    {
        cb_venc *v = NULL;
        cb_snapshot s = { 0 };
        CHECK(record(&c, 7, &v, &s) >= 0);
        CHECK(s.n == FPS * SECONDS - 7);
        cb_mux_stream st = { cb_venc_ctx(v), "video" };
        cb_compress_opts o = { "h264", "small", "fast", 0, 0 };
        CHECK(cb_compress(&s, &st, 1, &o, NULL, err, sizeof err) >= 0);
        bool seen[FPS * SECONDS] = { 0 };
        for (int i = 0; i < s.n; i++)
            if (s.pkts[i]->pts >= 0 && s.pkts[i]->pts < FPS * SECONDS)
                seen[s.pkts[i]->pts] = true;
        int n = 0;
        for (int i = 0; i < FPS * SECONDS; i++)
            n += seen[i];
        printf("with a hole: %d pictures, %d of %d places filled\n", s.n, n, FPS * SECONDS);
        CHECK(s.n == FPS * SECONDS && n == s.n);
        if (st.enc != cb_venc_ctx(v))
            avcodec_free_context((AVCodecContext **)&st.enc);
        cb_snapshot_free(&s);
        cb_venc_free(&v);
    }

    /* Longer ones are sampled first, so the first try should do, or nearly. */
    {
        cb_venc *v = NULL;
        cb_snapshot s = { 0 };
        cb_config l = c;
        l.seconds = 45;
        CHECK(record(&l, 0, &v, &s) >= 0);
        cb_mux_stream st = { cb_venc_ctx(v), "video" };
        const int64_t limit = cb_snapshot_size(&s) / 8;
        cb_compress_opts o = { "h264", "high", "fast", 0, limit };
        int64_t t = cb_now_ns();
        CHECK(cb_compress(&s, &st, 1, &o, NULL, err, sizeof err) >= 0);
        printf("sampled: %lld of %lld bytes in %.1f s\n", (long long)cb_snapshot_size(&s), (long long)limit,
               (double)(cb_now_ns() - t) / 1e9);
        CHECK(cb_snapshot_size(&s) <= limit && cb_snapshot_size(&s) > limit / 2);
        CHECK(s.n == FPS * l.seconds);
        if (st.enc != cb_venc_ctx(v))
            avcodec_free_context((AVCodecContext **)&st.enc);
        cb_snapshot_free(&s);
        cb_venc_free(&v);
    }

    /* The level is only about the work: it does not say how large a clip gets. */
    {
        static const char *const level[] = { "high", "balanced", "small" };
        int64_t bytes[3] = { 0 };
        for (int i = 0; i < 3; i++)
        {
            cb_venc *v = NULL;
            cb_snapshot s = { 0 };
            CHECK(record(&c, 0, &v, &s) >= 0);
            cb_mux_stream st = { cb_venc_ctx(v), "video" };
            cb_compress_opts o = { "av1", level[i], "normal", 0, 0 };
            CHECK(cb_compress(&s, &st, 1, &o, NULL, err, sizeof err) >= 0);
            bytes[i] = cb_snapshot_size(&s);
            if (st.enc != cb_venc_ctx(v))
                avcodec_free_context((AVCodecContext **)&st.enc);
            cb_snapshot_free(&s);
            cb_venc_free(&v);
        }
        printf("high, medium and low: %lld, %lld and %lld bytes\n", (long long)bytes[0], (long long)bytes[1], (long long)bytes[2]);
        CHECK(bytes[1] > bytes[0] * 3 / 4 && bytes[1] < bytes[0] * 3 / 2 && bytes[2] > bytes[0] * 3 / 4 && bytes[2] < bytes[0] * 3 / 2);
    }

    /* The recording needs the graphics card while a clip is being compressed: the processor goes on from the next keyframe, and
     * nothing shows it. Without a graphics card that is what "pretend" is for. */
    {
        cb_venc *v = NULL;
        cb_snapshot rec = { 0 }; /* once: x264 does not always make the same of the same frames when recording */
        cb_config l = c;
        uint8_t *whole = NULL;
        int size = 0;
        l.seconds = 12;
        CHECK(record(&l, 0, &v, &rec) >= 0);
        setenv("TROPHY_DECODER", "pretend", 1);
        for (int k = 0; k < 2; k++)
        {
            cb_snapshot s = rec;
            cb_thread helper;
            s.pkts = malloc((size_t)rec.n * sizeof *s.pkts);
            for (int i = 0; i < rec.n; i++)
                s.pkts[i] = av_packet_clone(rec.pkts[i]);
            cb_mux_stream st = { cb_venc_ctx(v), "video" };
            cb_compress_opts o = { "h264", "high", "fast", 0, 0 };
            int keys = 0;
            for (int i = 0; i < s.n; i++)
                keys += !!(s.pkts[i]->flags & AV_PKT_FLAG_KEY);
            CHECK(keys > 3 && !cb_decoder_spared());
            atomic_int progress = 0;
            if (k)
                CHECK(!cb_thread_start(&helper, spare_later, &progress, "spare"));
            CHECK(cb_compress(&s, &st, 1, &o, &progress, err, sizeof err) >= 0);
            if (k)
            {
                cb_thread_join(helper);
                CHECK(cb_decoder_spared() && spared_at > 0 && spared_at < 90);
            }
            printf("%s: %d frames, %lld bytes, at %d%%\n", k ? "spared" : "not spared", s.n, (long long)cb_snapshot_size(&s), k ? (int)spared_at : 0);
            CHECK(s.n == FPS * l.seconds);
            /* The same frames went in, so the same comes out. */
            for (int i = 0, at = 0; i < s.n; at += s.pkts[i++]->size)
                if (!k)
                {
                    whole = realloc(whole, (size_t)at + (size_t)s.pkts[i]->size);
                    memcpy(whole + at, s.pkts[i]->data, (size_t)s.pkts[i]->size);
                    size = at + s.pkts[i]->size;
                }
                else if (at + s.pkts[i]->size > size || memcmp(whole + at, s.pkts[i]->data, (size_t)s.pkts[i]->size))
                {
                    fprintf(stderr, "frame %d is another one\n", i);
                    failures++;
                    break;
                }
            if (st.enc != cb_venc_ctx(v))
                avcodec_free_context((AVCodecContext **)&st.enc);
            cb_snapshot_free(&s);
        }
        cb_snapshot_free(&rec);
        cb_venc_free(&v);
        free(whole);
        setenv("TROPHY_DECODER", "cuda", 1);
    }

    /* Some AMD cards make AV1 frames larger, at the bottom and on the right: that is cut off, not squeezed in. */
    {
        cb_venc *v = NULL;
        cb_snapshot s = { 0 };
        CHECK(record(&c, 0, &v, &s) >= 0);
        const AVCodecContext *real = cb_venc_ctx(v);
        AVCodecParameters *par = avcodec_parameters_alloc();
        AVCodecContext *meant = avcodec_alloc_context3(NULL);
        CHECK(avcodec_parameters_from_context(par, real) >= 0 && avcodec_parameters_to_context(meant, par) >= 0);
        meant->time_base = real->time_base;
        meant->framerate = real->framerate;
        meant->width = W - 16;
        meant->height = H - 8;
        AVFrame *was = first_frame(&s, real);
        cb_mux_stream st = { meant, "video" };
        cb_compress_opts o = { "h264", "high", "fast", 0, 0 };
        CHECK(cb_compress(&s, &st, 1, &o, NULL, err, sizeof err) >= 0);
        CHECK(st.enc->width == W - 16 && st.enc->height == H - 8);
        AVFrame *is = first_frame(&s, st.enc);
        CHECK(was->width == W && was->height == H && is->width == W - 16 && is->height == H - 8);
        double off = 0;
        for (int y = 0; y < is->height && was->data[0] && is->data[0]; y++)
            for (int x = 0; x < is->width; x++)
                off += abs(was->data[0][y * was->linesize[0] + x] - is->data[0][y * is->linesize[0] + x]);
        off /= (W - 16) * (H - 8);
        printf("larger than it should be: off by %.2f after cutting\n", off);
        CHECK(is->data[0] && off < 4);
        av_frame_free(&was);
        av_frame_free(&is);
        avcodec_parameters_free(&par);
        if (st.enc != meant)
            avcodec_free_context((AVCodecContext **)&st.enc);
        avcodec_free_context(&meant);
        cb_snapshot_free(&s);
        cb_venc_free(&v);
    }

    /* An instant clip stays as it is, but its file says what to show. */
    for (int k = 0; k < 2; k++)
    {
        const char *const path = k ? "test_compress.mkv" : "test_compress.mp4";
        cb_venc *v = NULL;
        cb_snapshot s = { 0 };
        cb_config l = c;
        strcpy(l.codec, "av1");
        l.bitrate_kbps = 3000;
        CHECK(record(&l, 0, &v, &s) >= 0);
        AVCodecParameters *par = avcodec_parameters_alloc();
        AVCodecContext *meant = avcodec_alloc_context3(NULL);
        CHECK(avcodec_parameters_from_context(par, cb_venc_ctx(v)) >= 0 && avcodec_parameters_to_context(meant, par) >= 0);
        meant->time_base = cb_venc_ctx(v)->time_base;
        meant->framerate = cb_venc_ctx(v)->framerate;
        for (int cut = 0; cut < 2; cut++)
        {
            meant->width = W - 16 * cut;
            meant->height = H - 8 * cut;
            CHECK(cb_mux_write(path, k ? "mkv" : "mp4", &(cb_mux_stream){ meant, "video" }, 1, &s) >= 0);
            AVFormatContext *f = NULL;
            CHECK(avformat_open_input(&f, path, NULL, NULL) >= 0);
            const AVCodecParameters *is = f->streams[0]->codecpar;
            const AVPacketSideData *d = av_packet_side_data_get(is->coded_side_data, is->nb_coded_side_data, AV_PKT_DATA_FRAME_CROPPING);
            printf("%s: %dx%d, cut at the bottom %u and on the right %u\n", path, is->width, is->height, d ? AV_RL32(d->data + 4) : 0,
                   d ? AV_RL32(d->data + 12) : 0);
            CHECK(is->width == W && is->height == H && !d == !cut);
            CHECK(!d || (AV_RL32(d->data) == 0 && AV_RL32(d->data + 4) == 8 && AV_RL32(d->data + 8) == 0 && AV_RL32(d->data + 12) == 16));
            avformat_close_input(&f);
        }
        remove(path);
        avcodec_parameters_free(&par);
        avcodec_free_context(&meant);
        cb_snapshot_free(&s);
        cb_venc_free(&v);
    }

    /* The memory a clip takes is what its size says, also with AV1. */
    {
        cb_venc *v = NULL;
        cb_snapshot s = { 0 };
        CHECK(record(&c, 0, &v, &s) >= 0);
        cb_mux_stream st = { cb_venc_ctx(v), "video" };
        cb_compress_opts o = { "av1", "balanced", "fast", 0, 0 };
        CHECK(cb_compress(&s, &st, 1, &o, NULL, err, sizeof err) >= 0);
        size_t held = 0, used = 0;
        for (int i = 0; i < s.n; i++)
        {
            held += s.pkts[i]->buf->size;
            used += (size_t)s.pkts[i]->size;
        }
        printf("av1: %zu bytes in %zu of memory\n", used, held);
        CHECK(held < used + used / 4 + (size_t)s.n * 1100);
        CHECK(!avcodec_is_open((AVCodecContext *)st.enc));
        if (st.enc != cb_venc_ctx(v))
            avcodec_free_context((AVCodecContext **)&st.enc);
        cb_snapshot_free(&s);
        cb_venc_free(&v);
    }

    /* Instant: what the GPU, if there is one to try, or x264 records fits. */
    strcpy(c.save_codec, "copy");
    c.save_mb = 2;
    static const char *const encoders[] = { "nvenc", "software" };
    for (int i = 0; i < 2; i++)
    {
        cb_venc *v = NULL;
        cb_snapshot s = { 0 };
        strcpy(c.encoder, encoders[i]);
        int e = record(&c, 0, &v, &s);
        if (e < 0)
        {
            CHECK(!strcmp(encoders[i], "nvenc"));
            puts("no NVIDIA encoder here");
        }
        else
        {
            printf("instant with %s: %lld bytes at %d kbps\n", cb_venc_name(v),
                   (long long)cb_snapshot_size(&s), cb_config_video_kbps(&c));
            CHECK(cb_snapshot_size(&s) < 2000000 && cb_snapshot_size(&s) > 500000);
        }
        cb_snapshot_free(&s);
        cb_venc_free(&v);
    }
    if (!failures)
        puts("ok");
    return failures != 0;
}
