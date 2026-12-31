/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The replay buffer: encoded packets of every track, held by reference.
 * Stream 0 is video. Packets must carry a valid time_base. */
#ifndef CB_RING_H
#define CB_RING_H

#include <libavcodec/avcodec.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct cb_ring cb_ring;

typedef struct
{
    int64_t duration_us; /* what a save would get right now */
    size_t bytes, max_bytes;
    int packets;
} cb_ring_stats;

typedef struct
{
    AVPacket **pkts;
    int n;
    AVRational start_tb; /* `start` is the first keyframe's pts in this base */
    int64_t start;
    int64_t end_us; /* where it ends and the next clip starts, or CB_RING_ALL */
} cb_snapshot;

#define CB_RING_ALL INT64_MAX

cb_ring *cb_ring_new(int64_t keep_us, size_t max_bytes);
void cb_ring_free(cb_ring **r);
/* For packets that are kept. Encoders may put each into a buffer that would hold the largest
 * one: SVT-AV1 took 15 GB for 160 MB of video. This gives it one of its own size. */
void cb_packet_fit(AVPacket *p);
/* Takes over the packet's reference; pkt is blank afterwards. */
int cb_ring_push(cb_ring *r, AVPacket *pkt);
/* Waits for a keyframe at or after `us`, and for streams 1 to n - 1 to get as
 * far as that. Returns its time, or CB_RING_ALL if that took too long. */
int64_t cb_ring_wait_key(cb_ring *r, int64_t us, int n, int64_t deadline_ns);
/* The last `dur_us` before `end_us`, extended back to a keyframe; a little more
 * of the sound, which its decoders need to get going. Payloads are shared, not
 * copied, and recording continues meanwhile. AVERROR(EAGAIN) if empty. */
int cb_ring_snapshot(cb_ring *r, int64_t dur_us, int64_t end_us, cb_snapshot *out);
/* Forgets what a snapshot covered: the next clip starts with the frame after it.
 * If it had no end, clips overlap instead: the next one starts with the last
 * keyframe that every stream had got to, so that nothing is lost. */
void cb_ring_discard(cb_ring *r, const cb_snapshot *s);
/* For how long frames are missing in all, where the recorder could not keep up. */
int64_t cb_snapshot_missing_us(const cb_snapshot *s);
/* What made a picture: enough to write or decode it, not an encoder that works.
 * Valid as long as the packet. The screen's size may have changed in between. */
const AVCodecContext *cb_packet_enc(const AVPacket *p);
const AVCodecContext *cb_snapshot_enc(const cb_snapshot *s); /* of the first picture */
/* If the pictures change, for instance in size, leaves those before that in s, with
 * their sound, and moves what follows to `rest`. Returns whether they do, or an error,
 * with s as it was. */
int cb_snapshot_split(cb_snapshot *s, cb_snapshot *rest);
int64_t cb_snapshot_us(const cb_snapshot *s);                  /* how long its pictures last */
int cb_snapshot_clone(const cb_snapshot *s, cb_snapshot *out); /* payloads are shared */
void cb_snapshot_free(cb_snapshot *s);
void cb_ring_get_stats(cb_ring *r, cb_ring_stats *s);

#endif
