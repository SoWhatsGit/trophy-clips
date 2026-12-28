/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Looks after the recorder while it runs, for the diary: memory, processor, drive, frames. Every
 * ten minutes, every minute while clips are being saved, and at once if the memory grows. */
#ifndef CB_HEALTH_H
#define CB_HEALTH_H

#include "core/recorder.h"

typedef struct cb_health cb_health;

cb_health *cb_health_start(cb_recorder *r, const char *dir); /* NULL: no diary of that then */
void cb_health_stop(cb_health **h);                          /* before the recorder is freed */

#endif
