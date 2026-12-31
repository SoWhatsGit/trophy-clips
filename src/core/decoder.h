/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Opens decoders, on the GPU if possible. The pictures are the same either way.
 *
 * With a GPU, treat any error as the GPU's: open the decoder again without it
 * and go on. Some only turn out not to work at the first picture. */
#ifndef CB_DECODER_H
#define CB_DECODER_H

#include <libavcodec/avcodec.h>
#include <stdbool.h>

/* *gpu: whether to try one, and then whether it is in use. NULL on failure. */
AVCodecContext *cb_decoder_open(const AVCodecParameters *par, AVRational time_base, int threads,
                                bool *gpu);
/* Copies a picture out of the GPU, as `format` (AV_PIX_FMT_NONE: whatever it
 * has), with its time and colours. `to` must be blank. */
int cb_decoder_fetch(AVFrame *to, const AVFrame *from, enum AVPixelFormat format);

/* The recording needs the graphics card's part for video for itself: for the next minutes, better decode on the processor.
 * It does not matter to cb_decoder_open, only to those who ask. True if that is news. */
bool cb_decoder_spare(void);
bool cb_decoder_spared(void);

/* For tests: the GPU fails after so many pictures; 0: never. */
extern int cb_decoder_break_after;

#endif
