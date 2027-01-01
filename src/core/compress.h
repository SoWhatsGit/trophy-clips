/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Re-encodes a snapshot, in memory, to take far less space for about the same
 * picture. This is where the time goes that recording cannot afford. */
#ifndef CB_COMPRESS_H
#define CB_COMPRESS_H

#include "core/mux.h"

#include <stdatomic.h>

typedef struct
{
    const char *codec;   /* av1 | hevc | h264 */
    const char *quality; /* high | balanced | small: how much work, not how large; the names are from when it was */
    const char *effort;  /* fast | normal | slow */
    int passes;          /* see save_passes in config.h */
    int64_t max_bytes;   /* 0: no limit */
} cb_compress_opts;

/* What the clip would weigh if it were saved as it is. */
int64_t cb_snapshot_size(const cb_snapshot *s);

/* Replaces snap's packets, and the streams' encoders, with smaller versions.
 * If max_bytes is not 0, uses the best quality that fits. The
 * resolution and frame rate always stay, so a limit that even the worst quality
 * cannot meet is exceeded, by as little as possible. The new contexts in streams[] belong to the caller
 * (free them with avcodec_free_context). `progress` is updated from 0 to 100.
 * On failure nothing is changed and err says why. */
int cb_compress(cb_snapshot *snap, cb_mux_stream *streams, int n_streams,
                const cb_compress_opts *o, atomic_int *progress, char *err, size_t errn);

/* For tests: how often it compressed all of a clip so far. */
extern int cb_compress_tries;

#endif
