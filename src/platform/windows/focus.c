/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Which window is in front on the primary monitor. */
#include "core/os.h"
#include "platform/windows/internal.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dwmapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct
{
    HMONITOR monitor;
    HWND found;
} search;

/* Windows of the store's apps belong to a host; the app has one inside. */
static BOOL CALLBACK inner(HWND w, LPARAM lp)
{
    DWORD *pid = (DWORD *)lp, own = 0;
    GetWindowThreadProcessId(w, &own);
    if (!own || own == *pid)
        return TRUE;
    *pid = own;
    return FALSE;
}

static DWORD owner(HWND w)
{
    WCHAR class[64] = L"";
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    GetClassNameW(w, class, 64);
    if (!wcscmp(class, L"ApplicationFrameWindow"))
        EnumChildWindows(w, inner, (LPARAM)&pid);
    return pid;
}

static bool good(HWND w, HMONITOR monitor)
{
    char exe[CB_APP_NAME], name[CB_APP_NAME];
    WCHAR class[64] = L"";
    DWORD hidden = 0;
    if (!IsWindowVisible(w) || IsIconic(w) || !GetWindowTextLengthW(w) ||
        (GetWindowLongPtrW(w, GWL_EXSTYLE) & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) ||
        MonitorFromWindow(w, MONITOR_DEFAULTTONULL) != monitor)
        return false;
    /* On another virtual desktop, or a suspended app */
    if (SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &hidden, sizeof hidden)) && hidden)
        return false;
    GetClassNameW(w, class, 64);
    if (!wcscmp(class, L"Progman") || !wcscmp(class, L"WorkerW")) /* the desktop */
        return false;
    /* Our own window is in front whenever its button saves the clip. */
    return !cb_win_app_names(owner(w), exe, name) || strncasecmp(exe, "trophy-clips", 12);
}

static BOOL CALLBACK look(HWND w, LPARAM lp) /* from the top down */
{
    search *s = (search *)lp;
    if (!good(w, s->monitor))
        return TRUE;
    s->found = w;
    return FALSE;
}

void cb_capture_focus(cb_capture *c, const cb_config *cfg, const cb_pool *games, cb_focus *f)
{
    search s = { MonitorFromPoint((POINT){ 0, 0 }, MONITOR_DEFAULTTOPRIMARY), NULL };
    MONITORINFO m = { .cbSize = sizeof m };
    char exe[CB_APP_NAME], name[CB_APP_NAME];
    WCHAR wide[256] = L"";
    char title[768];
    RECT r;
    memset(f, 0, sizeof *f);
    HWND front = GetForegroundWindow();
    if (front && good(front, s.monitor))
        s.found = front;
    else
        EnumWindows(look, (LPARAM)&s);
    if (!s.found)
        return;
    cb_win_app_names(owner(s.found), exe, name);
    GetWindowTextW(s.found, wide, 256);
    if (!WideCharToMultiByte(CP_UTF8, 0, wide, -1, title, sizeof title, NULL, NULL))
        title[0] = 0;
    /* A maximised window stops at the taskbar, or reaches past every edge if
     * that hides itself, but it has a caption. */
    bool full = GetWindowRect(s.found, &r) && GetMonitorInfoW(s.monitor, &m) &&
                r.left <= m.rcMonitor.left && r.top <= m.rcMonitor.top &&
                r.right >= m.rcMonitor.right && r.bottom >= m.rcMonitor.bottom &&
                (GetWindowLongPtrW(s.found, GWL_STYLE) & WS_CAPTION) != WS_CAPTION;
    const char *names[] = { exe, name };
    cb_focus_set(f, games, names, 2, title, full);
    LOGD("in front: '%s', a window of %s, %s; game '%s'", title, exe,
         full ? "filling the screen" : "not filling the screen", f->game);
}

/* ---- the last game ---- */

#define LOOK_NS CB_NS
#define AGAIN 10 /* looks at the same window: its title may change */

struct cb_focus_watch
{
    const cb_config *cfg;
    cb_thread thread;
    cb_mutex lock;
    cb_cond wake;
    bool stop;
    cb_focus game;
    int64_t seen;
};

static void *watch(void *arg)
{
    cb_focus_watch *w = arg;
    HWND before = NULL;
    int looks = 0;
    cb_focus f = { 0 }, told = { 0 };
    cb_lock(&w->lock);
    while (!w->stop)
    {
        cb_wait_until(&w->wake, &w->lock, cb_now_ns() + LOOK_NS);
        if (w->stop)
            break;
        cb_unlock(&w->lock);
        HWND front = GetForegroundWindow();
        if (front != before || ++looks >= AGAIN)
        {
            char why[768];
            cb_pool games = { 0 };
            cb_pool_load(&games, CB_GAME_POOL, why, sizeof why);
            cb_capture_focus(NULL, w->cfg, &games, &f);
            cb_pool_free(&games);
            cb_focus_tell(&told, &f);
            before = front;
            looks = 0;
        }
        cb_lock(&w->lock);
        if (*f.game)
        {
            w->game = f;
            w->seen = cb_now_ns();
        }
    }
    cb_unlock(&w->lock);
    return NULL;
}

cb_focus_watch *cb_focus_watch_start(const cb_config *cfg)
{
    cb_focus_watch *w = calloc(1, sizeof *w);
    if (!w)
        return NULL;
    w->cfg = cfg;
    cb_mutex_init(&w->lock);
    cb_cond_init(&w->wake);
    if (cb_thread_start(&w->thread, watch, w, "focus"))
    {
        cb_cond_destroy(&w->wake);
        cb_mutex_destroy(&w->lock);
        free(w);
        return NULL;
    }
    return w;
}

void cb_focus_watch_stop(cb_focus_watch **pw)
{
    cb_focus_watch *w = *pw;
    if (!w)
        return;
    cb_lock(&w->lock);
    w->stop = true;
    cb_signal(&w->wake);
    cb_unlock(&w->lock);
    cb_thread_join(w->thread);
    cb_cond_destroy(&w->wake);
    cb_mutex_destroy(&w->lock);
    free(w);
    *pw = NULL;
}

bool cb_focus_watch_last(cb_focus_watch *w, cb_focus *f, int64_t *ago)
{
    cb_lock(&w->lock);
    *f = w->game;
    *ago = cb_now_ns() - w->seen;
    cb_unlock(&w->lock);
    return *f->game;
}
