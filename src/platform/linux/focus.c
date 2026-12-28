/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Which window is in front. Wayland does not say. KWin runs small scripts that
 * can; elsewhere the X server knows about its own windows, which most games
 * have, also in a Wayland session. */
#include "core/os.h"
#include "platform/linux/internal.h"
#include "platform/linux/sdbus.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xcb/randr.h>
#include <xcb/xcb.h>

#define KWIN "org.kde.KWin"
#define SCRIPTING "org.kde.kwin.Scripting"
#define PATIENCE_US 300000 /* the clip waits for this */

/* The active window if it is on our monitor, or else the topmost one there. */
static const char script[] =
    "(function () {\n"
    "    var screen = workspace.screenOrder[0], all = workspace.stackingOrder, w = null;\n"
    "    for (var s of workspace.screens)\n"
    "        if (s.name == '%s')\n"
    "            screen = s;\n"
    "    function good(w) {\n"
    "        return w && (w.normalWindow || w.dialog || w.fullScreen) && !w.minimized &&\n"
    "            w.output == screen && String(w.resourceClass).indexOf('trophy-clips') != 0 &&\n"
    "            (w.onAllDesktops || w.desktops.indexOf(workspace.currentDesktop) >= 0);\n"
    "    }\n"
    "    if (good(workspace.activeWindow))\n"
    "        w = workspace.activeWindow;\n"
    "    for (var i = all.length - 1; !w && i >= 0; i--)\n"
    "        if (good(all[i]))\n"
    "            w = all[i];\n"
    /* A game without a border; one of any other window makes this smaller. */
    "    function fills(w) {\n"
    "        var a = w.clientGeometry, b = w.output.geometry;\n"
    "        return w.fullScreen || (a.x <= b.x && a.y <= b.y && a.x + a.width >= b.x + b.width &&\n"
    "            a.y + a.height >= b.y + b.height);\n"
    "    }\n"
    "    callDBus('%s', '/trophy', 'trophy.Focus', 'Window', w ? String(w.pid) : '',\n"
    "        w ? String(w.resourceClass) : '', w ? String(w.caption) : '',\n"
    "        w ? String(fills(w)) : '');\n"
    "})();\n";

typedef struct
{
    bool done, full;
    char pid[16], class[CB_APP_NAME], title[256];
} answer;

static int on_message(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    answer *a = ud;
    const char *pid, *class, *title, *full;
    if (!sd_bus_message_is_method_call(m, "trophy.Focus", "Window"))
        return 0;
    if (sd_bus_message_read(m, "ssss", &pid, &class, &title, &full) >= 0)
    {
        snprintf(a->pid, sizeof a->pid, "%s", pid);
        snprintf(a->class, sizeof a->class, "%s", class);
        snprintf(a->title, sizeof a->title, "%s", title);
        a->full = !strcmp(full, "true");
        a->done = true;
    }
    sd_bus_reply_method_return(m, "");
    return 1;
}

static int write_script(char *path, size_t n, const char *monitor, const char *me)
{
    const char *dir = getenv("XDG_RUNTIME_DIR");
    /* It ends up between quotes. */
    if (strspn(monitor, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.") !=
        strlen(monitor))
        monitor = "";
    snprintf(path, n, "%s/trophy-clips-XXXXXX", dir ? dir : "/tmp");
    int fd = mkstemp(path);
    FILE *f = fd >= 0 ? fdopen(fd, "w") : NULL;
    if (!f)
    {
        if (fd >= 0)
            close(fd);
        return -errno;
    }
    fprintf(f, script, monitor, me);
    return fclose(f) ? -EIO : 0;
}

static int ask_kwin(sd_bus *bus, const char *monitor, answer *a)
{
    static int count;
    char file[512] = "", name[64], object[64];
    const char *me;
    sd_bus_message *reply = NULL;
    int id = -1, r, there = 0;
    int64_t end = cb_now_ns() + PATIENCE_US * 1000LL;

    sd_bus_set_method_call_timeout(bus, PATIENCE_US);
    /* Asking KWin itself would start it where it is installed but not in use. */
    r = sd_bus_call_method(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                           "org.freedesktop.DBus", "NameHasOwner", NULL, &reply, "s", KWIN);
    if (r < 0 || (r = sd_bus_message_read(reply, "b", &there)) < 0 || !there)
    {
        sd_bus_message_unref(reply);
        return r < 0 ? r : -ENOENT;
    }
    reply = sd_bus_message_unref(reply);

    if ((r = sd_bus_get_unique_name(bus, &me)) < 0 ||
        (r = sd_bus_add_filter(bus, NULL, on_message, a)) < 0 ||
        (r = write_script(file, sizeof file, monitor, me)) < 0)
        goto out;
    snprintf(name, sizeof name, "trophy-clips-%d-%d", (int)getpid(), ++count);
    r = sd_bus_call_method(bus, KWIN, "/Scripting", SCRIPTING, "loadScript", NULL, &reply, "ss",
                           file, name);
    if (r < 0 || (r = sd_bus_message_read(reply, "i", &id)) < 0 || id < 0)
        goto out;
    snprintf(object, sizeof object, "/Scripting/Script%d", id);
    r = sd_bus_call_method(bus, KWIN, object, "org.kde.kwin.Script", "run", NULL, NULL, "");
    while (r >= 0 && !a->done)
    {
        int64_t left = (end - cb_now_ns()) / 1000;
        if ((r = sd_bus_process(bus, NULL)) == 0)
            r = left > 0 ? sd_bus_wait(bus, (uint64_t)left) : -ETIMEDOUT;
    }
    sd_bus_call_method(bus, KWIN, "/Scripting", SCRIPTING, "unloadScript", NULL, NULL, "s", name);
out:
    if (*file)
        unlink(file);
    sd_bus_message_unref(reply);
    return a->done ? 0 : r < 0 ? r
                               : -EIO;
}

static const char *base(const char *path)
{
    for (const char *p = path; *p; p++)
        if ((*p == '/' || *p == '\\') && p[1])
            path = p + 1;
    return path;
}

/* The program's file, or for one that runs in Wine the game's .exe. */
static void program(const char *pid, char *out, size_t n)
{
    char path[64], text[4096];
    snprintf(path, sizeof path, "/proc/%s/exe", pid);
    ssize_t k = readlink(path, text, sizeof text - 1);
    text[k > 0 ? k : 0] = 0;
    char *gone = strstr(text, " (deleted)"); /* updated while running */
    if (gone)
        *gone = 0;
    snprintf(out, n, "%.*s", (int)n - 1, base(text));
    if (*out && strncasecmp(out, "wine", 4))
        return;
    snprintf(path, sizeof path, "/proc/%s/cmdline", pid);
    FILE *f = fopen(path, "rb");
    size_t got = f ? fread(text, 1, sizeof text - 1, f) : 0;
    if (f)
        fclose(f);
    text[got] = 0;
    for (char *arg = text; arg < text + got; arg += strlen(arg) + 1)
    {
        size_t len = strlen(arg);
        if (len > 4 && !strcasecmp(arg + len - 4, ".exe"))
        {
            snprintf(out, n, "%.*s", (int)n - 1, base(arg));
            return;
        }
    }
}

static xcb_atom_t atom(xcb_connection_t *c, const char *name)
{
    xcb_intern_atom_reply_t *r =
        xcb_intern_atom_reply(c, xcb_intern_atom(c, 1, (uint16_t)strlen(name), name), NULL);
    xcb_atom_t a = r ? r->atom : 0;
    free(r);
    return a;
}

/* Bytes read into out, which gets a 0 after them. */
static int property(xcb_connection_t *c, xcb_window_t w, const char *name, void *out, size_t n)
{
    xcb_get_property_reply_t *r = xcb_get_property_reply(
        c, xcb_get_property(c, 0, w, atom(c, name), XCB_GET_PROPERTY_TYPE_ANY, 0, (uint32_t)n / 4),
        NULL);
    size_t k = r ? (size_t)xcb_get_property_value_length(r) : 0;
    if (k >= n)
        k = n - 1;
    if (k)
        memcpy(out, xcb_get_property_value(r), k);
    ((char *)out)[k] = 0;
    free(r);
    return (int)k;
}

/* Whether the window is on the monitor we record; *full if it covers that. */
static bool on_monitor(xcb_connection_t *c, xcb_window_t root, xcb_window_t w, const char *want,
                       bool *full)
{
    xcb_get_geometry_reply_t *g = xcb_get_geometry_reply(c, xcb_get_geometry(c, w), NULL);
    xcb_translate_coordinates_reply_t *t =
        xcb_translate_coordinates_reply(c, xcb_translate_coordinates(c, w, root, 0, 0), NULL);
    xcb_randr_get_monitors_reply_t *m =
        xcb_randr_get_monitors_reply(c, xcb_randr_get_monitors(c, root, 1), NULL);
    bool there = g && t, known = false;
    *full = false;
    if (there && m)
    {
        int x = t->dst_x, y = t->dst_y, cx = x + g->width / 2, cy = y + g->height / 2;
        bool named = false;
        for (int pass = 0; pass < 2 && !known; pass++)
        { /* by name, or else the primary one */
            xcb_randr_monitor_info_iterator_t i = xcb_randr_get_monitors_monitors_iterator(m);
            for (; i.rem && !known; xcb_randr_monitor_info_next(&i))
            {
                const xcb_randr_monitor_info_t *o = i.data;
                xcb_get_atom_name_reply_t *a =
                    xcb_get_atom_name_reply(c, xcb_get_atom_name(c, o->name), NULL);
                named = a && *want && strlen(want) == a->name_len &&
                        !memcmp(want, xcb_get_atom_name_name(a), a->name_len);
                free(a);
                if (!(pass ? o->primary || m->nMonitors == 1 : named))
                    continue;
                known = true;
                there = cx >= o->x && cy >= o->y && cx < o->x + o->width && cy < o->y + o->height;
                *full = x <= o->x && y <= o->y && x + g->width >= o->x + o->width &&
                        y + g->height >= o->y + o->height;
            }
        }
    }
    free(g);
    free(t);
    free(m);
    return there;
}

/* False if the window is not what we look for. */
static bool read_window(xcb_connection_t *c, xcb_window_t root, xcb_window_t w,
                        const char *monitor, answer *a)
{
    uint32_t pid[2] = { 0 }, states[33] = { 0 };
    char class[256] = "";
    memset(a, 0, sizeof *a);
    if (!on_monitor(c, root, w, monitor, &a->full))
        return false;
    xcb_atom_t full = atom(c, "_NET_WM_STATE_FULLSCREEN"), hidden = atom(c, "_NET_WM_STATE_HIDDEN");
    int n = property(c, w, "_NET_WM_STATE", states, sizeof states) / 4;
    for (int i = 0; i < n; i++)
    {
        if (hidden && states[i] == hidden)
            return false;
        a->full |= full && states[i] == full;
    }
    int k = property(c, w, "WM_CLASS", class, sizeof class);
    size_t first = strlen(class) + 1; /* the instance, then the class */
    snprintf(a->class, sizeof a->class, "%.*s", (int)sizeof a->class - 1,
             (int)first < k ? class + first : class);
    if (!property(c, w, "_NET_WM_NAME", a->title, sizeof a->title))
        property(c, w, "WM_NAME", a->title, sizeof a->title);
    property(c, w, "_NET_WM_PID", pid, sizeof pid);
    snprintf(a->pid, sizeof a->pid, "%u", pid[0]);
    /* The desktop itself is a window without a class on some. */
    return *a->class && strncasecmp(a->class, "trophy-clips", 12);
}

static int ask_x(const char *monitor, answer *a)
{
    xcb_connection_t *c = xcb_connect(NULL, NULL);
    uint32_t active[2] = { 0 }, all[257] = { 0 };
    bool found = false;
    if (!xcb_connection_has_error(c))
    {
        xcb_window_t root = xcb_setup_roots_iterator(xcb_get_setup(c)).data->root;
        /* None is active while a window of Wayland's own is in front. */
        if (property(c, root, "_NET_ACTIVE_WINDOW", active, sizeof active) >= 4 && active[0])
        {
            found = read_window(c, root, active[0], monitor, a);
            int n = found ? 0 : property(c, root, "_NET_CLIENT_LIST_STACKING", all, sizeof all) / 4;
            while (!found && n-- > 0)
                found = read_window(c, root, all[n], monitor, a);
        }
    }
    xcb_disconnect(c);
    return found ? 0 : -ENOENT;
}

bool cb_desktop_focus(const cb_config *cfg, const cb_pool *games, cb_focus *f)
{
    sd_bus *bus = NULL;
    answer a = { 0 };
    int64_t t = cb_now_ns();
    int r = sd_bus_open_user(&bus);
    if (r >= 0)
        r = ask_kwin(bus, cfg->monitor, &a);
    sd_bus_flush_close_unref(bus);
    if (r < 0)
    {
        LOGD("KWin does not tell which window is in front: %s", strerror(-r));
        memset(&a, 0, sizeof a);
        if (ask_x(cfg->monitor, &a) < 0)
            return false;
    }
    char exe[CB_APP_NAME] = "";
    if (atoi(a.pid) > 0)
        program(a.pid, exe, sizeof exe);
    const char *names[] = { exe, a.class, a.title };
    cb_focus_set(f, games, names, 3, a.title, a.full);
    LOGD("in front: '%s', a window of %s (%s), %s; game '%s' (%.0f ms)", a.title, exe, a.class,
         a.full ? "filling the screen" : "not filling the screen", f->game,
         (cb_now_ns() - t) / 1e6);
    return true;
}
