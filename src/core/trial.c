/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/trial.h"
#include "core/os.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GAMES 40
#define MINUTES 3000      /* of one game in one way; more change nothing */
#define ENOUGH_MINUTES 10 /* in each way, before a game counts */
#define ENOUGH_STARTS 2   /* on as many occasions: one match is not like another */
#define UNFINISHED 3      /* starts that ended before it was known to work */
#define LARGEST (2L << 20)

typedef struct
{
    int n, starts, last_start;
    double fps[MINUTES];
} side;

typedef struct
{
    char name[128];
    int hz;
    side way[3]; /* see cb_trial_way */
} game;

typedef struct
{
    int starts, fresh, minutes[3], unfinished;
    char broken[200];
    int n_games;
    game *games;
} trial;

void cb_trial_path(char *out, size_t n)
{
    char dir[512];
    cb_state_dir(dir, sizeof dir);
    snprintf(out, n, "%s/nvidia-trial.txt", dir);
}

static void add(const char *path, const char *fmt, ...)
{
    FILE *f = fopen(path, "ab");
    if (!f)
        return;
    fseek(f, 0, SEEK_END);
    if (ftell(f) < LARGEST)
    {
        va_list ap;
        va_start(ap, fmt);
        vfprintf(f, fmt, ap);
        va_end(ap);
    }
    fclose(f);
}

static game *find(trial *t, const char *name, int hz)
{
    for (int i = 0; i < t->n_games; i++)
        if (!strcmp(t->games[i].name, name) && t->games[i].hz == hz)
            return &t->games[i];
    if (t->n_games == GAMES)
        return NULL;
    game *g = &t->games[t->n_games++];
    snprintf(g->name, sizeof g->name, "%s", name);
    g->hz = hz;
    return g;
}

/* False without a file. */
static bool read_all(const char *path, trial *t)
{
    char line[512];
    memset(t, 0, sizeof *t);
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    if (!(t->games = calloc(GAMES, sizeof *t->games)))
    {
        fclose(f);
        return false;
    }
    while (fgets(line, sizeof line, f))
    {
        int fresh, w, h, hz, at = 0;
        double fps, worst;
        line[strcspn(line, "\r\n")] = 0;
        if (!strcmp(line, "start new"))
            t->starts++, t->fresh++, t->unfinished++;
        else if (!strcmp(line, "start usual"))
            t->starts++;
        else if (!strcmp(line, "works"))
            t->unfinished = 0;
        else if (!strcmp(line, "stopped"))
            t->unfinished -= t->unfinished > 0;
        else if (!strcmp(line, "again"))
            t->unfinished = 0, t->broken[0] = 0;
        else if (!strncmp(line, "broken ", 7))
            snprintf(t->broken, sizeof t->broken, "%.*s", (int)sizeof t->broken - 1, line + 7);
        else if (sscanf(line, "minute %d %dx%d %d %lf %lf %n", &fresh, &w, &h, &hz, &fps, &worst, &at) == 6 &&
                 at && line[at] && fresh >= CB_WAY_CUDA && fresh <= CB_WAY_D3D11_DIRECT && fps > 0)
        {
            t->minutes[fresh]++;
            game *g = find(t, line + at, hz);
            side *s = g ? &g->way[fresh] : NULL;
            if (!s || s->n == MINUTES)
                continue;
            s->fps[s->n++] = fps;
            if (s->last_start != t->starts)
                s->starts++;
            s->last_start = t->starts;
        }
    }
    fclose(f);
    if (!*t->broken && t->unfinished >= UNFINISHED)
        snprintf(t->broken, sizeof t->broken, "the recorder ended early %d times in a row", t->unfinished);
    return true;
}

bool cb_trial_is_broken(const char *path, char *why, size_t n)
{
    trial t;
    read_all(path, &t);
    snprintf(why, n, "%s", t.broken);
    free(t.games);
    return *why;
}

void cb_trial_start(const char *path, bool fresh)
{
    add(path, "start %s\n", fresh ? "new" : "usual");
}

void cb_trial_stopped(const char *path)
{
    add(path, "stopped\n");
}

void cb_trial_again(const char *path)
{
    add(path, "again\n");
}

void cb_trial_works(const char *path)
{
    add(path, "works\n");
}

void cb_trial_broken(const char *path, const char *why)
{
    add(path, "broken %s\n", why);
}

void cb_trial_minute(const char *path, cb_trial_way way, const char *name, int w, int h, int hz, double fps, double worst)
{
    if (*name && !strpbrk(name, "\r\n"))
        add(path, "minute %d %dx%d %d %.1f %.1f %.120s\n", way, w, h, hz, fps, worst, name);
}

static int by_size(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static double middle(side *s)
{
    if (!s->n)
        return 0;
    qsort(s->fps, (size_t)s->n, sizeof *s->fps, by_size);
    return (s->fps[(s->n - 1) / 2] + s->fps[s->n / 2]) / 2;
}

void cb_trial_report(const char *path, char *out, size_t n)
{
    trial t;
    *out = 0;
    if (!read_all(path, &t) || !t.fresh)
    {
        free(t.games);
        return;
    }
    char list[4096] = "";
    size_t k = 0;
    double gain = 0, weight = 0;
    int counted = 0, limited = 0;
    /* What people measured through memory says nothing about frames that stay on the card. */
    const cb_trial_way way = t.minutes[CB_WAY_D3D11_DIRECT] || !t.minutes[CB_WAY_D3D11] ? CB_WAY_D3D11_DIRECT : CB_WAY_D3D11;
    for (int i = 0; i < t.n_games; i++)
    {
        game *g = &t.games[i];
        side *a = &g->way[CB_WAY_CUDA], *b = &g->way[way];
        double x = middle(a), y = middle(b);
        const char *note = "";
        if (a->n < ENOUGH_MINUTES || b->n < ENOUGH_MINUTES || a->starts < ENOUGH_STARTS || b->starts < ENOUGH_STARTS)
        {
            note = ", too little yet";
        }
        else if (g->hz > 1 && x > g->hz * .97 && y > g->hz * .97)
        {
            note = ", as many as the screen can show, so nothing to see";
            limited++;
        }
        else
        {
            double w = a->n < b->n ? a->n : b->n;
            gain += w * (y / x - 1);
            weight += w;
            counted++;
        }
        if (k < sizeof list)
            k += (size_t)snprintf(list + k, sizeof list - k, "  %s (%d Hz): CUDA %.0f fps in %d min, Direct3D 11 %.0f fps in %d min%s\n",
                                  g->name, g->hz, x, a->n, y, b->n, note);
    }
    char verdict[320];
    if (*t.broken)
        snprintf(verdict, sizeof verdict, "Direct3D 11 does not work here (%s). Trophy uses CUDA.", t.broken);
    else if (counted)
    {
        gain = gain / weight * 100;
        snprintf(verdict, sizeof verdict, "With Direct3D 11 games show %.1f%% %s frames (%d game%s)%s.",
                 gain < 0 ? -gain : gain, gain < 0 ? "fewer" : "more", counted, counted == 1 ? "" : "s",
                 gain < 3 && gain > -3 ? ", which may be chance" : "");
    }
    else if (limited)
        snprintf(verdict, sizeof verdict, "Nothing to see: the games reach what the screen can show either way.");
    else
        snprintf(verdict, sizeof verdict, "Too early to tell. It needs %d minutes of the same game in each way, on %d occasions each.",
                 ENOUGH_MINUTES, ENOUGH_STARTS);
    char before[80] = "";
    if (way == CB_WAY_D3D11_DIRECT && t.minutes[CB_WAY_D3D11])
        snprintf(before, sizeof before, " (and %d min through memory, not counted)", t.minutes[CB_WAY_D3D11]);
    snprintf(out, n, "NVIDIA without CUDA: %s\n%d starts, %d min in games with CUDA, %d min with Direct3D 11 and frames %s%s\n%s",
             verdict, t.starts, t.minutes[CB_WAY_CUDA], t.minutes[way], way == CB_WAY_D3D11 ? "going through memory" : "staying on the card", before, list);
    free(t.games);
}
