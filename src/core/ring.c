/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/ring.h"
#include "core/os.h"

#include <libavutil/avutil.h>
#include <libavutil/mathematics.h>
#include <stdlib.h>
#include <string.h>

/* Audio and video of the same instant do not arrive together, so hold on to a
 * little more than asked: otherwise evicting a GOP could take audio that
 * belongs to the next one. */
#define SLACK_US 1000000

typedef struct {
    AVPacket *pkt;
    int64_t us;
} entry;

struct cb_ring {
    cb_mutex lock;
    entry *e; /* circular, cap is a power of two */
    int cap, head, n;
    size_t bytes, max_bytes;
    int64_t keep_us, newest_us;
    bool warned;
};

#define AT(r, i) ((r)->e[((r)->head + (i)) & ((r)->cap - 1)])

static bool is_key(const entry *e)
{
    return e->pkt->stream_index == 0 && (e->pkt->flags & AV_PKT_FLAG_KEY);
}

cb_ring *cb_ring_new(int64_t keep_us, size_t max_bytes)
{
    cb_ring *r = calloc(1, sizeof *r);
    if (!r)
        return NULL;
    r->cap = 1024;
    r->e = calloc(r->cap, sizeof *r->e);
    if (!r->e) {
        free(r);
        return NULL;
    }
    r->keep_us = keep_us;
    r->max_bytes = max_bytes;
    r->newest_us = AV_NOPTS_VALUE;
    cb_mutex_init(&r->lock);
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
    cb_mutex_destroy(&r->lock);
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
    for (;;) {
        int first = next_key(r, 0);
        int second = first < 0 ? -1 : next_key(r, first + 1);
        if (second < 0)
            return;
        bool over = r->bytes > r->max_bytes;
        if (!over && AT(r, second).us > r->newest_us - r->keep_us - SLACK_US)
            return;
        if (over && !r->warned && AT(r, second).us > r->newest_us - r->keep_us) {
            LOGW("buffer hit its %zu MB limit; clips will be shorter than configured",
                 r->max_bytes >> 20);
            r->warned = true;
        }
        while (second--)
            pop(r);
    }
}

int cb_ring_push(cb_ring *r, AVPacket *src)
{
    AVPacket *pkt = av_packet_alloc();
    if (!pkt)
        return AVERROR(ENOMEM);
    av_packet_move_ref(pkt, src);

    cb_lock(&r->lock);
    if (r->n == r->cap) {
        entry *e = malloc(2 * r->cap * sizeof *e);
        if (!e) {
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
    if (is_key(e))
        evict(r);
    cb_unlock(&r->lock);
    return 0;
}

int cb_ring_snapshot(cb_ring *r, int64_t dur_us, cb_snapshot *s)
{
    memset(s, 0, sizeof *s);
    cb_lock(&r->lock);
    int start = next_key(r, 0);
    if (start < 0) {
        cb_unlock(&r->lock);
        return AVERROR(EAGAIN);
    }
    for (int i = start; (i = next_key(r, i + 1)) >= 0;) {
        if (AT(r, i).us > r->newest_us - dur_us)
            break;
        start = i;
    }
    int64_t start_us = AT(r, start).us;
    s->start = AT(r, start).pkt->pts;
    s->start_tb = AT(r, start).pkt->time_base;
    s->pkts = calloc(r->n, sizeof *s->pkts);
    int err = s->pkts ? 0 : AVERROR(ENOMEM);
    for (int i = 0; i < r->n && !err; i++) {
        entry *e = &AT(r, i);
        /* Audio is chosen by time, since it may have arrived early. */
        if (e->pkt->stream_index == 0 ? i < start : e->us < start_us)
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
    int64_t key_us = AV_NOPTS_VALUE;
    for (int i = s->n - 1; i >= 0 && key_us == AV_NOPTS_VALUE; i--) {
        const AVPacket *p = s->pkts[i];
        if (p->stream_index == 0 && (p->flags & AV_PKT_FLAG_KEY))
            key_us = av_rescale_q(p->pts, p->time_base, AV_TIME_BASE_Q);
    }
    cb_lock(&r->lock);
    /* It may already have been pushed out by newer footage. */
    for (int i = next_key(r, 0); i >= 0; i = next_key(r, i + 1)) {
        if (AT(r, i).us < key_us)
            continue;
        while (i--)
            pop(r);
        break;
    }
    cb_unlock(&r->lock);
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
