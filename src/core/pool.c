/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/pool.h"
#include "core/os.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FAIL(...) return snprintf(err, errn, __VA_ARGS__), -1

bool cb_pool_name_ok(const char *s)
{
    size_t n = strlen(s);
    if (!n || n >= sizeof((cb_pool *)0)->name)
        return false;
    for (; *s; s++)
        if (!isalnum((unsigned char)*s) && *s != '-' && *s != '_')
            return false;
    return true;
}

static void pool_path(char *out, size_t n, const char *name, bool create)
{
    char dir[512];
    cb_config_dir(dir, sizeof dir);
    snprintf(out, n, "%s/pools", dir);
    if (create)
        cb_mkdir_p(out);
    snprintf(out, n, "%s/pools/%s", dir, name);
}

void cb_pool_free(cb_pool *p)
{
    free(p->apps);
    memset(p, 0, sizeof *p);
}

static int find(const cb_pool *p, const char *app)
{
    for (int i = 0; i < p->n; i++)
        if (!strcasecmp(p->apps[i], app))
            return i;
    return -1;
}

bool cb_pool_has(const cb_pool *p, const char *app)
{
    return app && *app && find(p, app) >= 0;
}

int cb_pool_add(cb_pool *p, const char *app, char *err, size_t errn)
{
    char name[CB_APP_NAME];
    while (isspace((unsigned char)*app))
        app++;
    size_t n = strlen(app);
    while (n && isspace((unsigned char)app[n - 1]))
        n--;
    if (!n || n >= sizeof name || *app == '#' || memchr(app, '\n', n))
        FAIL("not a usable application name: '%s'", app);
    memcpy(name, app, n);
    name[n] = 0;
    if (find(p, name) >= 0)
        return 0;
    if (p->n == CB_POOL_MAX)
        FAIL("a pool holds at most %d applications", CB_POOL_MAX);
    void *apps = realloc(p->apps, (size_t)(p->n + 1) * sizeof *p->apps);
    if (!apps)
        FAIL("out of memory");
    p->apps = apps;
    memcpy(p->apps[p->n++], name, sizeof name);
    return 1;
}

int cb_pool_remove(cb_pool *p, const char *app)
{
    int i = find(p, app);
    if (i < 0)
        return 0;
    memmove(p->apps + i, p->apps + i + 1, (size_t)(--p->n - i) * sizeof *p->apps);
    return 1;
}

int cb_pool_load(cb_pool *p, const char *name, char *err, size_t errn)
{
    char path[640], line[512];
    cb_pool_free(p);
    if (!cb_pool_name_ok(name))
        FAIL("pool names are 1 to %zu letters, digits, - or _: '%s'", sizeof p->name - 1, name);
    strcpy(p->name, name);
    pool_path(path, sizeof path, name, false);
    FILE *f = fopen(path, "r");
    if (!f)
    {
        if (errno == ENOENT)
            return 0;
        FAIL("%s: %s", path, strerror(errno));
    }
    int r = 0;
    while (r >= 0 && fgets(line, sizeof line, f))
    {
        char *s = line + strspn(line, " \t\r\n");
        s[strcspn(s, "\r\n")] = 0;
        if (*s && *s != '#')
            r = cb_pool_add(p, s, err, errn);
    }
    fclose(f);
    return r < 0 ? -1 : 0;
}

int cb_pool_save(const cb_pool *p, char *err, size_t errn)
{
    char path[640], tmp[660];
    pool_path(path, sizeof path, p->name, true);
    snprintf(tmp, sizeof tmp, "%s.new", path);
    FILE *f = fopen(tmp, "w");
    if (!f)
        FAIL("%s: %s", tmp, strerror(errno));
    for (int i = 0; i < p->n; i++)
        fprintf(f, "%s\n", p->apps[i]);
    int bad = ferror(f);
    if (fclose(f) || bad || cb_replace_file(tmp, path))
    {
        remove(tmp);
        FAIL("could not write %s", path);
    }
    return 0;
}

const char *cb_app_identity(const char *app, const char *bin, const char *node)
{
    /* The binary is steadiest: application names are often an audio library's
     * ("SDL Application"). But every Windows game under Wine or Proton shares
     * Wine's binary, and there the application name is the game's .exe. */
    if (bin && *bin && strncasecmp(bin, "wine", 4))
        return bin;
    if (app && *app)
        return app;
    return node && *node ? node : bin ? bin
                                      : "";
}
