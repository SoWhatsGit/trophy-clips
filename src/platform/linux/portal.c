/* SPDX-License-Identifier: GPL-3.0-or-later */
/* xdg-desktop-portal ScreenCast client. */
#include "core/os.h"
#include "platform/linux/internal.h"
#include "platform/linux/sdbus.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>


#define DEST "org.freedesktop.portal.Desktop"
#define PATH "/org/freedesktop/portal/desktop"
#define CAST "org.freedesktop.portal.ScreenCast"

enum
{
    SRC_MONITOR = 1
};
enum
{
    CURSOR_HIDDEN = 1,
    CURSOR_EMBEDDED = 2
};
enum
{
    PERSIST_UNTIL_REVOKED = 2
};

struct cb_portal
{
    sd_bus *bus;
    char *session;
    int counter;
    /* results of the last request */
    bool done;
    uint32_t code;
    uint32_t node;
    char token[256];
};

static void token_path(char *out, size_t n, bool create)
{
    char dir[512];
    cb_state_dir(dir, sizeof dir);
    if (create)
        cb_mkdir_p(dir);
    snprintf(out, n, "%s/screencast-token", dir);
}

static void token_load(char *out, size_t n)
{
    char path[600];
    out[0] = 0;
    token_path(path, sizeof path, false);
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    if (!fgets(out, (int)n, f))
        out[0] = 0;
    out[strcspn(out, "\n")] = 0;
    fclose(f);
}

static void token_store(const char *token)
{
    char path[600];
    token_path(path, sizeof path, true);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0 || write(fd, token, strlen(token)) < 0)
        LOGW("could not remember the chosen screen: %s", strerror(errno));
    if (fd >= 0)
        close(fd);
}

/* streams: a(ua{sv}); only the first node id matters */
static int read_streams(cb_portal *p, sd_bus_message *m)
{
    int r = sd_bus_message_enter_container(m, 'a', "(ua{sv})");
    while (r > 0 && (r = sd_bus_message_enter_container(m, 'r', "ua{sv}")) > 0)
    {
        uint32_t id;
        if ((r = sd_bus_message_read(m, "u", &id)) < 0)
            return r;
        if (p->node == PW_ID_ANY)
            p->node = id;
        if ((r = sd_bus_message_skip(m, "a{sv}")) < 0)
            return r;
        r = sd_bus_message_exit_container(m);
    }
    return r < 0 ? r : sd_bus_message_exit_container(m);
}

static int on_response(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    cb_portal *p = ud;
    int r = sd_bus_message_read(m, "u", &p->code);
    if (r >= 0)
        r = sd_bus_message_enter_container(m, 'a', "{sv}");
    while (r > 0 && (r = sd_bus_message_enter_container(m, 'e', "sv")) > 0)
    {
        const char *key, *sig, *s;
        if ((r = sd_bus_message_read(m, "s", &key)) < 0 ||
            (r = sd_bus_message_peek_type(m, NULL, &sig)) < 0 ||
            (r = sd_bus_message_enter_container(m, 'v', sig)) < 0)
            break;
        if (!strcmp(key, "session_handle") && !strcmp(sig, "s"))
        {
            r = sd_bus_message_read(m, "s", &s);
            free(p->session);
            p->session = r < 0 ? NULL : strdup(s);
        }
        else if (!strcmp(key, "restore_token") && !strcmp(sig, "s"))
        {
            r = sd_bus_message_read(m, "s", &s);
            if (r >= 0)
                snprintf(p->token, sizeof p->token, "%s", s);
        }
        else if (!strcmp(key, "streams") && !strcmp(sig, "a(ua{sv})"))
        {
            r = read_streams(p, m);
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
        p->code = 3;
    p->done = true;
    return 0;
}

/* Portal calls return at once and answer later through a signal on an object
 * whose path we can predict, so subscribe before calling. */
static int new_token(cb_portal *p, char *token, size_t n, sd_bus_slot **slot)
{
    const char *me;
    char sender[128], path[300];
    int r = sd_bus_get_unique_name(p->bus, &me);
    if (r < 0)
        return r;
    snprintf(sender, sizeof sender, "%s", me + 1);
    for (char *c = sender; *c; c++)
        if (*c == '.')
            *c = '_';
    snprintf(token, n, "trophy%d", ++p->counter);
    snprintf(path, sizeof path, PATH "/request/%s/%s", sender, token);
    p->done = false;
    return sd_bus_match_signal(p->bus, slot, DEST, path, "org.freedesktop.portal.Request",
                               "Response", on_response, p);
}

/* Sends m (consumed) and waits for the user or the desktop to answer. */
static int finish(cb_portal *p, sd_bus_message *m, sd_bus_slot *slot, const char *what,
                  char *err, size_t errn)
{
    sd_bus_error e = SD_BUS_ERROR_NULL;
    int r = sd_bus_call(p->bus, m, 0, &e, NULL);
    sd_bus_message_unref(m);
    if (r < 0)
    {
        snprintf(err, errn, "screen capture portal: %s: %s", what,
                 e.message ? e.message : strerror(-r));
    }
    else
    {
        while (!p->done)
        {
            if ((r = sd_bus_process(p->bus, NULL)) < 0)
                break;
            if (!r && (r = sd_bus_wait(p->bus, UINT64_MAX)) < 0 && r != -EINTR)
                break;
        }
        if (!p->done)
            snprintf(err, errn, "lost the connection to the desktop portal");
        else if (p->code == 1)
            snprintf(err, errn, "screen selection was cancelled");
        else if (p->code)
            snprintf(err, errn, "screen capture portal: %s failed", what);
        r = p->done && !p->code ? 0 : -1;
    }
    sd_bus_error_free(&e);
    sd_bus_slot_unref(slot);
    return r < 0 ? -1 : 0;
}

#define TRY(x) \
    do \
    { \
        if ((r = (x)) < 0) \
            goto dbus_fail; \
    } while (0)

cb_portal *cb_portal_open(bool cursor, int *fd, uint32_t *node, char *err, size_t errn)
{
    cb_portal *p = calloc(1, sizeof *p);
    sd_bus_message *m = NULL, *reply = NULL;
    sd_bus_slot *slot = NULL;
    sd_bus_error e = SD_BUS_ERROR_NULL;
    char tok[32], saved[256];
    int r;
    if (!p)
        return NULL;
    p->node = PW_ID_ANY;

    TRY(sd_bus_open_user(&p->bus));

    TRY(new_token(p, tok, sizeof tok, &slot));
    TRY(sd_bus_message_new_method_call(p->bus, &m, DEST, PATH, CAST, "CreateSession"));
    TRY(sd_bus_message_append(m, "a{sv}", 2, "handle_token", "s", tok,
                              "session_handle_token", "s", "trophy"));
    if (finish(p, m, slot, "CreateSession", err, errn))
        goto fail;
    if (!p->session)
    {
        snprintf(err, errn, "screen capture portal: no session");
        goto fail;
    }

    token_load(saved, sizeof saved);
    TRY(new_token(p, tok, sizeof tok, &slot));
    TRY(sd_bus_message_new_method_call(p->bus, &m, DEST, PATH, CAST, "SelectSources"));
    TRY(sd_bus_message_append(m, "o", p->session));
    TRY(sd_bus_message_open_container(m, 'a', "{sv}"));
    TRY(sd_bus_message_append(m, "{sv}", "handle_token", "s", tok));
    TRY(sd_bus_message_append(m, "{sv}", "types", "u", SRC_MONITOR));
    TRY(sd_bus_message_append(m, "{sv}", "multiple", "b", 0));
    TRY(sd_bus_message_append(m, "{sv}", "cursor_mode", "u",
                              cursor ? CURSOR_EMBEDDED : CURSOR_HIDDEN));
    TRY(sd_bus_message_append(m, "{sv}", "persist_mode", "u", PERSIST_UNTIL_REVOKED));
    if (saved[0])
        TRY(sd_bus_message_append(m, "{sv}", "restore_token", "s", saved));
    TRY(sd_bus_message_close_container(m));
    if (finish(p, m, slot, "SelectSources", err, errn))
        goto fail;

    TRY(new_token(p, tok, sizeof tok, &slot));
    TRY(sd_bus_message_new_method_call(p->bus, &m, DEST, PATH, CAST, "Start"));
    TRY(sd_bus_message_append(m, "osa{sv}", p->session, "", 1, "handle_token", "s", tok));
    if (finish(p, m, slot, "Start", err, errn))
        goto fail;
    if (p->token[0]) /* each token works once */
        token_store(p->token);
    if (p->node == PW_ID_ANY)
    {
        snprintf(err, errn, "screen capture portal: nothing was selected");
        goto fail;
    }

    r = sd_bus_call_method(p->bus, DEST, PATH, CAST, "OpenPipeWireRemote", &e, &reply,
                           "oa{sv}", p->session, 0);
    int remote = -1;
    if (r >= 0)
        r = sd_bus_message_read(reply, "h", &remote);
    if (r >= 0 && (*fd = fcntl(remote, F_DUPFD_CLOEXEC, 3)) < 0)
        r = -errno;
    sd_bus_message_unref(reply);
    if (r < 0)
        goto dbus_fail;
    *node = p->node;
    return p;

dbus_fail:
    snprintf(err, errn, "screen capture portal: %s", e.message ? e.message : strerror(-r));
fail:
    sd_bus_error_free(&e);
    cb_portal_close(&p);
    return NULL;
}

void cb_portal_close(cb_portal **pp)
{
    cb_portal *p = *pp;
    if (!p)
        return;
    if (p->session)
        sd_bus_call_method(p->bus, DEST, p->session, "org.freedesktop.portal.Session", "Close",
                           NULL, NULL, "");
    sd_bus_flush_close_unref(p->bus);
    free(p->session);
    free(p);
    *pp = NULL;
}
