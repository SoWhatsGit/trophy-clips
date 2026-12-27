/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The replay buffer: encoded packets of every track, held by reference.
 * Stream 0 is video. Packets must carry a valid time_base. */
#ifndef CB_RING_H
#define CB_RING_H

#include <libavcodec/packet.h>
#include <stddef.h>
#include <stdint.h>

typedef struct cb_ring cb_ring;

typedef struct {
    int64_t duration_us; /* what a save would get right now */
    size_t bytes, max_bytes;
    int packets;
} cb_ring_stats;

typedef struct {
    AVPacket **pkts;
    int n;
    AVRational start_tb; /* `start` is the first keyframe's pts in this base */
    int64_t start;
} cb_snapshot;

cb_ring *cb_ring_new(int64_t keep_us, size_t max_bytes);
void cb_ring_free(cb_ring **r);
/* Takes over the packet's reference; pkt is blank afterwards. */
int cb_ring_push(cb_ring *r, AVPacket *pkt);
/* The last `dur_us`, extended back to a keyframe. Payloads are shared, not
 * copied, and recording continues meanwhile. AVERROR(EAGAIN) if empty. */
int cb_ring_snapshot(cb_ring *r, int64_t dur_us, cb_snapshot *out);
/* Forgets everything a snapshot covered, except the group of pictures that was
 * still being recorded, which the next clip needs to start from. */
void cb_ring_discard(cb_ring *r, const cb_snapshot *s);
void cb_snapshot_free(cb_snapshot *s);
void cb_ring_get_stats(cb_ring *r, cb_ring_stats *s);

#endif
