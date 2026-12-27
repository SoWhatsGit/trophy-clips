/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The parts of os.h that need no operating system. */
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
    static const char *tag[] = { "error: ", "warning: ", "", "debug: " };
    if (level > cb_log_level)
        return;
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    fprintf(stderr, "%s%s\n", tag[level], line);
}

void cb_timestamp(char *out, size_t n)
{
    time_t now = time(NULL);
    struct tm tm;
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    strftime(out, n, "%Y-%m-%d_%H-%M-%S", &tm);
}

const char *cb_strcasestr(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    for (; strlen(hay) >= n; hay++) {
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
    if (!len) {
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
