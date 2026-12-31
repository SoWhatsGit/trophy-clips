/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Who uses the part of the graphics card that encodes and decodes video. There is one for all programs, so another recorder or
 * a stream may leave too little of it for us, and a game may notice. */
#ifndef CB_USAGE_H
#define CB_USAGE_H

#include <stdbool.h>

typedef struct
{
    char name[64];
    double percent; /* of the time that passed; together they can be more than 100, as what waits for its turn may count */
} cb_video_user;

typedef struct cb_usage cb_usage;

cb_usage *cb_usage_new(const char *proc); /* NULL: the real one; for tests on Linux */
void cb_usage_free(cb_usage **u);
/* Since the call before, of the card that this program uses for video, those with the most first. 0 if nobody can tell, as the
 * first time, if this program uses none, or with a driver that does not say. Looks at the list of programs, never into them. */
int cb_usage_look(cb_usage *u, cb_video_user *out, int most, double *all);

/* What to call it if it is known to record or stream the screen, or NULL. Steam and NVIDIA's app do more than that, but nothing
 * else that uses this part of the card much. */
const char *cb_usage_recorder(const char *program);

/* ---- for each system ---- */

typedef struct
{
    int pid;
    char part[96]; /* which card, and which part of it */
    double percent;
} cb_usage_entry;

typedef struct cb_usage_os cb_usage_os;
cb_usage_os *cb_usage_os_new(const char *proc);
void cb_usage_os_free(cb_usage_os *o);
/* One for each program and part, or 0 if there is nothing to compare with yet. */
int cb_usage_os_read(cb_usage_os *o, cb_usage_entry *out, int most);
void cb_usage_os_name(cb_usage_os *o, int pid, char *name, int n);

#endif
