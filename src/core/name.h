/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What a clip's file is called: "{title} {date}_{time}". */
#ifndef CB_NAME_H
#define CB_NAME_H

#include "core/pool.h"

#include <stdint.h>
#include <time.h>

/* The game that was on the screen when a clip was saved. Both are empty if it
 * was something else: nobody wants a clip called after their browser. */
typedef struct
{
    char app[CB_APP_NAME]; /* its program, without .exe */
    /* Its name, from the window's title: many games share a program, such as
     * hl2.exe, and would share a folder. */
    char game[CB_APP_NAME];
} cb_focus;

/* 0, or -1 with the reason. */
int cb_name_check(const char *pattern, char *err, size_t errn);
/* Whether the pattern asks for the game. */
bool cb_name_wants_focus(const char *pattern);
/* The file name without its extension: never empty, and fit for any system. */
void cb_name_expand(const char *pattern, const struct tm *t, const cb_focus *f, char *out, size_t n);
/* Makes one name for a file or folder out of any text, in at most n - 1 bytes.
 * Empty if nothing is left. */
void cb_name_clean(const char *text, char *out, size_t n);
/* Whether a program is known to be something else than a game: a browser, a chat, a player. With or without .exe. */
bool cb_name_no_game(const char *program);
/* Whether it is known to be a game. Both go by data/programs.txt. */
bool cb_name_game(const char *program);
/* names: what the program in front is called, best first; title: its window's,
 * or empty. It is a game if one of the names is in the pool or known as a game, or if it fills the
 * screen and is not known to be something else. */
void cb_focus_set(cb_focus *f, const cb_pool *games, const char *const *names, int n,
                  const char *title, bool fullscreen);
/* Who tabs out right before saving still wants the game's name. If f is no game, takes the
 * last one, left `ago` ns ago, unless that is too long or not in a clip of so many seconds. */
bool cb_focus_linger(cb_focus *f, const cb_focus *last, int64_t ago, int seconds);
/* Writes into the diary that another game is in front than in `told`, or none any more. */
void cb_focus_tell(cb_focus *told, const cb_focus *f);

#endif
