/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The keys that save a clip, written the way Qt does: "Alt+`", "Ctrl+Shift+F9". */
#ifndef CB_HOTKEY_H
#define CB_HOTKEY_H

#include <stddef.h>

enum
{
    CB_MOD_CTRL = 1,
    CB_MOD_ALT = 2,
    CB_MOD_SHIFT = 4,
    CB_MOD_META = 8
};

typedef struct
{
    unsigned mods;
    char key[16]; /* one ASCII character (letters in upper case), or a name such as F9 */
} cb_hotkey;

/* 1 if there are keys, 0 if text is empty (no shortcut), -1 with a message. */
int cb_hotkey_parse(cb_hotkey *h, const char *text, char *err, size_t errn);
/* As the freedesktop.org shortcuts specification wants it: "ALT+grave". */
void cb_hotkey_xdg(const cb_hotkey *h, char *out, size_t n);

#endif
