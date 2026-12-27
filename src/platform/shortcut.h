/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The system-wide keys that save a clip. */
#ifndef CB_SHORTCUT_H
#define CB_SHORTCUT_H

#include <stddef.h>

typedef struct cb_shortcut cb_shortcut;

/* keys as in core/hotkey.h; raises CB_EV_SAVE when they are pressed. Call
 * after cb_events_init. Works in the background, as the desktop may ask the
 * user first; problems are only logged. NULL if keys is empty. */
cb_shortcut *cb_shortcut_start(const char *keys);
void cb_shortcut_stop(cb_shortcut **s);
/* What to press at the moment; empty if there is nothing. s may be NULL. */
void cb_shortcut_keys(cb_shortcut *s, char *out, size_t n);

#endif
