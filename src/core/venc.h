/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Video encoding: picks an encoder that works on this machine and converts
 * captured frames into what it wants (on the GPU where possible). */
#ifndef CB_VENC_H
#define CB_VENC_H

#include "core/config.h"
#include "core/ring.h"

#include <libavcodec/avcodec.h>

typedef struct cb_venc cb_venc;

/* w, h and format are those of the captured frames: BGR0, or NV12 in BT.709, which costs
 * less. NULL if nothing works. */
cb_venc *cb_venc_open(const cb_config *cfg, int w, int h, enum AVPixelFormat format);
void cb_venc_free(cb_venc **v);
const char *cb_venc_name(const cb_venc *v);
bool cb_venc_d3d11(const cb_venc *v); /* NVENC, without CUDA */
const AVCodecContext *cb_venc_ctx(const cb_venc *v);
/* Whether frames of this size are what it was opened for. */
bool cb_venc_fits(const cb_venc *v, int w, int h);

/* Turns a captured frame into one the encoder takes. The result does not
 * refer to the input's memory. Frames of another size are scaled to the one
 * the encoder was opened with. Call from one thread at a time. */
int cb_venc_convert(cb_venc *v, const AVFrame *in, AVFrame *out);
/* Gives back memory of frames that are not in use; for the thread that converts. */
void cb_venc_shrink(cb_venc *v);
/* pts counts frames at cfg->fps. Packets go to the ring as stream 0, each with what
 * cb_packet_enc tells. key: a clip can start here. Not every encoder may heed it.
 * Without a frame: what the encoder still holds; it takes no more after that. */
int cb_venc_encode(cb_venc *v, AVFrame *f, int64_t pts, bool key, cb_ring *ring);

/* What an encoder says of its video before it starts may be wrong: Mesa's driver for AMD
 * corrects FFmpeg's settings and tells only in the first picture. MP4 leaves out what a
 * picture says, and then nothing can be decoded. So this takes it from there. */
int cb_venc_real_headers(AVCodecParameters *par, const AVPacket *first);

/* Calls cb for every encoder this program knows, with whether it opens. */
void cb_venc_list(const cb_config *cfg, void (*cb)(const char *codec, const char *encoder, int ok));

#endif
