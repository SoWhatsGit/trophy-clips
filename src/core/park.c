/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/park.h"
#include "core/os.h"

#include <dirent.h>
#include <errno.h>
#include <libavutil/adler32.h>
#include <libavutil/pixdesc.h>
#include <libavutil/samplefmt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PIECE (4 << 20)
#define PAUSE_MS 8               /* after each piece: at most 500 MB a second */
#define SETTLE 16                /* pieces until they have to be on the drive */
#define SPARE ((int64_t)5 << 30) /* to be left free there */
#define MOST_ABOUT (256 << 20)
#define MOST_QUEUES 16
#define MAX_ENCS 64 /* sizes that the screen had during a clip */

/* The file: this, one byte that counts tries (and, times 16, those that crashed), the length and the checksum of the next part, that
 * part, which tells all but the packets' payloads, and then those. */
static const char magic[8] = { 'T', 'R', 'O', 'P', 'H', 'Y', 'Q', '1' };
#define TRIES_AT 8
#define ABOUT_AT 17

struct cb_park
{
    intptr_t file;
    char path[1200];
    int64_t payload_at;
    uint32_t *sums; /* of the payloads */
    int n;
    int tries;                              /* that byte */
    bool marks;                             /* a crash would be noted in it */
    AVCodecContext *own[CB_MAX_TRACKS + 1]; /* of a file from before */
    char titles[CB_MAX_TRACKS + 1][64];

    char *piece; /* while writing or reading */
    size_t used, at;
    int pieces;
};

/* ---- the part that tells about the clip ---- */

typedef struct
{
    uint8_t *data;
    size_t n, cap, at;
    bool bad; /* out of memory, or read beyond its end */
} text;

static void put(text *t, const void *data, size_t n)
{
    if (t->n + n > t->cap)
    {
        size_t cap = (t->n + n) * 2 + 4096;
        uint8_t *d = realloc(t->data, cap);
        if (!d)
        {
            t->bad = true;
            return;
        }
        t->data = d;
        t->cap = cap;
    }
    if (n)
        memcpy(t->data + t->n, data, n);
    t->n += n;
}
static void put_n(text *t, int64_t v)
{
    put(t, &v, sizeof v);
}
static void put_q(text *t, AVRational q)
{
    put_n(t, q.num);
    put_n(t, q.den);
}
static void put_bytes(text *t, const void *data, size_t n)
{
    put_n(t, (int64_t)n);
    put(t, data, n);
}
static void put_s(text *t, const char *s)
{
    put_bytes(t, s ? s : "", s ? strlen(s) : 0);
}

static const uint8_t *get(text *t, size_t n)
{
    if (t->bad || n > t->n - t->at)
    {
        t->bad = true;
        return NULL;
    }
    t->at += n;
    return t->data + t->at - n;
}
static int64_t get_n(text *t)
{
    int64_t v = 0;
    const uint8_t *d = get(t, sizeof v);
    if (d)
        memcpy(&v, d, sizeof v);
    return v;
}
static AVRational get_q(text *t)
{
    AVRational q;
    q.num = (int)get_n(t);
    q.den = (int)get_n(t);
    return q;
}
static const uint8_t *get_bytes(text *t, size_t *n)
{
    int64_t k = get_n(t);
    *n = k < 0 ? 0 : (size_t)k;
    return k < 0 ? (t->bad = true, NULL) : get(t, *n);
}
static void get_s(text *t, char *out, size_t n)
{
    size_t k;
    const uint8_t *d = get_bytes(t, &k);
    snprintf(out, n, "%.*s", d ? (int)k : 0, d ? (const char *)d : "");
}

/* Formats by name: their numbers may change with FFmpeg's next version. */
static void put_enc(text *t, const AVCodecContext *x)
{
    const bool video = x->codec_type == AVMEDIA_TYPE_VIDEO;
    put_n(t, video);
    put_n(t, x->codec_id);
    put_n(t, x->profile);
    put_n(t, x->level);
    put_n(t, x->bit_rate);
    put_n(t, x->width);
    put_n(t, x->height);
    put_s(t, video ? av_get_pix_fmt_name(x->pix_fmt) : av_get_sample_fmt_name(x->sample_fmt));
    put_q(t, x->sample_aspect_ratio);
    put_n(t, x->color_range);
    put_n(t, x->color_primaries);
    put_n(t, x->color_trc);
    put_n(t, x->colorspace);
    put_n(t, x->chroma_sample_location);
    put_q(t, x->framerate);
    put_q(t, x->time_base);
    put_n(t, x->sample_rate);
    put_n(t, x->ch_layout.nb_channels);
    put_n(t, x->frame_size);
    put_n(t, x->initial_padding);
    put_bytes(t, x->extradata, (size_t)x->extradata_size);
}

static AVCodecContext *get_enc(text *t)
{
    char fmt[64];
    size_t n;
    AVCodecContext *x = avcodec_alloc_context3(NULL);
    if (!x)
        return NULL;
    const bool video = get_n(t);
    x->codec_type = video ? AVMEDIA_TYPE_VIDEO : AVMEDIA_TYPE_AUDIO;
    x->codec_id = (enum AVCodecID)get_n(t);
    x->profile = (int)get_n(t);
    x->level = (int)get_n(t);
    x->bit_rate = get_n(t);
    x->width = (int)get_n(t);
    x->height = (int)get_n(t);
    get_s(t, fmt, sizeof fmt);
    if (video)
        x->pix_fmt = av_get_pix_fmt(fmt);
    else
        x->sample_fmt = av_get_sample_fmt(fmt);
    x->sample_aspect_ratio = get_q(t);
    x->color_range = (enum AVColorRange)get_n(t);
    x->color_primaries = (enum AVColorPrimaries)get_n(t);
    x->color_trc = (enum AVColorTransferCharacteristic)get_n(t);
    x->colorspace = (enum AVColorSpace)get_n(t);
    x->chroma_sample_location = (enum AVChromaLocation)get_n(t);
    x->framerate = get_q(t);
    x->time_base = get_q(t);
    x->sample_rate = (int)get_n(t);
    int channels = (int)get_n(t);
    if (!video)
        av_channel_layout_default(&x->ch_layout, channels);
    x->frame_size = (int)get_n(t);
    x->initial_padding = (int)get_n(t);
    const uint8_t *d = get_bytes(t, &n);
    if (d && n && (x->extradata = av_mallocz(n + AV_INPUT_BUFFER_PADDING_SIZE)))
    {
        memcpy(x->extradata, d, n);
        x->extradata_size = (int)n;
    }
    if (t->bad || (n && !x->extradata) || x->time_base.num <= 0 || x->time_base.den <= 0)
        avcodec_free_context(&x);
    return x;
}

static void put_about(text *t, const cb_snapshot *s, const cb_clip_about *a, const uint32_t *sums)
{
    const AVCodecContext *encs[MAX_ENCS];
    int n = 0;
    put_s(t, a->name);
    put_s(t, a->folder);
    put_n(t, a->max_bytes);
    put_n(t, s->start);
    put_q(t, s->start_tb);
    put_n(t, s->end_us);
    put_n(t, a->n_st);
    for (int i = 0; i < a->n_st; i++)
    {
        put_s(t, a->st[i].title);
        if (i) /* the video's follow */
            put_enc(t, a->st[i].enc);
    }
    put_n(t, s->n);
    for (int i = 0; i < s->n; i++)
    {
        const AVPacket *p = s->pkts[i];
        put_n(t, p->stream_index);
        if (!p->stream_index)
        {
            const AVCodecContext *x = cb_packet_enc(p);
            int k = 0;
            while (k < n && encs[k] != x)
                k++;
            if (!x || k == MAX_ENCS)
            {
                t->bad = true;
                return;
            }
            put_n(t, k);
            if (k == n)
                put_enc(t, encs[n++] = x);
        }
        put_n(t, p->pts);
        put_n(t, p->dts);
        put_n(t, p->duration);
        put_n(t, p->flags);
        put_q(t, p->time_base);
        put_n(t, p->size);
        put_n(t, sums[i]);
        put_n(t, p->side_data_elems);
        for (int k = 0; k < p->side_data_elems; k++)
        {
            put_n(t, p->side_data[k].type);
            put_bytes(t, p->side_data[k].data, p->side_data[k].size);
        }
    }
    /* Files without the rest are fine too, so new things go to the end. */
    put_s(t, a->codec);
    put_s(t, a->quality);
    put_s(t, a->effort);
    put_n(t, a->passes);
}

static void free_enc(void *opaque, uint8_t *data)
{
    AVCodecContext *x = (AVCodecContext *)data;
    avcodec_free_context(&x);
}

static int get_about(text *t, cb_snapshot *s, cb_clip_about *a, cb_park *p)
{
    AVBufferRef *encs[MAX_ENCS] = { 0 };
    int n = 0;
    get_s(t, a->name, sizeof a->name);
    get_s(t, a->folder, sizeof a->folder);
    a->max_bytes = get_n(t);
    s->start = get_n(t);
    s->start_tb = get_q(t);
    s->end_us = get_n(t);
    int64_t n_st = get_n(t);
    t->bad |= n_st < 1 || n_st > CB_MAX_TRACKS + 1 || s->start_tb.num <= 0 || s->start_tb.den <= 0;
    a->n_st = t->bad ? 0 : (int)n_st;
    for (int i = 0; i < a->n_st; i++)
    {
        get_s(t, p->titles[i], sizeof p->titles[i]);
        a->st[i].title = p->titles[i];
        if (i && !(p->own[i] = get_enc(t)))
            t->bad = true;
        a->st[i].enc = p->own[i];
    }
    int64_t packets = get_n(t);
    if (!t->bad && packets > 0 && (size_t)packets < t->n / 64)
    {
        s->pkts = calloc((size_t)packets, sizeof *s->pkts);
        p->sums = calloc((size_t)packets, sizeof *p->sums);
    }
    t->bad |= !s->pkts || !p->sums;
    for (int i = 0; !t->bad && i < packets; i++)
    {
        AVPacket *k = s->pkts[i] = av_packet_alloc();
        if (!k)
        {
            t->bad = true;
            break;
        }
        s->n = p->n = i + 1;
        k->stream_index = (int)get_n(t);
        t->bad |= k->stream_index < 0 || k->stream_index >= a->n_st;
        if (!t->bad && !k->stream_index)
        {
            int64_t e = get_n(t);
            if (e == n && n < MAX_ENCS)
            {
                AVCodecContext *x = get_enc(t);
                if (x && !(encs[n] = av_buffer_create((uint8_t *)x, sizeof *x, free_enc, NULL, AV_BUFFER_FLAG_READONLY)))
                    avcodec_free_context(&x);
                n += encs[n] != NULL;
            }
            t->bad |= e < 0 || e >= n || !(k->opaque_ref = av_buffer_ref(encs[e]));
        }
        k->pts = get_n(t);
        k->dts = get_n(t);
        k->duration = get_n(t);
        k->flags = (int)get_n(t);
        k->time_base = get_q(t);
        k->size = (int)get_n(t);
        p->sums[i] = (uint32_t)get_n(t);
        t->bad |= k->size < 0 || k->time_base.num <= 0 || k->time_base.den <= 0;
        for (int64_t e = get_n(t); !t->bad && e > 0; e--)
        {
            size_t size;
            int type = (int)get_n(t);
            const uint8_t *d = get_bytes(t, &size);
            uint8_t *to = d ? av_packet_new_side_data(k, (enum AVPacketSideDataType)type, size) : NULL;
            if (to)
                memcpy(to, d, size);
            t->bad |= !to;
        }
    }
    for (int i = 0; i < n; i++)
        av_buffer_unref(&encs[i]);
    if (!t->bad && t->at < t->n)
    {
        get_s(t, a->codec, sizeof a->codec);
        get_s(t, a->quality, sizeof a->quality);
        get_s(t, a->effort, sizeof a->effort);
        a->passes = (int)get_n(t);
    }
    return t->bad ? AVERROR_INVALIDDATA : 0;
}

/* ---- the file ---- */

static void release(cb_park **pp)
{
    cb_park *p = *pp;
    if (p->marks)
        cb_crash_mark(-1, 0, 0);
    if (p->file != -1)
        cb_big_close(p->file);
    for (int i = 0; i <= CB_MAX_TRACKS; i++)
        avcodec_free_context(&p->own[i]);
    free(p->sums);
    free(p->piece);
    free(p);
    *pp = NULL;
}

void cb_park_leave(cb_park **pp)
{
    if (*pp)
        release(pp);
}

static bool ends_with(const char *s, const char *end)
{
    const size_t n = strlen(s), k = strlen(end);
    return n >= k && !strcmp(s + n - k, end);
}

/* And the queue's folder, if it was the last one in there. */
static void delete_file(const char *path)
{
    char folder[1200];
    remove(path);
    snprintf(folder, sizeof folder, "%s", path);
    char *name = strrchr(folder, '/');
    if (name)
        *name = 0;
    if (name && ends_with(folder, "/" CB_PARK_QUEUE))
        rmdir(folder);
}

void cb_park_done(cb_park **pp)
{
    char path[1200];
    if (!*pp)
        return;
    snprintf(path, sizeof path, "%s", (*pp)->path);
    release(pp);
    if (*path)
        delete_file(path);
}

static bool roomy(const char *dir, int64_t bytes)
{
    return cb_mkdir_p(dir) == 0 && !cb_dir_in_memory(dir) && cb_disk_free(dir) > bytes + SPARE;
}

bool cb_park_room(const char *dir, int64_t bytes)
{
    char cache[1000];
    cb_cache_dir(cache, sizeof cache);
    return roomy(dir, bytes) || roomy(cache, bytes);
}

int64_t cb_park_budget(const char *dir, int64_t parked)
{
    char cache[1000];
    cb_cache_dir(cache, sizeof cache);
    const char *const dirs[] = { dir, cache };
    int64_t most = 0;
    for (int i = 0; i < 2; i++)
    {
        if (cb_mkdir_p(dirs[i]) || cb_dir_in_memory(dirs[i]))
            continue;
        const int64_t free = cb_disk_free(dirs[i]), left = FFMIN((free + parked) / 4 - parked, free - SPARE);
        most = FFMAX(most, left);
    }
    return most;
}

static int flush(cb_park *p)
{
    int e = cb_big_write(p->file, p->piece, p->used);
    p->used = 0;
    if (e >= 0 && ++p->pieces % SETTLE == 0)
        e = cb_big_settle(p->file);
    return e;
}

atomic_bool cb_park_hurry;

static int push(cb_park *p, const void *data, size_t n, atomic_bool *stop)
{
    for (const char *d = data; n;)
    {
        size_t k = FFMIN(PIECE - p->used, n);
        memcpy(p->piece + p->used, d, k);
        p->used += k;
        d += k;
        n -= k;
        if (p->used < PIECE)
            continue;
        int e = flush(p);
        if (e < 0)
            return e;
        if (*stop)
            return AVERROR_EXIT;
        if (!cb_park_hurry)
            cb_sleep_ms(PAUSE_MS);
    }
    return 0;
}

static uint32_t sum(const uint8_t *data, size_t n)
{
    return (uint32_t)av_adler32_update(1, data, n);
}

/* Folders for clips that had a queue: somebody may choose another one while clips wait there. A line each. */
static void queues_file(char *path, size_t n)
{
    char cache[1000];
    cb_cache_dir(cache, sizeof cache);
    snprintf(path, n, "%s/queues", cache);
}

static int queues(char (*dirs)[1000], int most)
{
    char path[1100], line[1002];
    int n = 0;
    queues_file(path, sizeof path);
    FILE *f = fopen(path, "r");
    while (f && fgets(line, sizeof line, f))
    {
        line[strcspn(line, "\r\n")] = 0;
        if (!*line)
            continue;
        if (n == most) /* the oldest one goes */
            memmove(dirs[0], dirs[1], sizeof *dirs * (size_t)--n);
        snprintf(dirs[n++], sizeof *dirs, "%.999s", line);
    }
    if (f)
        fclose(f);
    return n;
}

static void remember(const char *dir)
{
    char path[1100], known[MOST_QUEUES][1000];
    for (int i = queues(known, MOST_QUEUES); i-- > 0;)
        if (!strcmp(known[i], dir))
            return;
    cb_cache_dir(path, sizeof path);
    cb_mkdir_p(path);
    queues_file(path, sizeof path);
    FILE *f = fopen(path, "a");
    if (!f)
        return;
    fprintf(f, "%s\n", dir);
    fclose(f);
}

/* The whole file, in that folder. */
static int write_in(cb_park *p, const cb_snapshot *s, const text *t, const char *where, atomic_bool *stop)
{
    static atomic_int count;
    const bool queue = ends_with(where, "/" CB_PARK_QUEUE);
    char when[32];
    /* named after the time, for their order */
    int ms = cb_stamp(when, sizeof when);
    for (char *c = when; *c; c++)
        if (*c == ' ' || *c == ':')
            *c = *c == ' ' ? '_' : '-';
    snprintf(p->path, sizeof p->path, "%s/.waiting-%s-%03d-%d", where, when, ms, atomic_fetch_add(&count, 1) % 1000);
    /* Twice, as another program may take the folder away when its last clip is done. */
    for (int i = 0; i < 2 && p->file == -1; i++)
        if (!queue || !cb_mkdir_hidden(where))
            p->file = cb_big_open(p->path, true);
    if (p->file == -1)
    {
        p->path[0] = 0;
        return AVERROR(EACCES);
    }
    const uint32_t head[2] = { (uint32_t)t->n, sum(t->data, t->n) };
    p->used = 0;
    p->pieces = 0;
    int e = push(p, magic, sizeof magic, stop);
    if (e >= 0 && (e = push(p, "", 1, stop)) >= 0 && (e = push(p, head, sizeof head, stop)) >= 0)
        e = push(p, t->data, t->n, stop);
    for (int i = 0; i < s->n && e >= 0; i++)
        e = push(p, s->pkts[i]->data, (size_t)s->pkts[i]->size, stop);
    if (e >= 0 && (e = flush(p)) >= 0)
        e = cb_big_settle(p->file);
    if (e < 0)
    {
        cb_big_close(p->file);
        p->file = -1;
        delete_file(p->path);
        p->path[0] = 0;
    }
    return e;
}

int cb_park_write(const cb_snapshot *s, const cb_clip_about *about, const char *dir, atomic_bool *stop, cb_park **out)
{
    char where[2][1000];
    int64_t bytes = 0;
    text t = { 0 };
    cb_park *p = calloc(1, sizeof *p);
    if (!p)
        return AVERROR(ENOMEM);
    p->file = -1;
    p->n = s->n;
    p->sums = calloc((size_t)s->n + 1, sizeof *p->sums);
    p->piece = malloc(PIECE);
    int e = p->sums && p->piece ? 0 : AVERROR(ENOMEM);
    for (int i = 0; i < s->n && e >= 0; i++)
    {
        p->sums[i] = sum(s->pkts[i]->data, (size_t)s->pkts[i]->size);
        bytes += s->pkts[i]->size;
    }
    if (e >= 0)
    {
        put_about(&t, s, about, p->sums);
        e = t.bad ? AVERROR(ENOMEM) : 0;
    }
    p->payload_at = ABOUT_AT + (int64_t)t.n;
    bytes += (int64_t)t.n;
    if (e >= 0)
    {
        cb_cache_dir(where[1], sizeof where[1]);
        e = AVERROR(ENOSPC);
        if (snprintf(where[0], sizeof where[0], "%s/%s", dir, CB_PARK_QUEUE) < (int)sizeof where[0] && roomy(dir, bytes))
        {
            remember(dir);
            e = write_in(p, s, &t, where[0], stop);
        }
        if (e < 0 && e != AVERROR_EXIT)
        {
            LOGN("no place for the queue in the clips' folder: %s; trying Trophy's own", av_err2str(e));
            e = roomy(where[1], bytes) ? write_in(p, s, &t, where[1], stop) : AVERROR(ENOSPC);
        }
    }
    free(t.data);
    free(p->piece);
    p->piece = NULL;
    if (e < 0)
        cb_park_done(&p);
    *out = p;
    return e;
}

void cb_park_let_go(cb_snapshot *s)
{
    for (int i = 0; i < s->n; i++)
    { /* its size stays */
        av_buffer_unref(&s->pkts[i]->buf);
        s->pkts[i]->data = NULL;
    }
}

/* Returns 1, or 0 at the end of the file, which may come early. */
static int pull(cb_park *p, uint8_t *data, size_t n)
{
    while (n)
    {
        if (p->at == p->used)
        {
            int64_t k = cb_big_read(p->file, p->piece, PIECE);
            if (k <= 0)
                return (int)k;
            p->used = (size_t)k;
            p->at = 0;
        }
        size_t k = FFMIN(p->used - p->at, n);
        memcpy(data, p->piece + p->at, k);
        p->at += k;
        data += k;
        n -= k;
    }
    return 1;
}

int cb_park_read(cb_snapshot *s, cb_park *p)
{
    int i = 0, video = 0;
    p->used = p->at = 0;
    p->piece = malloc(PIECE);
    int e = p->piece ? cb_big_seek(p->file, p->payload_at) : AVERROR(ENOMEM);
    for (; i < s->n && e >= 0; i++)
    {
        AVPacket *k = s->pkts[i];
        size_t n = (size_t)k->size;
        if (!(k->buf = av_buffer_alloc(n + AV_INPUT_BUFFER_PADDING_SIZE)))
        {
            e = AVERROR(ENOMEM);
            break;
        }
        k->data = k->buf->data;
        memset(k->data + n, 0, AV_INPUT_BUFFER_PADDING_SIZE);
        e = pull(p, k->data, n);
        if (e < 0 || (n && e == 0) || sum(k->data, n) != p->sums[i])
            break;
        video += !k->stream_index;
    }
    free(p->piece);
    p->piece = NULL;
    if (e == AVERROR(ENOMEM))
    {
        cb_park_let_go(s);
        return e;
    }
    if (i == s->n)
        return 0;
    if (!video)
        return e < 0 ? e : AVERROR_INVALIDDATA;
    LOGW("the last part of a clip did not get onto the drive: %d of %d pieces are left", i, s->n);
    for (int k = i; k < s->n; k++)
        av_packet_free(&s->pkts[k]);
    s->n = i;
    s->end_us = CB_RING_ALL;
    return 0;
}

static void set_tries(cb_park *p, int n)
{
    char tries = (char)n;
    if (cb_big_write_at(p->file, TRIES_AT, &tries, 1) >= 0)
        cb_big_settle(p->file);
}

int cb_park_try(cb_park *p)
{
    const int before = p->tries & 15;
    if (before < 15)
        p->tries++;
    set_tries(p, p->tries);
    p->marks = true;
    cb_crash_mark(p->file, TRIES_AT, (char)(p->tries < 240 ? p->tries + 16 : p->tries));
    return before;
}

int cb_park_crashes(const cb_park *p)
{
    return p->tries >> 4;
}

void cb_park_untry(cb_park *p)
{
    cb_crash_mark(-1, 0, 0);
    set_tries(p, p->tries - 1);
}

int cb_park_open(const char *path, cb_snapshot *s, cb_clip_about *about, cb_park **out)
{
    memset(s, 0, sizeof *s);
    memset(about, 0, sizeof *about);
    cb_park *p = calloc(1, sizeof *p);
    if (!p)
        return AVERROR(ENOMEM);
    text t = { 0 };
    uint8_t head[ABOUT_AT];
    uint32_t want[2];
    snprintf(p->path, sizeof p->path, "%s", path);
    p->file = cb_big_open(path, false);
    p->piece = malloc(PIECE);
    int e = p->file == -1 ? AVERROR(EACCES) : p->piece ? 0
                                                       : AVERROR(ENOMEM);
    if (e >= 0 && pull(p, head, sizeof head) != 1)
        e = AVERROR_INVALIDDATA;
    if (e >= 0)
    {
        memcpy(want, head + TRIES_AT + 1, sizeof want);
        p->tries = head[TRIES_AT];
        p->payload_at = ABOUT_AT + (int64_t)want[0];
        t.n = want[0];
        if (memcmp(head, magic, sizeof magic) || !t.n || t.n > MOST_ABOUT)
            e = AVERROR_INVALIDDATA;
        else if (!(t.data = malloc(t.n)))
            e = AVERROR(ENOMEM);
        else if (pull(p, t.data, t.n) != 1 || sum(t.data, t.n) != want[1])
            e = AVERROR_INVALIDDATA;
        else
            e = get_about(&t, s, about, p);
    }
    free(t.data);
    free(p->piece);
    p->piece = NULL;
    if (e >= 0)
    {
        *out = p;
        return 0;
    }
    cb_snapshot_free(s);
    if (e == AVERROR_INVALIDDATA) /* it never got as far as the first frame */
        cb_park_done(&p);
    else
        release(&p);
    return e;
}

static int by_time(const void *a, const void *b)
{ /* the folders differ */
    return strcmp(strstr(a, "/.waiting-"), strstr(b, "/.waiting-"));
}

int cb_park_find(const char *dir, char (*paths)[1200], int most)
{
    char known[MOST_QUEUES + 1][1000], where[MOST_QUEUES + 3][1016];
    int n = 0, folders = 0, k = queues(known, MOST_QUEUES);
    bool there = false;
    for (int i = 0; i < k; i++)
        there |= !strcmp(known[i], dir);
    if (!there)
        snprintf(known[k++], sizeof *known, "%s", dir);
    cb_cache_dir(where[folders++], 1000);
    snprintf(where[folders++], sizeof *where, "%s", dir); /* where they were for a while, before there was a folder for them */
    for (int i = 0; i < k; i++)
        snprintf(where[folders++], sizeof *where, "%.999s/%s", known[i], CB_PARK_QUEUE);
    for (int i = 0; i < folders; i++)
    {
        DIR *d = i == 1 && !strcmp(where[0], where[1]) ? NULL : opendir(where[i]);
        for (struct dirent *f; d && n < most && (f = readdir(d));)
            if (!strncmp(f->d_name, ".waiting-", 9) && strlen(f->d_name) < 100)
                snprintf(paths[n++], sizeof *paths, "%.1015s/%.99s", where[i], f->d_name);
        if (d)
            closedir(d);
    }
    qsort(paths, (size_t)n, sizeof *paths, by_time);
    return n;
}
