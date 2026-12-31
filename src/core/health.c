/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/health.h"
#include "core/diary.h"
#include "core/os.h"
#include "core/usage.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LOOK_NS (2 * CB_NS)
#define GB 1e9
/* Compressing takes a few GB of its own, at 4K more. What is beyond that has no reason. */
#define UNEXPLAINED (8 * GB)

struct cb_health
{
    cb_recorder *rec;
    const char *dir;
    cb_thread thread;
    cb_mutex lock;
    cb_cond wake;
    bool stop;
    char other[64]; /* also records */
};

#define RECORDS 3. /* percent: more than showing a video in its window takes */

/* Who uses the graphics card's part for video. It takes two looks, LOOK_NS apart. */
typedef struct
{
    cb_usage *usage;
    bool halfway;
    int64_t looked, told; /* when */
    int64_t strained;     /* as of the last look */
} video_part;

static void look_at_video(cb_health *h, video_part *v)
{
    const int64_t now = cb_now_ns(), strained = cb_recorder_strained(h->rec);
    cb_video_user u[6];
    double all;
    if (!v->usage)
        return;
    if (!v->halfway)
    {
        if (v->looked && now - v->looked < (strained != v->strained ? 20 : 120) * CB_NS) /* a look takes 56 ms of a core on a busy desktop */
            return;
        cb_usage_look(v->usage, u, 6, &all);
        v->halfway = true;
        return;
    }
    const int n = cb_usage_look(v->usage, u, 6, &all);
    const bool behind = strained != v->strained;
    char line[600] = "", other[sizeof h->other] = "";
    int k = 0;
    v->halfway = false;
    v->looked = now;
    v->strained = strained;
    if (!n)
        return; /* nobody can tell */
    for (int i = 0; i < n; i++)
    {
        const char *recorder = u[i].percent > RECORDS ? cb_usage_recorder(u[i].name) : NULL;
        if (recorder && !*other)
            snprintf(other, sizeof other, "%s", recorder);
        k += snprintf(line + k, sizeof line - (size_t)k, "%s%s %.0f%%", i ? ", " : "", u[i].name, u[i].percent);
    }
    cb_lock(&h->lock);
    const bool news = strcmp(h->other, other) != 0;
    strcpy(h->other, other);
    cb_unlock(&h->lock);
    if (news && *other)
        LOGN("%s records or streams as well", other);
    else if (news)
        LOGN("no other program records or streams any more");
    if (behind || news || !v->told || now - v->told > 600 * CB_NS)
    { /* more than 100% if they wait for each other */
        LOGN("the graphics card's part for video: %.0f%% asked of it%s: %s", all, behind ? ", and the encoder was behind" : "", line);
        v->told = now;
    }
}

typedef struct
{
    int64_t at;
    cb_load load;
    cb_status s;
} look;

static void write_down(cb_health *h, const look *now, const look *then)
{
    const cb_load *l = &now->load;
    double secs = (double)(now->at - then->at) / 1e9, all = l->cpu_all - then->load.cpu_all;
    int slowest = cb_recorder_slowest(h->rec);
    int64_t disk = cb_disk_free(h->dir);
    LOGN("memory: Trophy has %.1f GB, %.1f of it swapped out (%.1f recorded, %.1f in %d clips being saved or waiting); "
         "%.1f of %.1f GB free, swap %.1f of %.1f GB free",
         (double)(l->mine + l->mine_swapped) / GB, (double)l->mine_swapped / GB, (double)now->s.ring.bytes / GB,
         (double)now->s.saving_bytes / GB, now->s.saving,
         (double)l->free / GB, (double)l->total / GB, (double)l->swap_free / GB, (double)l->swap_total / GB);
    if (secs < 1)
        return;
    LOGN("work: %.1f frames a second, %.1f of them new, %lld left out so far, the slowest took %d ms; processor: Trophy %.2f threads, all programs %.0f%%; "
         "%.1f GB free for clips",
         (double)(now->s.frames - then->s.frames) / secs,
         (double)(now->s.frames - now->s.repeated - then->s.frames + then->s.repeated) / secs, (long long)now->s.dropped, slowest,
         (l->cpu_mine - then->load.cpu_mine) / secs, all > 0 ? 100 * (l->cpu_busy - then->load.cpu_busy) / all : 0.,
         (double)disk / GB);
}

static void *watch(void *arg)
{
    cb_health *h = arg;
    look then = { .at = cb_now_ns() };
    double unexplained = UNEXPLAINED;
    int64_t frames = 0, moved = cb_now_ns(); /* when there were new ones */
    bool still = false;
    bool scarce = false, first = true, disk_low = false;
    video_part video = { .usage = cb_usage_new(NULL) };
    if (!video.usage)
        LOGN("this system does not tell who uses the graphics card's part for video");
    cb_load_now(&then.load);
    cb_lock(&h->lock);
    while (!h->stop)
    {
        cb_wait_until(&h->wake, &h->lock, cb_now_ns() + LOOK_NS);
        if (h->stop)
            break;
        cb_unlock(&h->lock);

        look now = { .at = cb_now_ns() };
        cb_load_now(&now.load);
        cb_recorder_status(h->rec, &now.s);
        const cb_load *l = &now.load;
        double mine = (double)(l->mine + l->mine_swapped), before = (double)(then.load.mine + then.load.mine_swapped);
        double beyond = mine - (double)now.s.ring.bytes - (double)now.s.saving_bytes;
        int64_t passed = now.at - then.at;
        bool tell = first ? passed > 20 * CB_NS : passed > (now.s.saving ? 60 : 600) * CB_NS;
        /* Growth is told right away: there may not be time for another line. */
        tell |= mine > before * 1.25 + GB;
        if (beyond > unexplained)
        {
            LOGW("Trophy has %.1f GB of memory that its recordings do not explain", beyond / GB);
            unexplained = beyond * 1.5;
            tell = true;
        }
        if (l->total && !scarce && (double)l->free < (double)l->total * .07)
        {
            LOGW("the computer is running out of memory: %.1f of %.1f GB free, Trophy has %.1f GB", (double)l->free / GB,
                 (double)l->total / GB, mine / GB);
            scarce = tell = true;
        }
        else if ((double)l->free > (double)l->total * .15)
        {
            scarce = false;
        }
        /* Even of a screen that stands still there are 20 a second. */
        if (now.s.frames != frames || !now.s.encoder)
        {
            if (still)
                LOGW("recording goes on after standing still for %.0f s", (double)(now.at - moved) / 1e9);
            still = false;
            frames = now.s.frames;
            moved = now.at;
        }
        else if (!still && now.at - moved > 5 * CB_NS)
        {
            LOGW("recording stands still: no frame was encoded for %.0f s; the graphics driver may hang", (double)(now.at - moved) / 1e9);
            still = tell = true;
        }
        if (tell)
        {
            int64_t disk = cb_disk_free(h->dir);
            if (disk >= 0 && disk < 2 * GB && !disk_low)
                LOGW("only %.1f GB free where clips go", (double)disk / GB);
            disk_low = disk >= 0 && disk < 2 * GB;
            write_down(h, &now, &then);
            then = now;
            first = false;
        }
        if (now.s.encoder)
            look_at_video(h, &video);
        cb_diary_sync();
        cb_lock(&h->lock);
    }
    cb_unlock(&h->lock);
    cb_usage_free(&video.usage);
    return NULL;
}

void cb_health_other(cb_health *h, char *name, size_t n)
{
    *name = 0;
    if (!h)
        return;
    cb_lock(&h->lock);
    snprintf(name, n, "%s", h->other);
    cb_unlock(&h->lock);
}

cb_health *cb_health_start(cb_recorder *r, const char *dir)
{
    cb_health *h = calloc(1, sizeof *h);
    if (!h)
        return NULL;
    h->rec = r;
    h->dir = dir;
    cb_mutex_init(&h->lock);
    cb_cond_init(&h->wake);
    if (cb_thread_start(&h->thread, watch, h, "health"))
    {
        free(h);
        return NULL;
    }
    return h;
}

void cb_health_stop(cb_health **ph)
{
    cb_health *h = *ph;
    if (!h)
        return;
    cb_lock(&h->lock);
    h->stop = true;
    cb_signal(&h->wake);
    cb_unlock(&h->lock);
    cb_thread_join(h->thread);
    cb_mutex_destroy(&h->lock);
    cb_cond_destroy(&h->wake);
    free(h);
    *ph = NULL;
}
