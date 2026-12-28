/* SPDX-License-Identifier: GPL-3.0-or-later */
/* How bright white is on the screen. Where a monitor cannot be told to be darker, KDE's
 * brightness setting darkens the picture instead, and that is what the graphics driver has.
 * A clip should not depend on how somebody's screen is set. */
#ifndef CB_WHITE_H
#define CB_WHITE_H

typedef struct cb_white cb_white;

/* monitor: such as DP-1. NULL if the desktop does not tell, which means it is not known to
 * darken anything. */
cb_white *cb_white_open(const char *monitor);
void cb_white_free(cb_white **w);
/* Takes in what the desktop has said since; does not wait. */
void cb_white_look(cb_white *w);
/* What to multiply the picture's colours with, 1 or more. w may be NULL. */
float cb_white_gain(const cb_white *w);
/* In cd/m2; 0: not known. Only means something on a screen in HDR. */
float cb_white_level(const cb_white *w);

/* The same from the numbers alone, for tests. */
float cb_white_gain_of(double max, double reference);

#endif
