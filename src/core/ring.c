/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/ring.h"
#include "core/os.h"

#include <libavutil/avutil.h>
#include <libavutil/mathematics.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

/* Audio and video of the same instant do not arrive together, so hold on to a
 * little more than asked: otherwise evicting a GOP could take audio that
 * belongs to the next one. */
#define SLACK_US 1000000
/* Sound from before a clip's start to keep with it; see mux.c. */
#define PREROLL_US 160000
#define STREAMS 32

typedef struct
{
    AVPacket *pkt;
    int64_t us;
} entry;

/* Packets are copied one after the other into blocks of this size, and a block is given back when its last packet is gone. With
 * malloc, a recording of 3 GB left all of it with Trophy when the screen stood still again: free, but in pieces between others. */
#define BLOCK (4 << 20)

typedef struct
{
    atomic_int users; /* packets in it, and the ring while it fills it */
    size_t size, used;
} block;

struct cb_ring
{
    block *fill;
    cb_mutex lock;
    entry *e; /* circular, cap is a power of two */
    int cap, head, n;
    size_t bytes, max_bytes;
    int64_t keep_us, newest_us;
    int64_t upto_us[STREAMS]; /* where each stream ends */
    cb_cond grew;
    bool warned;
};

#define AT(r, i) ((r)->e[((r)->head + (i)) & ((r)->cap - 1)])

static bool is_key(const entry *e)
{
    return e->pkt->stream_index == 0 && (e->pkt->flags & AV_PKT_FLAG_KEY);
}

static void leave_block(void *opaque, uint8_t *data)
{
    block *b = opaque;
    if (atomic_fetch_sub(&b->users, 1) == 1)
        cb_pages_free(b, b->size);
}

/* Room for n bytes, or NULL. With the lock. */
static AVBufferRef *room(cb_ring *r, size_t n)
{
    enum
    {
        ALIGN = 64
    };
    const size_t head = (sizeof(block) + ALIGN - 1) / ALIGN * ALIGN;
    n = (n + ALIGN - 1) / ALIGN * ALIGN;
    if (!r->fill || r->fill->used + n > r->fill->size)
    {
        const size_t size = head + n > BLOCK ? head + n : BLOCK;
        block *b = cb_pages_new(size);
        if (!b)
            return NULL;
        atomic_init(&b->users, 1);
        b->size = size;
        b->used = head;
        if (r->fill)
            leave_block(r->fill, NULL);
        r->fill = b;
    }
    block *b = r->fill;
    atomic_fetch_add(&b->users, 1);
    AVBufferRef *ref = av_buffer_create((uint8_t *)b + b->used, n, leave_block, b, 0);
    if (ref)
        b->used += n;
    else
        atomic_fetch_sub(&b->users, 1); /* not the last: the ring has it, too */
    return ref;
}

/* Into a block. If that is not possible, it works as it is. */
static void move_in(cb_ring *r, AVPacket *p)
{
    cb_lock(&r->lock);
    AVBufferRef *b = p->size > 0 ? room(r, (size_t)p->size + AV_INPUT_BUFFER_PADDING_SIZE) : NULL;
    cb_unlock(&r->lock);
    if (!b)
    {
        cb_packet_fit(p);
        return;
    }
    memcpy(b->data, p->data, (size_t)p->size);
    memset(b->data + p->size, 0, AV_INPUT_BUFFER_PADDING_SIZE);
    av_buffer_unref(&p->buf);
    p->buf = b;
    p->data = b->data;
}

cb_ring *cb_ring_new(int64_t keep_us, size_t max_bytes)
{
    cb_ring *r = calloc(1, sizeof *r);
    if (!r)
        return NULL;
    r->cap = 1024;
    r->e = calloc(r->cap, sizeof *r->e);
    if (!r->e)
    {
        free(r);
        return NULL;
    }
    r->keep_us = keep_us;
    r->max_bytes = max_bytes;
    r->newest_us = AV_NOPTS_VALUE;
    cb_mutex_init(&r->lock);
    cb_cond_init(&r->grew);
    return r;
}

static void pop(cb_ring *r)
{
    entry *e = &AT(r, 0);
    r->bytes -= e->pkt->size;
    av_packet_free(&e->pkt);
    r->head = (r->head + 1) & (r->cap - 1);
    r->n--;
}

void cb_ring_free(cb_ring **pr)
{
    cb_ring *r = *pr;
    if (!r)
        return;
    while (r->n)
        pop(r);
    if (r->fill)
        leave_block(r->fill, NULL);
    cb_mutex_destroy(&r->lock);
    cb_cond_destroy(&r->grew);
    free(r->e);
    free(r);
    *pr = NULL;
}

/* Position of the first keyframe at or after i, or -1. */
static int next_key(cb_ring *r, int i)
{
    for (; i < r->n; i++)
        if (is_key(&AT(r, i)))
            return i;
    return -1;
}

static void evict(cb_ring *r)
{
    for (;;)
    {
        int first = next_key(r, 0);
        int second = first < 0 ? -1 : next_key(r, first + 1);
        if (second < 0)
            return;
        bool over = r->bytes > r->max_bytes;
        if (!over && AT(r, second).us > r->newest_us - r->keep_us - SLACK_US)
            return;
        if (over && !r->warned && AT(r, second).us > r->newest_us - r->keep_us)
        {
            LOGW("buffer hit its %zu MB limit; clips will be shorter than configured",
                 r->max_bytes >> 20);
            r->warned = true;
        }
        while (second--)
            pop(r);
    }
}

void cb_packet_fit(AVPacket *p)
{
    size_t need = (size_t)p->size + AV_INPUT_BUFFER_PADDING_SIZE;
    if (!p->buf || p->buf->size <= need + need / 4 + 1024)
        return;
    AVBufferRef *b = av_buffer_alloc(need);
    if (!b)
        return; /* it works as it is */
    memcpy(b->data, p->data, (size_t)p->size);
    memset(b->data + p->size, 0, AV_INPUT_BUFFER_PADDING_SIZE);
    av_buffer_unref(&p->buf);
    p->buf = b;
    p->data = b->data;
}

int cb_ring_push(cb_ring *r, AVPacket *src)
{
    AVPacket *pkt = av_packet_alloc();
    if (!pkt)
        return AVERROR(ENOMEM);
    av_packet_move_ref(pkt, src);
    move_in(r, pkt);

    cb_lock(&r->lock);
    if (r->n == r->cap)
    {
        entry *e = malloc(2 * r->cap * sizeof *e);
        if (!e)
        {
            cb_unlock(&r->lock);
            av_packet_free(&pkt);
            return AVERROR(ENOMEM);
        }
        for (int i = 0; i < r->n; i++)
            e[i] = AT(r, i);
        free(r->e);
        r->e = e;
        r->head = 0;
        r->cap *= 2;
    }
    entry *e = &AT(r, r->n);
    e->pkt = pkt;
    e->us = av_rescale_q(pkt->pts, pkt->time_base, AV_TIME_BASE_Q);
    r->n++;
    r->bytes += pkt->size;
    if (pkt->stream_index == 0 && (r->newest_us == AV_NOPTS_VALUE || e->us > r->newest_us))
        r->newest_us = e->us;
    if (pkt->stream_index < STREAMS)
        r->upto_us[pkt->stream_index] =
            av_rescale_q(pkt->pts + pkt->duration, pkt->time_base, AV_TIME_BASE_Q);
    if (is_key(e))
        evict(r);
    cb_signal(&r->grew);
    cb_unlock(&r->lock);
    return 0;
}

int64_t cb_ring_wait_key(cb_ring *r, int64_t us, int n, int64_t deadline)
{
    int64_t key = CB_RING_ALL;
    bool ready;
    cb_lock(&r->lock);
    for (;;)
    {
        for (int i = next_key(r, 0); i >= 0 && key == CB_RING_ALL; i = next_key(r, i + 1))
            if (AT(r, i).us >= us)
                key = AT(r, i).us;
        ready = key != CB_RING_ALL;
        for (int i = 1; ready && i < n && i < STREAMS; i++)
            ready = r->upto_us[i] >= key;
        if (ready || cb_now_ns() >= deadline)
            break;
        cb_wait_until(&r->grew, &r->lock, deadline);
    }
    cb_unlock(&r->lock);
    return ready ? key : CB_RING_ALL; /* sound still on its way would be lost */
}

int cb_ring_snapshot(cb_ring *r, int64_t dur_us, int64_t end_us, cb_snapshot *s)
{
    memset(s, 0, sizeof *s);
    s->end_us = end_us;
    cb_lock(&r->lock);
    int start = next_key(r, 0);
    int64_t newest_us = end_us < r->newest_us ? end_us : r->newest_us;
    if (start < 0 || AT(r, start).us >= end_us)
    {
        cb_unlock(&r->lock);
        return AVERROR(EAGAIN);
    }
    for (int i = start; (i = next_key(r, i + 1)) >= 0;)
    {
        if (AT(r, i).us > newest_us - dur_us || AT(r, i).us >= end_us)
            break;
        start = i;
    }
    int64_t start_us = AT(r, start).us;
    s->start = AT(r, start).pkt->pts;
    s->start_tb = AT(r, start).pkt->time_base;
    s->pkts = calloc(r->n, sizeof *s->pkts);
    int err = s->pkts ? 0 : AVERROR(ENOMEM);
    for (int i = 0; i < r->n && !err; i++)
    {
        entry *e = &AT(r, i);
        /* Audio is chosen by time, since it may have arrived early. */
        if (e->us >= end_us ||
            (e->pkt->stream_index == 0 ? i < start : e->us < start_us - PREROLL_US))
            continue;
        s->pkts[s->n] = av_packet_clone(e->pkt);
        if (s->pkts[s->n])
            s->n++;
        else
            err = AVERROR(ENOMEM);
    }
    cb_unlock(&r->lock);
    if (err)
        cb_snapshot_free(s);
    return err;
}

void cb_ring_discard(cb_ring *r, const cb_snapshot *s)
{
    int64_t key_us = s->end_us, all_us = INT64_MAX, upto_us[STREAMS];
    if (key_us == CB_RING_ALL)
    {
        for (int i = 0; i < STREAMS; i++)
            upto_us[i] = INT64_MIN;
        for (int i = 0; i < s->n; i++)
        {
            const AVPacket *p = s->pkts[i];
            int64_t us = av_rescale_q(p->pts + p->duration, p->time_base, AV_TIME_BASE_Q);
            if (p->stream_index < STREAMS && us > upto_us[p->stream_index])
                upto_us[p->stream_index] = us;
        }
        for (int i = 0; i < STREAMS; i++)
            if (upto_us[i] != INT64_MIN && upto_us[i] < all_us)
                all_us = upto_us[i];
        key_us = INT64_MIN;
        for (int i = 0; i < s->n; i++)
        {
            const AVPacket *p = s->pkts[i];
            int64_t us = av_rescale_q(p->pts, p->time_base, AV_TIME_BASE_Q);
            if (p->stream_index == 0 && (p->flags & AV_PKT_FLAG_KEY) && us <= all_us && us > key_us)
                key_us = us;
        }
    }
    cb_lock(&r->lock);
    int key = next_key(r, 0), kept = 0;
    while (key >= 0 && AT(r, key).us < key_us)
        key = next_key(r, key + 1);
    /* By time, as the sound of the next clip may have arrived before its picture. */
    for (int i = 0; key >= 0 && i < r->n; i++)
    {
        entry e = AT(r, i);
        if (e.pkt->stream_index == 0 ? i < key : e.us < key_us - PREROLL_US)
        {
            r->bytes -= e.pkt->size;
            av_packet_free(&e.pkt);
        }
        else
        {
            AT(r, kept++) = e;
        }
    }
    if (key >= 0)
        r->n = kept;
    cb_unlock(&r->lock);
}

int64_t cb_snapshot_missing_us(const cb_snapshot *s)
{
    AVRational tb = { 1, 1 };
    int64_t first = INT64_MAX, end = INT64_MIN, filled = 0;
    for (int i = 0; i < s->n; i++)
    {
        const AVPacket *p = s->pkts[i];
        if (p->stream_index)
            continue;
        first = FFMIN(first, p->pts);
        end = FFMAX(end, p->pts + p->duration);
        filled += p->duration;
        tb = p->time_base;
    }
    return filled && filled < end - first ? av_rescale_q(end - first - filled, tb, AV_TIME_BASE_Q) : 0;
}

const AVCodecContext *cb_packet_enc(const AVPacket *p)
{
    return p->opaque_ref ? (const AVCodecContext *)p->opaque_ref->data : NULL;
}

const AVCodecContext *cb_snapshot_enc(const cb_snapshot *s)
{
    for (int i = 0; i < s->n; i++)
        if (!s->pkts[i]->stream_index)
            return cb_packet_enc(s->pkts[i]);
    return NULL;
}

int64_t cb_snapshot_us(const cb_snapshot *s)
{
    int64_t us = 0;
    for (int i = 0; i < s->n; i++)
        if (!s->pkts[i]->stream_index)
            us = FFMAX(us, av_rescale_q(s->pkts[i]->pts + s->pkts[i]->duration - s->start,
                                        s->start_tb, AV_TIME_BASE_Q));
    return us;
}

int cb_snapshot_split(cb_snapshot *s, cb_snapshot *rest)
{
    const AVCodecContext *enc = cb_snapshot_enc(s);
    int at = 0;
    memset(rest, 0, sizeof *rest);
    while (at < s->n && (s->pkts[at]->stream_index || cb_packet_enc(s->pkts[at]) == enc))
        at++;
    if (at == s->n)
        return 0;

    const AVPacket *p = s->pkts[at];
    int64_t us = av_rescale_q(p->pts, p->time_base, AV_TIME_BASE_Q);
    rest->start = p->pts;
    rest->start_tb = p->time_base;
    rest->end_us = s->end_us;
    /* Both need the sound around the change: one ends and the other starts within it. */
    if (!(rest->pkts = calloc(s->n, sizeof *rest->pkts)))
        return AVERROR(ENOMEM);
    for (int i = 0; i < s->n; i++)
    {
        p = s->pkts[i];
        if (p->stream_index ? av_rescale_q(p->pts, p->time_base, AV_TIME_BASE_Q) < us - PREROLL_US : i < at)
            continue;
        if (!(rest->pkts[rest->n] = av_packet_clone(p)))
        {
            cb_snapshot_free(rest);
            return AVERROR(ENOMEM);
        }
        rest->n++;
    }
    int kept = 0;
    for (int i = 0; i < s->n; i++)
    {
        AVPacket *q = s->pkts[i];
        if (q->stream_index ? av_rescale_q(q->pts, q->time_base, AV_TIME_BASE_Q) < us : i < at)
            s->pkts[kept++] = q;
        else
            av_packet_free(&q);
    }
    s->n = kept;
    s->end_us = us;
    return 1;
}

int cb_snapshot_clone(const cb_snapshot *s, cb_snapshot *out)
{
    *out = *s;
    out->n = 0;
    if (!(out->pkts = calloc((size_t)s->n + 1, sizeof *out->pkts)))
        return AVERROR(ENOMEM);
    for (; out->n < s->n; out->n++)
        if (!(out->pkts[out->n] = av_packet_clone(s->pkts[out->n])))
        {
            cb_snapshot_free(out);
            return AVERROR(ENOMEM);
        }
    return 0;
}

void cb_snapshot_free(cb_snapshot *s)
{
    for (int i = 0; i < s->n; i++)
        av_packet_free(&s->pkts[i]);
    free(s->pkts);
    memset(s, 0, sizeof *s);
}

void cb_ring_get_stats(cb_ring *r, cb_ring_stats *s)
{
    cb_lock(&r->lock);
    int k = next_key(r, 0);
    int64_t d = k < 0 ? 0 : r->newest_us - AT(r, k).us;
    s->duration_us = d < r->keep_us ? d : r->keep_us;
    s->bytes = r->bytes;
    s->max_bytes = r->max_bytes;
    s->packets = r->n;
    cb_unlock(&r->lock);
}
