/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Video encoding: picks an encoder that works on this machine and converts
 * captured frames into what it wants (on the GPU where possible). */
#ifndef CB_VENC_H
#define CB_VENC_H

#include "core/config.h"
#include "core/ring.h"

#include <libavcodec/avcodec.h>

typedef struct cb_venc cb_venc;

/* like: a captured frame, for its size and format. BGR0; NV12 in BT.709, which costs less; or that in the graphics
 * card's memory (D3D11, or VAAPI on Linux), which costs least, if the encoder can read it there. NULL if nothing works. */
cb_venc *cb_venc_open(const cb_config *cfg, const AVFrame *like);
void cb_venc_free(cb_venc **v);
const char *cb_venc_name(const cb_venc *v);
bool cb_venc_d3d11(const cb_venc *v); /* NVENC, without CUDA */
const AVCodecContext *cb_venc_ctx(const cb_venc *v);
bool cb_venc_direct(const cb_venc *v); /* it reads frames in the graphics card's memory */
/* Whether frames like this one are what it was opened for. */
bool cb_venc_fits(const cb_venc *v, const AVFrame *in);
/* Such a frame, but empty: for opening another. */
int cb_venc_like(const cb_venc *v, AVFrame *out);

/* Turns a captured frame into one the encoder takes. The result does not
 * refer to the input's memory, unless that is on the graphics card. Frames of another size are scaled to the one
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
