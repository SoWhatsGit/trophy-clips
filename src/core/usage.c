/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/usage.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define MOST 256
#define USERS 32
#define LEAST .5 /* percent: less is nobody */

struct cb_usage
{
    cb_usage_os *os;
    cb_usage_entry e[MOST];
};

cb_usage *cb_usage_new(const char *proc)
{
    cb_usage *u = calloc(1, sizeof *u);
    if (u && !(u->os = cb_usage_os_new(proc)))
    {
        free(u);
        u = NULL;
    }
    return u;
}

void cb_usage_free(cb_usage **u)
{
    if (!*u)
        return;
    cb_usage_os_free((*u)->os);
    free(*u);
    *u = NULL;
}

static int by_percent(const void *a, const void *b)
{
    const cb_video_user *x = a, *y = b;
    return (x->percent < y->percent) - (x->percent > y->percent);
}

int cb_usage_look(cb_usage *u, cb_video_user *out, int most, double *all)
{
    cb_video_user user[USERS] = { 0 };
    const char *part = NULL;
    double ours = LEAST;
    int n = cb_usage_os_read(u->os, u->e, MOST), k = 0;
    *all = 0;
    for (int i = 0; i < n; i++)
        if (u->e[i].pid == (int)getpid() && u->e[i].percent > ours)
        {
            part = u->e[i].part;
            ours = u->e[i].percent;
        }
    for (int i = 0; part && i < n; i++)
    {
        if (strcmp(u->e[i].part, part) || u->e[i].percent < LEAST)
            continue;
        char name[sizeof user->name] = "";
        cb_usage_os_name(u->os, u->e[i].pid, name, sizeof name);
        *all += u->e[i].percent;
        int at = 0;
        while (at < k && strcmp(user[at].name, name))
            at++;
        if (at == USERS)
            continue;
        k += at == k;
        strcpy(user[at].name, name);
        user[at].percent += u->e[i].percent;
    }
    qsort(user, (size_t)k, sizeof *user, by_percent);
    k = k < most ? k : most;
    memcpy(out, user, (size_t)k * sizeof *out);
    return k;
}

const char *cb_usage_recorder(const char *program)
{
    /* clang-format off */
    static const char *const known[][2] = {
        { "gpu-screen-recorder", "gpu-screen-recorder" }, { "gpu-screen-reco", "gpu-screen-recorder" },
        { "obs", "OBS" }, { "obs64", "OBS" }, { "streamlabs obs", "Streamlabs" }, { "streamlabs desktop", "Streamlabs" },
        { "wf-recorder", "wf-recorder" }, { "wl-screenrec", "wl-screenrec" }, { "replay-sorcery", "ReplaySorcery" },
        { "sunshine", "Sunshine" }, { "steam", "Steam" }, { "amdrsserv", "AMD Software" }, { "radeonsoftware", "AMD Software" },
        { "nvcontainer", "the NVIDIA app" }, { "nvidia overlay", "the NVIDIA app" }, { "nvidia share", "the NVIDIA app" },
        { "nvsphelper64", "the NVIDIA app" }, { "gamebar", "Xbox Game Bar" }, { "gamebarftserver", "Xbox Game Bar" },
        { "bcastdvr", "Xbox Game Bar" }, { "broadcastdvrserver", "Xbox Game Bar" }, { "medal", "Medal" }, { "captail", "Captail" },
        { "medalencoder", "Medal" }, { "outplayed", "Outplayed" }, { "overwolf", "Overwolf" }, { "bdcam", "Bandicam" },
        { "bandicam", "Bandicam" }, { "fraps", "Fraps" }, { "xsplit.core", "XSplit" }, { "action", "Action!" },
        { "steelseriescapturesvc", "SteelSeries Moments" },
    };
    /* clang-format on */
    for (size_t i = 0; i < sizeof known / sizeof *known; i++)
        if (!strcasecmp(program, known[i][0]))
            return known[i][1];
    return NULL;
}
