/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Windows counts what programs use of the graphics card, for the Task Manager. */
#include "core/usage.h"

#include <windows.h>

#include <pdh.h>
#include <pdhmsg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tlhelp32.h>

struct cb_usage_os
{
    PDH_HQUERY query;
    PDH_HCOUNTER counter;
};

cb_usage_os *cb_usage_os_new(const char *proc)
{
    cb_usage_os *o = calloc(1, sizeof *o);
    if (!o)
        return NULL;
    if (PdhOpenQueryA(NULL, 0, &o->query))
    {
        free(o);
        return NULL;
    }
    if (PdhAddEnglishCounterA(o->query, "\\GPU Engine(*)\\Utilization Percentage", 0, &o->counter))
    { /* before Windows 10 1709, or with an old driver */
        PdhCloseQuery(o->query);
        free(o);
        return NULL;
    }
    return o;
}

void cb_usage_os_free(cb_usage_os *o)
{
    if (o)
        PdhCloseQuery(o->query);
    free(o);
}

int cb_usage_os_read(cb_usage_os *o, cb_usage_entry *out, int most)
{
    DWORD size = 0, count = 0;
    int k = 0;
    if (PdhCollectQueryData(o->query) ||
        PdhGetFormattedCounterArrayA(o->counter, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &size, &count, NULL) != (PDH_STATUS)PDH_MORE_DATA)
        return 0;
    PDH_FMT_COUNTERVALUE_ITEM_A *v = malloc(size);
    if (v && !PdhGetFormattedCounterArrayA(o->counter, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &size, &count, v))
        for (DWORD i = 0; i < count && k < most; i++)
        { /* pid_1234_luid_0x00000000_0x0000C3F2_phys_0_eng_5_engtype_VideoEncode */
            const char *luid = strstr(v[i].szName, "_luid_"), *type = strstr(v[i].szName, "_engtype_Video");
            int pid;
            if (!luid || !type || strstr(type, "Processing") || sscanf(v[i].szName, "pid_%d", &pid) != 1 ||
                (v[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA && v[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA))
                continue;
            out[k] = (cb_usage_entry){ .pid = pid, .percent = v[i].FmtValue.doubleValue };
            snprintf(out[k].part, sizeof out[k].part, "%s", luid + 6);
            k++;
        }
    free(v);
    return k;
}

void cb_usage_os_name(cb_usage_os *o, int pid, char *name, int n)
{
    HANDLE h = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32 p = { .dwSize = sizeof p };
    snprintf(name, (size_t)n, "?");
    if (h == INVALID_HANDLE_VALUE)
        return;
    for (BOOL ok = Process32First(h, &p); ok; ok = Process32Next(h, &p))
        if ((int)p.th32ProcessID == pid)
        {
            snprintf(name, (size_t)n, "%.*s", n - 1, p.szExeFile);
            char *dot = strrchr(name, '.');
            if (dot && !_stricmp(dot, ".exe"))
                *dot = 0;
            break;
        }
    CloseHandle(h);
}
