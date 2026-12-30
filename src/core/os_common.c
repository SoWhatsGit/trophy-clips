/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The parts of os.h that need no operating system. */
#include "core/diary.h"
#include "core/ipc.h"
#include "core/os.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

int cb_log_level = CB_INFO;

void cb_log(int level, const char *fmt, ...)
{
    static const char *tag[] = { "error: ", "warning: ", "", "", "debug: " };
    if (level > cb_log_level && level > CB_NOTE)
        return;
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (level <= CB_NOTE)
        cb_diary_write(level, line);
    if (level <= cb_log_level)
        fprintf(stderr, "%s%s\n", tag[level], line);
}

static void local(time_t at, struct tm *t)
{
#ifdef _WIN32
    localtime_s(t, &at);
#else
    localtime_r(&at, t);
#endif
}

void cb_local_time(struct tm *t)
{
    local(time(NULL), t);
}

int cb_stamp(char *out, size_t n)
{
    struct timespec ts;
    struct tm t;
    timespec_get(&ts, TIME_UTC);
    local(ts.tv_sec, &t);
    strftime(out, n, "%Y-%m-%d %H:%M:%S", &t);
    return (int)(ts.tv_nsec / 1000000);
}

int cb_saving_threads(int all, int small)
{
    const int usual = all < 5 ? 1 : all < 16 ? 2
                                             : all / 8,
              most = all / 4 < 8 ? all / 4 : 8;
    return small > usual && most > usual ? small < most ? small : most : usual;
}

const char *cb_strcasestr(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    for (; strlen(hay) >= n; hay++)
    {
        size_t i = 0;
        while (i < n && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i]))
            i++;
        if (i == n)
            return hay;
    }
    return NULL;
}

int cb_ipc_parse(char *text, size_t len, char *reply, size_t n)
{
    if (!len)
    {
#ifdef _WIN32
        snprintf(reply, n, "the recorder is starting");
#else
        snprintf(reply, n, "the recorder is starting; choose a screen if your desktop asks");
#endif
        return 1;
    }
    while (len && text[len - 1] == '\n')
        text[--len] = 0;
    char *rest = text + strcspn(text, " \n");
    snprintf(reply, n, "%s", *rest ? rest + 1 : "");
    return strncmp(text, "ok", 2) != 0;
}
