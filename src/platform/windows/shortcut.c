/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/shortcut.h"
#include "core/hotkey.h"
#include "core/os.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct cb_shortcut
{
    cb_thread thread;
    HANDLE ready;
    DWORD id;
    cb_hotkey keys;
    char text[64];
    bool works;
};

static UINT virtual_key(const char *k)
{
    static const struct
    {
        const char *name;
        UINT vk;
    } named[] = {
        { "Space", VK_SPACE },
        { "Print", VK_SNAPSHOT },
        { "Pause", VK_PAUSE },
        { "Ins", VK_INSERT },
        { "Del", VK_DELETE },
        { "Home", VK_HOME },
        { "End", VK_END },
        { "PgUp", VK_PRIOR },
        { "PgDown", VK_NEXT },
        { "ScrollLock", VK_SCROLL },
    };
    if (!k[1])
    {
        /* where the character is on this keyboard's layout */
        SHORT v = VkKeyScanW((WCHAR)k[0]);
        return v != -1 ? (UINT)(v & 0xff) : k[0] == '`' ? VK_OEM_3
                                                        : 0;
    }
    if (k[0] == 'F')
        return VK_F1 + (UINT)atoi(k + 1) - 1;
    for (size_t i = 0; i < sizeof named / sizeof *named; i++)
        if (!strcmp(k, named[i].name))
            return named[i].vk;
    return 0;
}

static void *shortcut_thread(void *arg)
{
    cb_shortcut *s = arg;
    MSG m;
    PeekMessageW(&m, NULL, WM_USER, WM_USER, PM_NOREMOVE); /* creates the queue */
    s->id = GetCurrentThreadId();
    UINT vk = virtual_key(s->keys.key), mods = MOD_NOREPEAT;
    mods |= s->keys.mods & CB_MOD_CTRL ? MOD_CONTROL : 0;
    mods |= s->keys.mods & CB_MOD_ALT ? MOD_ALT : 0;
    mods |= s->keys.mods & CB_MOD_SHIFT ? MOD_SHIFT : 0;
    mods |= s->keys.mods & CB_MOD_META ? MOD_WIN : 0;
    s->works = vk && RegisterHotKey(NULL, 1, mods, vk);
    if (s->works)
        LOGI("press %s to save a clip", s->text);
    else
        LOGW("the shortcut %s does not work here; another program may be using it", s->text);
    SetEvent(s->ready);
    while (GetMessageW(&m, NULL, 0, 0) > 0)
        if (m.message == WM_HOTKEY)
            cb_events_save();
    if (s->works)
        UnregisterHotKey(NULL, 1);
    return NULL;
}

cb_shortcut *cb_shortcut_start(const char *keys)
{
    char err[160];
    cb_hotkey h;
    int r = cb_hotkey_parse(&h, keys, err, sizeof err);
    if (r < 0)
        LOGW("%s", err);
    cb_shortcut *s = r > 0 ? calloc(1, sizeof *s) : NULL;
    if (!s)
        return NULL;
    s->keys = h;
    snprintf(s->text, sizeof s->text, "%s", keys);
    s->ready = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!s->ready || cb_thread_start(&s->thread, shortcut_thread, s, "shortcut"))
    {
        if (s->ready)
            CloseHandle(s->ready);
        free(s);
        return NULL;
    }
    WaitForSingleObject(s->ready, INFINITE);
    return s;
}

void cb_shortcut_stop(cb_shortcut **ps)
{
    cb_shortcut *s = *ps;
    if (!s)
        return;
    PostThreadMessageW(s->id, WM_QUIT, 0, 0);
    cb_thread_join(s->thread);
    CloseHandle(s->ready);
    free(s);
    *ps = NULL;
}

void cb_shortcut_keys(cb_shortcut *s, char *out, size_t n)
{
    snprintf(out, n, "%s", s && s->works ? s->text : "");
}
