/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/hotkey.h"
#include "core/os.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Qt's name, xkb's name */
static const char *const named[][2] = {
    { "Space", "space" },
    { "Print", "Print" },
    { "Pause", "Pause" },
    { "Ins", "Insert" },
    { "Del", "Delete" },
    { "Home", "Home" },
    { "End", "End" },
    { "PgUp", "Prior" },
    { "PgDown", "Next" },
    { "ScrollLock", "Scroll_Lock" },
};
static const struct
{
    char c;
    const char *xkb;
} signs[] = {
    { '`', "grave" },
    { '-', "minus" },
    { '=', "equal" },
    { '[', "bracketleft" },
    { ']', "bracketright" },
    { '\\', "backslash" },
    { ';', "semicolon" },
    { '\'', "apostrophe" },
    { ',', "comma" },
    { '.', "period" },
    { '/', "slash" },
    { '~', "asciitilde" },
};
#define COUNT(a) (sizeof(a) / sizeof *(a))

static int function_key(const char *s)
{
    char *end;
    if (toupper((unsigned char)*s) != 'F' || !isdigit((unsigned char)s[1]))
        return 0;
    long n = strtol(s + 1, &end, 10);
    return !*end && n >= 1 && n <= 24 ? (int)n : 0;
}

static const char *sign(char c)
{
    for (size_t i = 0; i < COUNT(signs); i++)
        if (signs[i].c == c)
            return signs[i].xkb;
    return NULL;
}

int cb_hotkey_parse(cb_hotkey *h, const char *text, char *err, size_t errn)
{
    static const struct
    {
        const char *name;
        unsigned mod;
    } mods[] = {
        { "Ctrl+", CB_MOD_CTRL },
        { "Alt+", CB_MOD_ALT },
        { "Shift+", CB_MOD_SHIFT },
        { "Meta+", CB_MOD_META },
        { "Win+", CB_MOD_META },
        { "Super+", CB_MOD_META },
    };
    const char *s = text;
    memset(h, 0, sizeof *h);
    if (!*s)
        return 0;
    for (size_t i = 0; i < COUNT(mods);)
    {
        size_t n = strlen(mods[i].name);
        if (!strncasecmp(s, mods[i].name, n))
        {
            h->mods |= mods[i].mod;
            s += n;
            i = 0;
        }
        else
        {
            i++;
        }
    }
    int f = function_key(s);
    if (f)
        snprintf(h->key, sizeof h->key, "F%d", f);
    else if (s[0] && !s[1] && (isalnum((unsigned char)*s) || sign(*s)))
        h->key[0] = (char)toupper((unsigned char)*s);
    for (size_t i = 0; i < COUNT(named) && !*h->key; i++)
        if (!strcasecmp(s, named[i][0]))
            strcpy(h->key, named[i][0]);
    if (!*h->key)
    {
        snprintf(err, errn, "'%s' is not a shortcut such as Alt+F10 or Ctrl+Shift+F9", text);
        return -1;
    }
    /* A plain letter would be taken away from every other program. */
    if (!h->key[1] && !(h->mods & ~(unsigned)CB_MOD_SHIFT))
    {
        snprintf(err, errn, "the shortcut '%s' needs Ctrl, Alt or Meta", text);
        return -1;
    }
    return 1;
}

void cb_hotkey_xdg(const cb_hotkey *h, char *out, size_t n)
{
    char letter[2] = { (char)tolower((unsigned char)h->key[0]), 0 };
    const char *key = h->key;
    if (!h->key[1])
        key = sign(h->key[0]) ? sign(h->key[0]) : letter;
    for (size_t i = 0; i < COUNT(named); i++)
        if (!strcmp(h->key, named[i][0]))
            key = named[i][1];
    snprintf(out, n, "%s%s%s%s%s", h->mods & CB_MOD_CTRL ? "CTRL+" : "",
             h->mods & CB_MOD_ALT ? "ALT+" : "", h->mods & CB_MOD_SHIFT ? "SHIFT+" : "",
             h->mods & CB_MOD_META ? "LOGO+" : "", key);
}
