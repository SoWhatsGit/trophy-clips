/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What Trophy did, with times, for whoever has to find out later why something went
 * wrong. Most people who use Trophy cannot tell, so it notes by itself what one would ask
 * them. All its programs write to the same file, `diary.log`, over restarts, and
 * "Save report" sends it along. Everything from cb_log goes there down to CB_NOTE, which
 * is only for the diary. Never put into it what a window that is no game is called. */
#ifndef CB_DIARY_H
#define CB_DIARY_H

#include <stdbool.h>
#include <stddef.h>

/* From now on, in the name of `who`. The recorder keeps the file open and sees to its size. */
void cb_diary_open(const char *who, bool recorder);
void cb_diary_close(void);
/* The recorder has ended, but its program has not. */
void cb_diary_rename(const char *who);
/* The current file, and the one before it. */
void cb_diary_path(char *out, size_t n, bool before);

/* For the recorder: that it starts, what the computer is, and how the time before ended if
 * nobody said so. */
void cb_diary_begin(void);
/* That it ends as wanted. */
void cb_diary_end(void);
/* Onto the drive with it: what is only in the system's memory is lost in a blue screen. Takes
 * long on a busy drive. */
void cb_diary_sync(void);

/* From cb_log. */
void cb_diary_write(int level, const char *text);

#endif
