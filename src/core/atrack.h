/* SPDX-License-Identifier: GPL-3.0-or-later */
/* One audio track: keeps captured samples aligned to the recording's clock,
 * encodes them, and hands the packets to the ring. */
#ifndef CB_ATRACK_H
#define CB_ATRACK_H

#include "core/config.h"
#include "core/ring.h"

#include <libavcodec/avcodec.h>

#define CB_RATE 48000
#define CB_CHANNELS 2

typedef struct cb_atrack cb_atrack;

/* t0_ns is the time of the recording's first video frame. */
cb_atrack *cb_atrack_open(const cb_config *cfg, int stream_index, int64_t t0_ns, cb_ring *ring);
void cb_atrack_free(cb_atrack **t);
const AVCodecContext *cb_atrack_ctx(const cb_atrack *t);
/* Interleaved stereo float at 48 kHz; ts_ns is when the first sample was
 * captured. Gaps become silence. */
int cb_atrack_push(cb_atrack *t, const float *samples, int n, int64_t ts_ns);
/* Call regularly: writes silence if the source has gone quiet. */
int cb_atrack_tick(cb_atrack *t, int64_t now_ns);

#endif
