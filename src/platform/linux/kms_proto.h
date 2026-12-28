/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What the recorder and its privileged helper, trophy-clips-kms, say to each other
 * over a socket pair. Both come from the same build. */
#ifndef CB_KMS_PROTO_H
#define CB_KMS_PROTO_H

#include <stdint.h>

#define CB_KMS_SOCKET 3 /* the helper's end */
#define CB_KMS_LAYERS 8
#define CB_KMS_FDS (CB_KMS_LAYERS * 4)

typedef struct
{
    char monitor[32]; /* such as DP-1; empty: any */
} cb_kms_request;

typedef struct
{
    uint32_t w, h, fourcc, n_planes;
    uint64_t modifier;
    uint32_t pitch[4], offset[4];
    uint32_t fd[4];         /* index into the file descriptors sent along */
    double sx, sy, sw, sh;  /* the part of it that is shown */
    int32_t x, y, dw, dh;   /* and where on the screen */
    uint32_t rotation;      /* DRM_MODE_ROTATE_*, DRM_MODE_REFLECT_* */
    uint32_t cursor, order; /* drawn from the lowest order up */
    uint32_t coloured;      /* the graphics card changes its colours on the way to the screen */
} cb_kms_layer;

typedef struct
{
    int32_t error;    /* errno; EPERM: the helper lacks its permission; ENODATA: screen off */
    int32_t monitors; /* how many are on */
    char monitor[32], render_node[64];
    int32_t w, h;
    uint32_t n_layers, n_fds;
    cb_kms_layer layers[CB_KMS_LAYERS];
} cb_kms_reply;

#endif
