/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Global shortcuts through xdg-desktop-portal. The desktop owns them: it shows
 * the user what we ask for, and they may pick other keys. */
#include "core/hotkey.h"
#include "core/os.h"
#include "platform/linux/sdbus.h"
#include "platform/shortcut.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <unistd.h>

#define DEST "org.freedesktop.portal.Desktop"
#define PATH "/org/freedesktop/portal/desktop"
#define KEYS "org.freedesktop.portal.GlobalShortcuts"
#define ID "save-clip"

struct cb_shortcut
{
    cb_thread thread;
    int stop_fd;
    char wanted[64], trigger[64];
    /* thread only */
    sd_bus *bus;
    int counter;
    bool done;
    uint32_t code;
    char session[256];

    cb_mutex lock;
    char keys[128]; /* as the desktop describes them */
};

static void set_keys(cb_shortcut *s, const char *keys)
{
    cb_lock(&s->lock);
    snprintf(s->keys, sizeof s->keys, "%s", keys);
    s->keys[strcspn(s->keys, "\n")] = 0;
    cb_unlock(&s->lock);
}

/* a(sa{sv}) */
static int read_shortcuts(cb_shortcut *s, sd_bus_message *m)
{
    int r = sd_bus_message_enter_container(m, 'a', "(sa{sv})");
    while (r > 0 && (r = sd_bus_message_enter_container(m, 'r', "sa{sv}")) > 0)
    {
        const char *id, *key, *sig, *text;
        if ((r = sd_bus_message_read(m, "s", &id)) < 0)
            return r;
        bool ours = !strcmp(id, ID);
        r = sd_bus_message_enter_container(m, 'a', "{sv}");
        while (r > 0 && (r = sd_bus_message_enter_container(m, 'e', "sv")) > 0)
        {
            if ((r = sd_bus_message_read(m, "s", &key)) < 0 ||
                (r = sd_bus_message_peek_type(m, NULL, &sig)) < 0)
                return r;
            if (ours && !strcmp(key, "trigger_description") && !strcmp(sig, "s"))
            {
                if ((r = sd_bus_message_read(m, "v", "s", &text)) < 0)
                    return r;
                set_keys(s, text);
            }
            else if ((r = sd_bus_message_skip(m, "v")) < 0)
            {
                return r;
            }
            r = sd_bus_message_exit_container(m);
        }
        if (r < 0 || (r = sd_bus_message_exit_container(m)) < 0)
            return r;
        r = sd_bus_message_exit_container(m);
    }
    return r < 0 ? r : sd_bus_message_exit_container(m);
}

static int on_response(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    cb_shortcut *s = ud;
    int r = sd_bus_message_read(m, "u", &s->code);
    if (r >= 0)
        r = sd_bus_message_enter_container(m, 'a', "{sv}");
    while (r > 0 && (r = sd_bus_message_enter_container(m, 'e', "sv")) > 0)
    {
        const char *key, *sig, *text;
        if ((r = sd_bus_message_read(m, "s", &key)) < 0 ||
            (r = sd_bus_message_peek_type(m, NULL, &sig)) < 0 ||
            (r = sd_bus_message_enter_container(m, 'v', sig)) < 0)
            break;
        if (!strcmp(key, "session_handle") && (!strcmp(sig, "s") || !strcmp(sig, "o")))
        {
            if ((r = sd_bus_message_read(m, sig, &text)) >= 0)
                snprintf(s->session, sizeof s->session, "%s", text);
        }
        else if (!strcmp(key, "shortcuts") && !strcmp(sig, "a(sa{sv})"))
        {
            r = read_shortcuts(s, m);
        }
        else
        {
            r = sd_bus_message_skip(m, sig);
        }
        if (r < 0 || (r = sd_bus_message_exit_container(m)) < 0)
            break;
        r = sd_bus_message_exit_container(m);
    }
    if (r < 0)
        s->code = 3;
    s->done = true;
    return 0;
}

static int on_activated(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    cb_shortcut *s = ud;
    const char *session, *id;
    if (sd_bus_message_read(m, "os", &session, &id) >= 0 && !strcmp(session, s->session) &&
        !strcmp(id, ID))
        cb_events_save();
    return 0;
}

static int on_changed(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    cb_shortcut *s = ud;
    const char *session;
    if (sd_bus_message_read(m, "o", &session) >= 0 && !strcmp(session, s->session))
    {
        set_keys(s, "");
        read_shortcuts(s, m);
    }
    return 0;
}

/* Handles messages until *until, or for good. 0, or negative to give up. */
static int pump(cb_shortcut *s, const bool *until)
{
    while (!until || !*until)
    {
        int r = sd_bus_process(s->bus, NULL);
        if (r < 0)
            return r;
        if (r)
            continue;
        uint64_t due;
        int ms = -1, events = sd_bus_get_events(s->bus);
        if (sd_bus_get_timeout(s->bus, &due) >= 0 && due != UINT64_MAX)
        {
            int64_t left = (int64_t)due - cb_now_ns() / 1000;
            ms = left <= 0 ? 0 : (int)(left / 1000 + 1);
        }
        struct pollfd p[] = { { sd_bus_get_fd(s->bus), (short)events, 0 },
                              { s->stop_fd, POLLIN, 0 } };
        if (poll(p, 2, ms) < 0 && errno != EINTR)
            return -errno;
        if (p[1].revents)
            return -ECANCELED;
    }
    return 0;
}

static int new_token(cb_shortcut *s, char *token, size_t n, sd_bus_slot **slot)
{
    const char *me;
    char sender[128], path[300];
    int r = sd_bus_get_unique_name(s->bus, &me);
    if (r < 0)
        return r;
    snprintf(sender, sizeof sender, "%s", me + 1);
    for (char *c = sender; *c; c++)
        if (*c == '.')
            *c = '_';
    snprintf(token, n, "trophy%d", ++s->counter);
    snprintf(path, sizeof path, PATH "/request/%s/%s", sender, token);
    s->done = false;
    return sd_bus_match_signal(s->bus, slot, DEST, path, "org.freedesktop.portal.Request",
                               "Response", on_response, s);
}

static int bind_keys(cb_shortcut *s, sd_bus_error *e)
{
    char tok[32];
    int r;
#define TRY(x) \
    do \
    { \
        if ((r = (x)) < 0) \
            return r; \
    } while (0)
    TRY(sd_bus_open_user(&s->bus));
    /* Tells the desktop our name, if our .desktop file is installed. Without,
     * it goes by the program that started us. */
    r = sd_bus_call_method(s->bus, DEST, PATH, "org.freedesktop.host.portal.Registry", "Register",
                           NULL, NULL, "sa{sv}", "trophy-clips", 0);
    if (r < 0)
        LOGD("shortcut: not known to the desktop as an application");

    TRY(sd_bus_match_signal(s->bus, NULL, DEST, PATH, KEYS, "Activated", on_activated, s));
    TRY(sd_bus_match_signal(s->bus, NULL, DEST, PATH, KEYS, "ShortcutsChanged", on_changed, s));
    TRY(new_token(s, tok, sizeof tok, NULL));
    TRY(sd_bus_call_method(s->bus, DEST, PATH, KEYS, "CreateSession", e, NULL, "a{sv}", 2,
                           "handle_token", "s", tok, "session_handle_token", "s", "trophy"));
    TRY(pump(s, &s->done));
    if (s->code || !*s->session)
        return -EPROTO;
    TRY(new_token(s, tok, sizeof tok, NULL));
    TRY(sd_bus_call_method(s->bus, DEST, PATH, KEYS, "BindShortcuts", e, NULL,
                           "oa(sa{sv})sa{sv}", s->session, 1, ID, 2, "description", "s",
                           "Save a clip", "preferred_trigger", "s", s->trigger, "", 1,
                           "handle_token", "s", tok));
    TRY(pump(s, &s->done));
#undef TRY
    return s->code ? -EPERM : 0;
}

static void *shortcut_thread(void *arg)
{
    cb_shortcut *s = arg;
    sd_bus_error e = SD_BUS_ERROR_NULL;
    char keys[128];
    int r = bind_keys(s, &e);
    if (r == -EPERM)
        LOGW("no shortcut: the desktop's question about it was not confirmed");
    else if (r < 0 && r != -ECANCELED)
        LOGW("this desktop cannot give programs shortcuts (%s); bind a key to `trophy-clips save` "
             "in its settings",
             e.message ? e.message : strerror(-r));
    if (!r)
    {
        cb_shortcut_keys(s, keys, sizeof keys);
        if (*keys)
            LOGI("press %s to save a clip", keys);
        else
            LOGW("%s is taken or was not confirmed; choose keys for Trophy in your desktop's "
                 "shortcut settings",
                 s->wanted);
        r = pump(s, NULL);
        if (r != -ECANCELED)
            LOGW("the shortcut stopped working: %s", strerror(-r));
    }
    set_keys(s, "");
    sd_bus_error_free(&e);
    if (s->bus && *s->session)
        sd_bus_call_method(s->bus, DEST, s->session, "org.freedesktop.portal.Session", "Close",
                           NULL, NULL, "");
    sd_bus_flush_close_unref(s->bus);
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
    snprintf(s->wanted, sizeof s->wanted, "%s", keys);
    cb_hotkey_xdg(&h, s->trigger, sizeof s->trigger);
    cb_mutex_init(&s->lock);
    s->stop_fd = eventfd(0, EFD_CLOEXEC);
    if (s->stop_fd < 0 || cb_thread_start(&s->thread, shortcut_thread, s, "shortcut"))
    {
        if (s->stop_fd >= 0)
            close(s->stop_fd);
        cb_mutex_destroy(&s->lock);
        free(s);
        return NULL;
    }
    return s;
}

void cb_shortcut_stop(cb_shortcut **ps)
{
    cb_shortcut *s = *ps;
    if (!s)
        return;
    eventfd_write(s->stop_fd, 1);
    cb_thread_join(s->thread);
    close(s->stop_fd);
    cb_mutex_destroy(&s->lock);
    free(s);
    *ps = NULL;
}

void cb_shortcut_keys(cb_shortcut *s, char *out, size_t n)
{
    *out = 0;
    if (!s)
        return;
    cb_lock(&s->lock);
    snprintf(out, n, "%s", s->keys);
    cb_unlock(&s->lock);
}
