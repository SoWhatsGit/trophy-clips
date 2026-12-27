/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef CB_MUX_H
#define CB_MUX_H

#include "core/ring.h"

#include <libavcodec/avcodec.h>

typedef struct {
    const AVCodecContext *enc;
    const char *title;
} cb_mux_stream;

/* Writes a snapshot to `path` without re-encoding. The file only appears
 * under its final name once complete. */
int cb_mux_write(const char *path, const char *container, const cb_mux_stream *streams,
                 int n_streams, const cb_snapshot *snap);

#endif
