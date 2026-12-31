/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The kernel tells how long the parts of a graphics card worked for each file that a program has open there, in
 * /proc/PID/fdinfo: AMD's and Intel's older driver do (Documentation/gpu/drm-usage-stats.rst), NVIDIA's does not. */
#include "core/os.h"
#include "core/usage.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MOST 512

typedef struct
{
    int pid;
    char client[32], part[96];
    long long ns;
} sum;

struct cb_usage_os
{
    char proc[256];
    sum was[MOST], now[MOST];
    int n_was;
    int64_t at;
};

cb_usage_os *cb_usage_os_new(const char *proc)
{
    cb_usage_os *o = calloc(1, sizeof *o);
    if (o)
        snprintf(o->proc, sizeof o->proc, "%s", proc ? proc : "/proc");
    return o;
}

void cb_usage_os_free(cb_usage_os *o)
{
    free(o);
}

static bool same(const sum *a, const sum *b)
{
    return !strcmp(a->client, b->client) && !strcmp(a->part, b->part);
}

static int read_one(cb_usage_os *o, int n, int pid, const char *path)
{
    char line[256], card[32] = "?", client[32] = "", name[32];
    struct
    {
        char name[32];
        long long ns, capacity;
    } part[8] = { 0 };
    long long v;
    int parts = 0;
    FILE *f = fopen(path, "re");
    while (f && fgets(line, sizeof line, f))
    {
        int k = 0;
        bool capacity = sscanf(line, "drm-engine-capacity-%31[^:]: %lld", name, &v) == 2;
        if (sscanf(line, "drm-pdev: %31s", card) == 1 || sscanf(line, "drm-client-id: %31s", client) == 1)
            continue;
        if (!capacity && sscanf(line, "drm-engine-%31[^:]: %lld ns", name, &v) != 2)
            continue;
        if (strncmp(name, "enc", 3) && strncmp(name, "dec", 3) && strcmp(name, "video"))
            continue;
        while (k < parts && strcmp(part[k].name, name))
            k++;
        if (k == 8)
            continue;
        parts += k == parts;
        strcpy(part[k].name, name);
        *(capacity ? &part[k].capacity : &part[k].ns) = v;
    }
    if (f)
        fclose(f);
    for (int i = 0; i < parts && n < MOST; i++)
    {
        sum s = { .pid = pid, .ns = part[i].ns / (part[i].capacity > 1 ? part[i].capacity : 1) };
        int k = 0;
        strcpy(s.client, client);
        snprintf(s.part, sizeof s.part, "%.31s %.31s", card, part[i].name);
        while (k < n && !same(&o->now[k], &s)) /* a file may be open twice */
            k++;
        if (k == n)
            o->now[n++] = s;
    }
    return n;
}

static int read_all(cb_usage_os *o)
{
    int n = 0;
    DIR *d = opendir(o->proc);
    for (struct dirent *p; d && (p = readdir(d));)
    {
        char dir[400], path[700], to[32];
        const int pid = atoi(p->d_name);
        if (pid <= 0)
            continue;
        snprintf(dir, sizeof dir, "%s/%d/fd", o->proc, pid);
        DIR *fds = opendir(dir); /* only those of this user */
        for (struct dirent *f; fds && (f = readdir(fds));)
        {
            snprintf(path, sizeof path, "%s/%s", dir, f->d_name);
            ssize_t k = readlink(path, to, sizeof to);
            if (k < 9 || memcmp(to, "/dev/dri/", 9))
                continue;
            snprintf(path, sizeof path, "%s/%d/fdinfo/%s", o->proc, pid, f->d_name);
            n = read_one(o, n, pid, path);
        }
        if (fds)
            closedir(fds);
    }
    if (d)
        closedir(d);
    return n;
}

int cb_usage_os_read(cb_usage_os *o, cb_usage_entry *out, int most)
{
    const int64_t at = cb_now_ns();
    const int n = read_all(o);
    int k = 0;
    for (int i = 0; i < n && o->at; i++)
        for (int j = 0; j < o->n_was; j++)
        {
            const sum *s = &o->now[i];
            const long long more = s->ns - o->was[j].ns;
            if (!same(s, &o->was[j]) || more <= 0)
                continue;
            int e = 0;
            while (e < k && (out[e].pid != s->pid || strcmp(out[e].part, s->part)))
                e++;
            if (e == most)
                continue;
            if (e == k)
            {
                out[k] = (cb_usage_entry){ .pid = s->pid };
                strcpy(out[k++].part, s->part);
            }
            out[e].percent += 100. * (double)more / (double)(at - o->at);
        }
    memcpy(o->was, o->now, sizeof o->was);
    o->n_was = n;
    o->at = at;
    return k;
}

/* The kernel's name for it ends after 15 characters, the program's file has all of it. But that is Wine's for games. */
void cb_usage_os_name(cb_usage_os *o, int pid, char *name, int n)
{
    char path[400], file[1024], comm[32] = "?";
    snprintf(path, sizeof path, "%s/%d/comm", o->proc, pid);
    FILE *f = fopen(path, "re");
    if (f && fgets(comm, sizeof comm, f))
        comm[strcspn(comm, "\n")] = 0;
    if (f)
        fclose(f);
    snprintf(path, sizeof path, "%s/%d/exe", o->proc, pid);
    ssize_t k = readlink(path, file, sizeof file - 1);
    file[k > 0 ? k : 0] = 0;
    const char *base = strrchr(file, '/');
    snprintf(name, (size_t)n, "%s", base && strlen(comm) == 15 && !strncmp(base + 1, comm, 15) ? base + 1 : comm);
}
