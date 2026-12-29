/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Which GPU to record with on Linux, when there are several. */
#ifndef CB_GPU_H
#define CB_GPU_H

#define CB_MAX_GPUS 8

/* Fills in the render nodes under `drm` (/sys/class/drm), best first: graphics
 * cards before what is built into the processor, then by their memory. Returns
 * how many there are. N is the number in /dev/dri/renderDN. */
int cb_gpu_order(const char *drm, int nodes[CB_MAX_GPUS]);
/* Bytes of its own memory, or 0: only AMD's driver says. */
long long cb_gpu_memory(const char *drm, int node);

#endif
