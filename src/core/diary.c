/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/diary.h"
#include "core/os.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LARGEST (2 << 20) /* bytes; there are two files */
/* A broken driver may say the same thing with every frame. */
#define FLOOD 150 /* lines */
#define FLOOD_NS (10 * CB_NS)

static const char started[] = "Trophy " TROPHY_VERSION " starts recording", ended[] = "the recorder ended",
                  begins[] = "Trophy ", crash[] = "error: crashed: "; /* from cb_crash_log */

static struct
{
    cb_mutex lock;
    atomic_bool on;
    bool keep, dirty;
    char who[16];
    char path[600];
    intptr_t file; /* with `keep` */
    int64_t size;

    char last[1024];
    int again;
    int64_t since;
    int lines, left_out;
} d;

void cb_diary_path(char *out, size_t n, bool before)
{
    char dir[512];
    cb_state_dir(dir, sizeof dir);
    snprintf(out, n, "%s/%s", dir, before ? "diary-before.log" : "diary.log");
}

/* With the lock. */
static void put(int level, const char *text)
{
    static const char *const tag[] = { "error: ", "warning: ", "", "" };
    char line[1200], when[32];
    int ms = cb_stamp(when, sizeof when);
    int n = snprintf(line, sizeof line, "%s.%03d %s: %s%s", when, ms, d.who, tag[level], text);
    n = n >= (int)sizeof line - 1 ? (int)sizeof line - 2 : n;
    for (int i = 0; i < n; i++)
        if (line[i] == '\n' || line[i] == '\r')
            line[i] = ' ';
    line[n++] = '\n';
    if (d.keep && d.size > LARGEST)
    {
        char before[600];
        cb_diary_path(before, sizeof before, true);
        cb_append_close(d.file);
        cb_replace_file(d.path, before);
        d.file = cb_append_open(d.path);
        cb_crash_log(d.file, d.who);
        d.size = 0;
    }
    intptr_t f = d.keep ? d.file : cb_append_open(d.path);
    if (f < 0)
        return;
    cb_append(f, line, (size_t)n);
    d.size += n;
    d.dirty = true;
    if (!d.keep)
        cb_append_close(f);
}

void cb_diary_open(const char *who, bool recorder)
{
    char dir[512];
    cb_mutex_init(&d.lock);
    cb_state_dir(dir, sizeof dir);
    cb_mkdir_p(dir);
    snprintf(d.who, sizeof d.who, "%s", who);
    cb_diary_path(d.path, sizeof d.path, false);
    d.keep = recorder;
    d.last[0] = 0;
    d.again = d.lines = d.left_out = 0;
    d.size = cb_file_size(d.path);
    d.file = cb_append_open(d.path);
    cb_crash_log(d.file, d.who);
    d.on = true;
}

void cb_diary_rename(const char *who)
{
    if (!d.on)
        return;
    cb_lock(&d.lock);
    snprintf(d.who, sizeof d.who, "%s", who);
    if (d.keep)
    { /* now another one sees to the file's size, and may exchange it */
        d.keep = false;
        cb_crash_log(-1, "");
        cb_append_close(d.file);
        d.file = cb_append_open(d.path);
    }
    cb_crash_log(d.file, d.who);
    cb_unlock(&d.lock);
}

void cb_diary_close(void)
{
    if (!atomic_exchange(&d.on, false))
        return;
    cb_lock(&d.lock);
    cb_crash_log(-1, "");
    if (d.file >= 0)
        cb_append_close(d.file);
    d.file = -1;
    cb_unlock(&d.lock);
}

void cb_diary_write(int level, const char *text)
{
    char more[80];
    if (!d.on)
        return;
    cb_lock(&d.lock);
    int64_t now = cb_now_ns();
    if (!strcmp(text, d.last))
    {
        d.again++;
        goto out;
    }
    if (d.again)
    {
        snprintf(more, sizeof more, "(that %d more times)", d.again);
        put(CB_NOTE, more);
        d.again = 0;
    }
    if (now - d.since > FLOOD_NS)
    {
        if (d.left_out)
        {
            snprintf(more, sizeof more, "(%d lines left out)", d.left_out);
            put(CB_NOTE, more);
        }
        d.since = now;
        d.lines = d.left_out = 0;
    }
    snprintf(d.last, sizeof d.last, "%s", text);
    if (d.lines++ < FLOOD || level == CB_ERROR)
        put(level, text);
    else
        d.left_out++;
out:
    cb_unlock(&d.lock);
}

void cb_diary_sync(void)
{
    if (!d.on || !d.keep)
        return;
    cb_lock(&d.lock);
    bool dirty = d.dirty;
    intptr_t f = dirty ? cb_append_open(d.path) : -1; /* its own, as the other may be exchanged */
    d.dirty = false;
    cb_unlock(&d.lock);
    if (f < 0)
        return;
    cb_append_sync(f);
    cb_append_close(f);
}

/* ---- the time before ---- */

static char *tail(const char *path, long most)
{
    FILE *f = fopen(path, "rb");
    char *text = calloc(1, (size_t)most + 1);
    if (f && text && !fseek(f, 0, SEEK_END))
    {
        long size = ftell(f);
        fseek(f, size > most ? size - most : 0, SEEK_SET);
        text[fread(text, 1, (size_t)most, f)] = 0;
    }
    if (f)
        fclose(f);
    return text;
}

/* The last recording that began and did not end: when it was last heard of, and what of its
 * memory. False if the last one ended as wanted, or said that it crashed. */
static bool unfinished(char *text, char *when, size_t n, char *memory, size_t m)
{
    bool open = false;
    char *next;
    for (char *line = text; line; line = next)
    {
        if ((next = strchr(line, '\n')))
            *next++ = 0;
        char *what = strstr(line, " recorder: ");
        if (!what || what - line < 19)
            continue;
        what += 11;
        if (!strncmp(what, begins, strlen(begins)) && strstr(what, " starts recording"))
        {
            open = true;
            memory[0] = 0;
        }
        else if (!strncmp(what, ended, strlen(ended)) || !strncmp(what, crash, strlen(crash)))
            open = false;
        if (!strncmp(what, "memory: ", 8))
            snprintf(memory, m, "%s", what + 8);
        snprintf(when, n, "%.19s", line);
    }
    return open;
}

void cb_diary_begin(void)
{
    char when[32] = "", memory[400] = "", boot[32] = "", path[600], about[4096];
    if (!d.on)
        return;
    char *text = tail(d.path, 256 << 10);
    bool lost = text && unfinished(text, when, sizeof when, memory, sizeof memory);
    if (text && !*when)
    { /* a new file has just begun */
        free(text);
        cb_diary_path(path, sizeof path, true);
        text = tail(path, 256 << 10);
        lost = text && unfinished(text, when, sizeof when, memory, sizeof memory);
    }
    free(text);
    cb_boot_stamp(boot, sizeof boot);
    LOGN("%s", started);
    if (lost)
    { /* both are local times in the same order as time itself, but for an hour a year */
        LOGW(strcmp(boot, when) > 0 ? "the time before, the computer went off or started again while Trophy was running; last heard of at %s"
                                    : "the time before, Trophy ended without a word: by force, a crash, or with the computer; last heard of at %s",
             when);
        if (*memory)
            LOGN("its memory then: %s", memory);
    }
    cb_computer(about, sizeof about);
    char *rest = about, *line;
    while ((line = strtok_r(rest, "\n", &rest)))
        LOGN("%s", line);
}

void cb_diary_end(void)
{
    LOGN("%s", ended);
    cb_diary_sync();
}
