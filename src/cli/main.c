/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/decoder.h"
#include "core/diary.h"
#include "core/health.h"
#include "core/ipc.h"
#include "core/os.h"
#include "core/recorder.h"
#include "core/trial.h"
#include "core/venc.h"
#include "platform/capture.h"
#include "platform/shortcut.h"
#include "platform/sound.h"

#include <getopt.h>
#include <libavutil/log.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#include <process.h>
#include <windows.h>
#define isatty _isatty
#define setenv(k, v, o) ((void)((o) || !getenv(k) ? _putenv_s(k, v) : 0))
#else
#include <unistd.h>
#endif

static const char usage[] =
    "Trophy " TROPHY_VERSION " - keeps the last moments of your screen in memory\n"
    "\n"
    "  trophy-clips run [options]     start recording into memory\n"
    "  trophy-clips save [seconds]    write the buffer, or its last seconds, to a file\n"
    "        --size MB           keep the file below this size\n"
    "        --no-wait           return at once; the clip is finished in the background\n"
    "  trophy-clips status            show what the running recorder is doing\n"
    "  trophy-clips stop              stop recording; clips that were saved are still finished,\n"
    "                                 in the background\n"
    "  trophy-clips apps              list applications playing audio and their tracks\n"
    "  trophy-clips pool NAME         list the applications in a pool\n"
    "  trophy-clips pool NAME add APP...      put applications in it, also while recording\n"
    "  trophy-clips pool NAME remove APP...   take them out\n"
    "  trophy-clips finish            finish clips that were not done when Trophy ended, without\n"
    "                                 recording; `run` does that too, and so does the window\n"
    "  trophy-clips encoders          list video encoders and whether they work here\n"
    "\n"
    "Options for run (each is also a setting in the config file):\n"
    "  --seconds N               length of the buffer (60)\n"
    "  --memory_mb N             the most memory to take (0: 1/16 of the computer's;\n"
    "                            never more than a quarter). Clips that are compressed\n"
    "                            again get the best bitrate for which half of it is\n"
    "                            enough, until it looks almost lossless: 200 Mbit/s at\n"
    "                            2560x1440 and 120 fps. Clips that wait are only on the\n"
    "                            drive, in the cache folder, if it all takes more.\n"
    "                            For clips kept as they are, all of it is for recording\n"
    "  --codec auto|h264|hevc|av1  video codec in memory (auto)\n"
    "  --encoder NAME            auto, nvenc, vaapi, software or an FFmpeg name (auto)\n"
    "  --nvidia cuda|d3d11       Windows, with an NVIDIA card: how it gets the frames. The\n"
    "                            second is an experiment and may cost games less (cuda)\n"
    "  --direct 0|1              with an AMD card, Intel's on Linux, or NVIDIA's with\n"
    "                            d3d11: frames stay in its memory on the way to the\n"
    "                            encoder, if that works (1)\n"
    "  --fps N                   frame rate (60)\n"
    "  --bitrate KBPS            video bitrate in memory (40000), for clips that are kept\n"
    "                            as they are if no memory is set, and without a GPU that can record.\n"
    "                            Never more than 200000, or 400000 for 4K, 3440x1440,\n"
    "                            3840x1080 and larger\n"
    "  --light 0|1               without a GPU that can record: take a third less of the\n"
    "                            processor, for an image a little less sharp (0).\n"
    "                            With --fps 30 it is about a third of the work\n"
    "  --keyint SECONDS          keyframe interval (2)\n"
    "  --cursor 0|1              record the mouse cursor (1)\n"
    "  --audio_codec aac|opus|flac, --audio_bitrate KBPS   (aac, 160)\n"
    "  --audio multi|single      multi (default): track 1 is a mix of all you hear and the\n"
    "                            microphone, for watching; track 2 is your games, from\n"
    "                            the pool `games`; track 3 is the default microphone.\n"
    "                            single: only the mix\n"
    "  --track NAME=SOURCE       add track 4, 5, ...; replaces the ones in the config file\n"
    "        desktop             everything you hear\n"
    "        app:NAME[,NAME...]  applications whose name contains NAME\n"
    "        pool:NAME           applications in a saved list, such as all your games\n"
    "        rest                applications no app: or pool: track claims\n"
    "  --save_codec hevc|av1|h264|copy   how clips are stored (hevc); copy keeps the\n"
    "                            recording: instant, and larger or not as good. It then\n"
    "                            uses the GPU's hevc if it has that, at a bitrate that\n"
    "                            suits save_mb. Some video editors cannot open av1\n"
    "  --efficient_codec hevc|av1|h264   while that is copy: what the window goes back to\n"
    "  --save_quality high|balanced|small   how much work goes into a clip, which decides\n"
    "                            how good it looks at its size. It does not decide the\n"
    "                            size: that is save_mb (balanced)\n"
    "  --save_effort fast|normal|slow   slower makes smaller files (normal)\n"
    "  --save_passes N           tries at getting close to save_mb, 1 to 9; more only if\n"
    "                            nothing fits yet (0: automatic)\n"
    "  --save_mb N               never write a clip larger than this (0: no limit)\n"
    "  --shortcut KEYS           keys that save a clip, or none (Alt+F10)\n"
    "  --sounds 0|1              play a short sound when a clip has been saved, and another if\n"
    "                            that failed. It can be heard in the clip after it, in the\n"
    "                            mix (1)\n"
    "  --updates 0|1             Windows: the window looks for new versions once a day and\n"
    "                            installs them when Trophy is opened (1)\n"
    "  --discard 0|1             empty the buffer after saving it (1); the next clip then\n"
    "                            goes on with the very next frame\n"
    "  --dir PATH                where clips go (~/Videos/Clips)\n"
    "  --name PATTERN            file names ({title} {date}_{time}); also {year} {month} {day}\n"
    "                            {hour} {minute} {second} and {app}. {title} is the name of\n"
    "                            the game in front on the recorded monitor, from its window,\n"
    "                            and {app} its program; \"clip\" if none. A game is what is in\n"
    "                            the pool `games`, or fills the screen and is no browser,\n"
    "                            player or the like\n"
    "  --game_folders title|app|off   a folder for each game, called so (title)\n"
    "  --container mp4|mkv       file type (mp4)\n"
    "  --capture auto|driver|portal   Linux: read the screen from the graphics driver, or\n"
    "                            ask the desktop (auto: the driver if possible)\n"
    "  --monitor NAME            with the driver: DP-1, for example (the primary one)\n"
    "  --pw_target NODE          record this PipeWire node, without asking the desktop\n"
    "  --config FILE             use this config file\n"
    "  --verbose                 log more\n"
    "\n"
    "Some desktops cannot give programs shortcuts. There, bind a key to `trophy-clips save`.\n";

static const struct option options[] = {
    { "seconds", 1, 0, 's' },
    { "memory_mb", 1, 0, 's' },
    { "codec", 1, 0, 's' },
    { "encoder", 1, 0, 's' },
    { "nvidia", 1, 0, 's' },
    { "direct", 1, 0, 's' },
    { "fps", 1, 0, 's' },
    { "bitrate", 1, 0, 's' },
    { "light", 1, 0, 's' },
    { "keyint", 1, 0, 's' },
    { "cursor", 1, 0, 's' },
    { "audio_codec", 1, 0, 's' },
    { "audio_bitrate", 1, 0, 's' },
    { "dir", 1, 0, 's' },
    { "container", 1, 0, 's' },
    { "save_codec", 1, 0, 's' },
    { "efficient_codec", 1, 0, 's' },
    { "save_quality", 1, 0, 's' },
    { "save_effort", 1, 0, 's' },
    { "save_passes", 1, 0, 's' },
    { "save_mb", 1, 0, 's' },
    { "discard", 1, 0, 's' },
    { "sounds", 1, 0, 's' },
    { "updates", 1, 0, 's' },
    { "name", 1, 0, 's' },
    { "game_folders", 1, 0, 's' },
    { "pw_target", 1, 0, 's' },
    { "shortcut", 1, 0, 's' },
    { "capture", 1, 0, 's' },
    { "monitor", 1, 0, 's' },
    { "audio", 1, 0, 's' },
    { "track", 1, 0, 't' },
    { "config", 1, 0, 'c' },
    { "plain", 0, 0, 'p' },
    { "verbose", 0, 0, 'v' },
    { "help", 0, 0, 'h' },
    { 0 },
};

static int plain; /* apps: tab-separated, for the GUI */

/* Returns 0, or an exit code + 1. */
static int load_config(cb_config *cfg, int argc, char **argv)
{
    char err[512], path[600], dir[512];
    const char *file = NULL;
    int o, idx = 0;

    /* The file comes first so that options override it. */
    opterr = 0;
    while ((o = getopt_long(argc, argv, "", options, NULL)) != -1)
        if (o == 'c')
            file = optarg;
    cb_config_dir(dir, sizeof dir);
    snprintf(path, sizeof path, "%s/config", dir);
    cb_config_defaults(cfg);
    if (cb_config_load(cfg, file ? file : path, !file, err, sizeof err))
        goto bad;

    opterr = 1;
    optind = 1;
    int replaced = 0;
    while ((o = getopt_long(argc, argv, "", options, &idx)) != -1)
    {
        int r = 0;
        switch (o)
        {
        case 's':
            r = cb_config_set(cfg, options[idx].name, optarg, err, sizeof err);
            break;
        case 't':
            if (!replaced++)
                cfg->n_extra = 0;
            r = cb_config_add_track(cfg, optarg, err, sizeof err);
            break;
        case 'p':
            plain = 1;
            break;
        case 'v':
            cb_log_level = CB_DEBUG;
            break;
        case 'h':
            fputs(usage, stdout);
            return 1;
        case '?':
            return 3;
        }
        if (r)
            goto bad;
    }
    if (optind < argc)
    {
        snprintf(err, sizeof err, "unexpected argument '%s'", argv[optind]);
        goto bad;
    }
    if (cb_config_resolve(cfg, err, sizeof err))
        goto bad;
    cb_load l;
    cb_load_now(&l);
    cb_config_auto_memory(cfg, l.total);
    return 0;
bad:
    LOGE("%s", err);
    return 3;
}

typedef struct
{
    cb_recorder *rec;
    const cb_config *cfg;
    cb_capture *cap;
    cb_health *health;
    int64_t spared; /* when the program that finishes older clips was told to leave us the graphics card */
    cb_shortcut *keys;
    bool quit, leave;
    bool trouble; /* a clip cannot be written, and somebody was told */
    int failed;   /* clips; likewise */
} app;

static int save(app *a, cb_save_opts *o, const char *who, char *err, size_t n)
{
    char why[768];
    LOGN("%s wants a clip: %d seconds (0: all), at most %d MB (0: as set, -1: any)", who, o->seconds, o->max_mb);
    cb_pool games = { 0 };
    if (cb_pool_load(&games, CB_GAME_POOL, why, sizeof why))
        LOGW("%s", why);
    if (strcmp(a->cfg->game_folders, "off") || cb_name_wants_focus(a->cfg->name))
    {
        cb_focus last;
        int64_t ago;
        cb_capture_focus(a->cap, a->cfg, &games, &o->focus);
        if (cb_capture_last_game(a->cap, &last, &ago) &&
            cb_focus_linger(&o->focus, &last, ago, o->seconds > 0 ? o->seconds : a->cfg->seconds))
            LOGN("no game is in front; the clip is named after the one left %.1f s ago", (double)ago / 1e9);
    }
    cb_pool_free(&games);
    const int id = cb_recorder_save(a->rec, o, err, n);
    if (a->cfg->sounds)
        cb_sound_play(id < 0 ? CB_SOUND_FAILED : cb_recorder_leaner(a->rec, id) ? CB_SOUND_LEANER
                                                                                : CB_SOUND_SAVED);
    return id;
}

/* Clips that were taken, but then went wrong: the last chance to do something about it, such as making room. */
static void tell_of_trouble(app *a)
{
    cb_finishing s;
    cb_recorder_finishing(a->rec, &s);
    if (a->cfg->sounds && ((*s.trouble && !a->trouble) || (s.failed > a->failed && !a->trouble)))
        cb_sound_play(CB_SOUND_FAILED);
    a->trouble = *s.trouble;
    a->failed = s.failed;
}

/* Clips of an earlier recording are another program's, which cannot know that this one does not keep up. */
static void spare_card(app *a)
{
    const int64_t now = cb_now_ns(), strained = cb_recorder_strained(a->rec);
    char reply[64];
    if (!strained || now - strained > 60 * CB_NS || (a->spared && now - a->spared < 30 * CB_NS))
        return;
    a->spared = now;
    cb_ipc_request_finisher("spare", reply, sizeof reply); /* if there is one */
}

static void on_request(void *ud, const char *req, char *reply, size_t n)
{
    app *a = ud;
    char text[1024];
    if (!strncmp(req, "save", 4) && (!req[4] || req[4] == ' '))
    { /* save [seconds [max_mb]] */
        cb_save_opts o = { 0 };
        sscanf(req + 4, "%d %d", &o.seconds, &o.max_mb);
        int id = save(a, &o, "the window or a command", text, sizeof text);
        if (id < 0)
            snprintf(reply, n, "err %s\n", text);
        else
            snprintf(reply, n, "ok %d\n", id);
    }
    else if (!strncmp(req, "job ", 4))
    {
        int pct;
        switch (cb_recorder_save_state(a->rec, atoi(req + 4), &pct, text, sizeof text))
        {
        case CB_SAVE_WAITING: snprintf(reply, n, "ok waiting\n"); break;
        case CB_SAVE_RUNNING: snprintf(reply, n, "ok running %d %s\n", pct, text); break;
        case CB_SAVE_DONE: snprintf(reply, n, "ok done %s\n", text); break;
        case CB_SAVE_FAILED: snprintf(reply, n, "err %s\n", text); break;
        default: snprintf(reply, n, "err no such save\n");
        }
    }
    else if (!strcmp(req, "status"))
    {
        cb_status s;
        cb_recorder_status(a->rec, &s);
        int k = snprintf(reply, n,
                         "ok\nbuffered_seconds=%.1f\nbuffer_seconds=%d\nbuffer_mb=%.1f\nbuffer_max_mb=%zu\n"
                         "encoder=%s\nsize=%dx%d\nfps=%d\nframes=%lld\nrepeated=%lld\ndropped=%lld\ntracks=",
                         s.ring.duration_us / 1e6, a->cfg->seconds, s.ring.bytes / 1048576.0,
                         s.ring.max_bytes >> 20, s.encoder ? s.encoder : "waiting", s.width, s.height,
                         a->cfg->fps, (long long)s.frames, (long long)s.repeated, (long long)s.dropped);
        for (int i = 0; i < a->cfg->n_tracks && k < (int)n; i++)
            k += snprintf(reply + k, n - k, "%s%s", i ? "," : "", a->cfg->tracks[i].name);
        cb_shortcut_keys(a->keys, text, sizeof text);
        if (k < (int)n)
            k += snprintf(reply + k, n - k, "\nsaving=%d\nsaving_mb=%.1f\nparked_mb=%.1f\ntrouble=%s\nshortcut=%s\ndir=%s\njobs=",
                          s.saving, (double)s.saving_bytes / 1048576, (double)s.parked_bytes / 1048576, s.trouble, text, a->cfg->dir);
        const int first = s.last_id > 8 ? s.last_id - 7 : 1;
        for (int id = first; id <= s.last_id && k < (int)n; id++)
        {
            static const char *const states[] = { "unknown", "waiting", "running", "done", "failed" };
            int pct;
            cb_save_state state = cb_recorder_save_state(a->rec, id, &pct, text, sizeof text);
            k += snprintf(reply + k, n - k, "%s%d %s", id > first ? ", " : "", id, states[state]);
            if (state == CB_SAVE_RUNNING && k < (int)n)
                k += snprintf(reply + k, n - k, " %d%%", pct);
        }
        cb_load l;
        cb_load_now(&l);
        cb_focus game;
        int64_t ago;
        if (k < (int)n) /* so that updates are not fetched meanwhile */
            k += snprintf(reply + k, n - k, "\nplaying=%d", cb_capture_last_game(a->cap, &game, &ago) && ago < 5 * CB_NS);
        cb_health_other(a->health, text, sizeof text);
        if (k < (int)n)
            k += snprintf(reply + k, n - k, "\nalso_recording=%s", text);
        if (k < (int)n)
            snprintf(reply + k, n - k, "\nmemory_mb=%.0f\nswapped_mb=%.0f\n", (double)l.mine / 1048576, (double)l.mine_swapped / 1048576);
    }
    else if (!strcmp(req, "reload-pools"))
    {
        cb_capture_reload_pools(a->cap);
        snprintf(reply, n, "ok\n");
    }
    else if (!strcmp(req, "stop") || !strcmp(req, "leave"))
    { /* the second for the installer: with no program left, not even one that finishes clips */
        LOGN("asked to %s", req);
        a->quit = true;
        a->leave = *req == 'l';
        snprintf(reply, n, "ok\n");
    }
    else
    {
        snprintf(reply, n, "err unknown request\n");
    }
}

#ifdef _WIN32
/* ---- NVENC without CUDA, see trial.h ---- */

#define CHECK_AFTER (10 * CB_NS) /* long enough for footage to look at */
#define LOOK_EVERY (10 * CB_NS)  /* which game is in front */

typedef struct
{
    app *a;
    char path[600];
    bool fresh;    /* the new way was wanted */
    int64_t begun; /* recording */
    cb_thread checker;
    atomic_int checked; /* 0: not yet, 1: at it, 2: done */
    int bad;

    /* this minute */
    int64_t since, second, looked;
    int64_t shown, shown_then, shown_before;
    double worst;
    cb_focus game;
    bool spoiled;
} trial;

static void *check_thread(void *arg)
{
    trial *t = arg;
    cb_thread_background(false);
    t->bad = cb_recorder_check(t->a->rec);
    t->checked = 2;
    return NULL;
}

static void trial_focus(trial *t, cb_focus *f)
{
    char why[768];
    cb_pool games = { 0 };
    cb_pool_load(&games, CB_GAME_POOL, why, sizeof why);
    cb_capture_focus(t->a->cap, t->a->cfg, &games, f);
    cb_pool_free(&games);
}

/* Counts what games show, a minute at a time. */
static void trial_measure(trial *t, const cb_status *s, int64_t now)
{
    int hz;
    if (!cb_capture_shown(t->a->cap, &t->shown, &hz))
        return;
    if (!t->since)
    {
        t->since = t->second = t->looked = now;
        t->shown_then = t->shown_before = t->shown;
        t->worst = 1e9;
        t->spoiled = false;
        trial_focus(t, &t->game);
        return;
    }
    if (now - t->second >= CB_NS)
    {
        double fps = (double)(t->shown - t->shown_before) * CB_NS / (double)(now - t->second);
        t->worst = fps < t->worst ? fps : t->worst;
        t->shown_before = t->shown;
        t->second = now;
    }
    if (now - t->looked >= LOOK_EVERY)
    {
        cb_focus f;
        trial_focus(t, &f);
        t->spoiled |= strcmp(f.game, t->game.game) != 0;
        t->looked = now;
    }
    /* Compressing a clip costs games more than this is about. */
    t->spoiled |= cb_recorder_saving(t->a->rec) > 0;
    if (now - t->since < 60 * CB_NS)
        return;
    if (!t->spoiled && *t->game.game)
        cb_trial_minute(t->path, !s->d3d11 ? CB_WAY_CUDA : s->direct ? CB_WAY_D3D11_DIRECT
                                                                     : CB_WAY_D3D11,
                        t->game.game, s->width, s->height, hz,
                        (double)(t->shown - t->shown_then) * CB_NS / (double)(now - t->since), t->worst);
    t->since = 0;
}

static void trial_step(trial *t)
{
    cb_status s;
    int64_t now = cb_now_ns();
    cb_recorder_status(t->a->rec, &s);
    if (!s.encoder || !strstr(s.encoder, "nvenc"))
        return;
    if (!t->begun)
    {
        t->begun = now;
        if (t->fresh && !s.d3d11)
            cb_trial_broken(t->path, "NVENC does not take the frames");
        LOGN("NVENC gets its frames %s", !s.d3d11 ? "through CUDA" : s.direct ? "through Direct3D 11, and they stay on the card"
                                                                              : "through Direct3D 11, by way of memory");
    }
    if (s.d3d11 && t->checked != 2)
    {
        if (!t->checked && now - t->begun > CHECK_AFTER)
        {
            t->checked = 1;
            if (cb_thread_start(&t->checker, check_thread, t, "check"))
                t->checked = 0;
        }
        return;
    }
    if (s.d3d11 && t->bad > 0)
    {
        cb_trial_broken(t->path, "the video was damaged");
        cb_recorder_fail(t->a->rec, "a new way of recording does not work on this computer; the usual one is used from now on");
        return;
    }
    if (s.d3d11 && t->fresh && !t->bad)
    {
        cb_trial_works(t->path);
        t->bad = -1; /* noted */
    }
    trial_measure(t, &s, now);
}
#endif

/* What FFmpeg has to say is for the diary too. */
static void on_av_log(void *about, int level, const char *fmt, va_list ap)
{
    static _Thread_local int prefix = 1;
    char line[900];
    va_list again;
    if (level > av_log_get_level())
        return;
    va_copy(again, ap);
    av_log_default_callback(about, level, fmt, ap);
    av_log_format_line2(about, level, fmt, again, line, sizeof line, &prefix);
    va_end(again);
    line[strcspn(line, "\r\n")] = 0;
    if (*line)
        cb_diary_write(CB_NOTE, line);
}

/* All settings on a few lines, but not where the clips go. */
static void note_settings(const cb_config *cfg)
{
    char text[8192], line[900] = "";
    cb_config_text(cfg, text, sizeof text);
    char *rest = text, *one;
    while ((one = strtok_r(rest, "\n", &rest)))
    {
        if (*one == '#' || !strncmp(one, "dir =", 5))
            continue;
        size_t k = strlen(line);
        if (k + strlen(one) + 3 >= sizeof line)
        {
            LOGN("settings: %s", line);
            line[0] = 0;
            k = 0;
        }
        snprintf(line + k, sizeof line - k, "%s%s", k ? "; " : "", one);
    }
    LOGN("settings: %s", line);
    LOGN("the memory has room for %d kbit/s, in at most %zu MB; FFmpeg %s", cb_config_video_kbps(cfg), cb_config_max_bytes(cfg) >> 20, av_version_info());
}

/* ---- the clips that were saved, once there is no recording, see ipc.h ---- */

typedef struct
{
    cb_recorder *rec;
    bool leave;
    int64_t asked; /* when a window last wanted to know how it goes */
} finisher;

static void on_finisher_request(void *ud, const char *req, char *reply, size_t n)
{
    finisher *f = ud;
    if (!strcmp(req, "status"))
    {
        cb_finishing s;
        cb_recorder_finishing(f->rec, &s);
        f->asked = cb_now_ns();
        snprintf(reply, n, "ok\nleft=%d\ndone=%d\nfailed=%d\npercent=%d\ntrouble=%s\n", s.left, s.done, s.failed, s.percent, s.trouble);
    }
    else if (!strcmp(req, "spare"))
    {
        if (cb_decoder_spare())
            LOGN("another program records and is behind, so clips are decoded on the processor for now");
        snprintf(reply, n, "ok\n");
    }
    else if (!strcmp(req, "leave"))
    {
        LOGN("asked to leave the clips for the next time");
        f->leave = true;
        snprintf(reply, n, "ok\n");
    }
    else
    {
        snprintf(reply, n, "err Trophy is not recording\n");
    }
}

/* Goes on until the clips are done, whether or not there is still a window or a terminal, and while another
 * recorder may run. If told to leave them, ends the program: they are on the drive for the next time. */
static void finish_clips(cb_recorder *rec, bool leave)
{
    finisher f = { rec, leave, 0 };
    intptr_t fd = -1;
    char err[512], line[64] = "", now[64];
    cb_finishing s;
    for (cb_recorder_finishing(rec, &s); s.left; cb_recorder_finishing(rec, &s))
    {
        if (f.leave && cb_recorder_leave(rec))
        {
            LOGI("%d clips are not done; Trophy goes on with them the next time", s.left);
            cb_ipc_close(fd);
            fflush(NULL);
            _exit(0); /* what works on them does not stop so soon */
        }
        if (f.leave)
            LOGW("there is no room on the drive for what was recorded of a clip; finishing it first");
        f.leave = false;
        if (fd < 0) /* until then somebody else does */
            fd = cb_ipc_listen_finisher(err, sizeof err);
        const int ev = cb_events_wait(fd, 500);
        if (ev & CB_EV_CLIENT)
            cb_ipc_serve(fd, on_finisher_request, &f);
        if (ev & CB_EV_QUIT && !(ev & CB_EV_HANGUP))
            f.leave = true;
        snprintf(now, sizeof now, "%d left, %d%%", s.left, s.percent);
        if (isatty(1) && strcmp(now, line))
        {
            strcpy(line, now);
            puts(line);
        }
    }
    /* The window wants to know how it ended. */
    for (int64_t until = cb_now_ns() + 2 * CB_NS; f.asked && fd >= 0 && cb_now_ns() < until;)
        if (cb_events_wait(fd, 100) & CB_EV_CLIENT)
            cb_ipc_serve(fd, on_finisher_request, &f);
    LOGN("%d clips done since the recording ended, %d failed", s.done, s.failed);
    cb_ipc_close(fd);
}

/* In the diary there may be several of them, and a recorder. */
static void finisher_name(char *name, size_t n)
{
    snprintf(name, n, "finish-%d", (int)getpid());
}

static int cmd_run(int argc, char **argv)
{
    cb_config cfg;
    char err[512] = "";
    cb_diary_open("recorder", true);
    int r = load_config(&cfg, argc, argv);
    if (r)
        return r - 1;
    av_log_set_callback(on_av_log);
    if (cb_log_level < CB_DEBUG)
        av_log_set_level(AV_LOG_ERROR);

    app a = { .cfg = &cfg };
    cb_process_recorder();
    intptr_t lfd = cb_ipc_listen(err, sizeof err);
    if (lfd < 0)
    {
        LOGE("%s", err);
        return 1;
    }
    cb_diary_begin();
    note_settings(&cfg);
#ifdef _WIN32
    trial t = { .a = &a };
    const bool trying = cb_has_nvidia();
    if (trying)
    {
        char why[256];
        cb_trial_path(t.path, sizeof t.path);
        t.fresh = !strcmp(cfg.nvidia, "d3d11");
        if (t.fresh && cb_trial_is_broken(t.path, why, sizeof why))
        {
            LOGW("NVENC without CUDA did not work here before (%s), so it is not used", why);
            strcpy(cfg.nvidia, "cuda");
            t.fresh = false;
        }
        cb_trial_start(t.path, t.fresh);
        LOGN("NVENC is to get its frames through %s", cfg.nvidia);
    }
#endif
    a.rec = cb_recorder_new(&cfg);
    cb_capture *cap = a.rec ? cb_capture_start(&cfg, a.rec, err, sizeof err) : NULL;
    if (!cap)
    {
        LOGE("%s", *err ? err : "out of memory");
        cb_diary_end();
        cb_recorder_free(&a.rec);
        cb_ipc_close(lfd);
        return 1;
    }
    a.cap = cap;
    a.health = cb_health_start(a.rec, cfg.dir);
    cb_recorder_recover(a.rec);
    cb_events_init();
    a.keys = cb_shortcut_start(cfg.shortcut);
    while (!a.quit && !cb_recorder_failed(a.rec))
    {
        char out[1024];
        int ev = cb_events_wait(lfd, 500);
        if (ev & CB_EV_CLIENT)
            cb_ipc_serve(lfd, on_request, &a);
        if (ev & CB_EV_QUIT)
        {
            a.quit = true;
            a.leave = ev & CB_EV_LEAVE;
            LOGN("%s ended Trophy", a.leave ? "the system" : "a terminal");
        }
        if (ev & CB_EV_SAVE)
            save(&a, &(cb_save_opts){ 0 }, "the shortcut", out, sizeof out);
        tell_of_trouble(&a);
        spare_card(&a);
#ifdef _WIN32
        if (trying)
            trial_step(&t);
#endif
    }
#ifdef _WIN32
    if (t.checked)
        cb_thread_join(t.checker);
#endif
    bool failed = cb_recorder_failed(a.rec);
#ifdef _WIN32
    if (t.fresh && !failed && t.bad != -1)
        cb_trial_stopped(t.path); /* too soon to know */
#endif
    cb_shortcut_stop(&a.keys);
    cb_sound_stop();
    cb_capture_stop(&cap);
    cb_health_stop(&a.health);
    cb_recorder_close(a.rec);
    if (!failed)
        LOGI("stopped"); /* as wanted: the window looks for this, or starts us again */
    else
        LOGN("recording could not go on");
    const int left = cb_recorder_saving(a.rec);
    char name[16];
    finisher_name(name, sizeof name);
    if (left) /* for report.cpp */
        LOGN("%d clips are not done; going on with them as %s", left, name);
    cb_diary_end();
    cb_diary_rename(name);
    cb_ipc_close(lfd); /* from here on another recorder can start */
    if (left && !a.leave)
        LOGI("finishing %d clips%s", left, isatty(0) ? "; press Ctrl+C to leave them for the next time" : "");
#ifdef _WIN32
    if (!isatty(2)) /* the window gives the next recorder the same file, and moves this one, which has to be closed */
        freopen("NUL", "w", stderr);
#endif
    finish_clips(a.rec, a.leave);
    cb_recorder_free(&a.rec);
    return failed ? 4 : 0; /* not 1, which is what the Task Manager leaves: see cb_ended_by_force */
}

/* Only the clips that were not done when Trophy ended the last time, without recording. */
static int cmd_finish(int argc, char **argv)
{
    cb_config cfg;
    char name[16];
    finisher_name(name, sizeof name);
    cb_diary_open(name, false);
    int r = load_config(&cfg, argc, argv), n, done = 0, failed = 0;
    if (r)
        return r - 1;
    av_log_set_callback(on_av_log);
    if (cb_log_level < CB_DEBUG)
        av_log_set_level(AV_LOG_ERROR);
    cb_process_recorder();
    cb_events_init();
    do
    {
        cb_recorder *rec = cb_recorder_new(&cfg);
        cb_finishing s = { 0 };
        if (!rec)
            return 1;
        n = cb_recorder_recover(rec);
        cb_recorder_close(rec);
        if (n)
        {
            finish_clips(rec, false);
            cb_recorder_finishing(rec, &s);
        }
        done += s.done;
        failed += s.failed;
        cb_recorder_free(&rec);
    } while (n == CB_RECOVER_MOST && !failed); /* one that failed would be found again */
    if (done || failed)
        printf("%d done, %d failed\n", done, failed);
    return failed != 0;
}

static int cmd_client(const char *req)
{
    char reply[4096];
    int r = cb_ipc_request(req, reply, sizeof reply);
    if (r < 0)
    {
        LOGE("Trophy is not recording; start it with `trophy-clips run`");
        if (!strcmp(req, "status") && !cb_ipc_request_finisher(req, reply, sizeof reply))
            printf("clips being finished:\n%s\n", reply);
        return 1;
    }
    if (r)
        LOGE("%s", reply);
    else if (*reply)
        puts(reply);
    return r;
}

static int cmd_save(int argc, char **argv)
{
    static const struct option opts[] = {
        { "size", 1, 0, 'm' },
        { "no-wait", 0, 0, 'n' },
        { 0 },
    };
    int o, wait = 1;
    long mb = 0, secs = 0;
    char *end = "", req[64], reply[4096];
    while ((o = getopt_long(argc, argv, "", opts, NULL)) != -1)
    {
        if (o == 'n')
            wait = 0;
        else if (o != 'm' || (mb = strtol(optarg, &end, 10)) < 1 || mb > 100000 || *end)
            goto usage;
    }
    if (optind < argc && ((secs = strtol(argv[optind++], &end, 10)) < 1 || secs > 3600 || *end))
        goto usage;
    if (optind < argc)
        goto usage;
    snprintf(req, sizeof req, "save %ld %ld", secs, mb);
    int r = cb_ipc_request(req, reply, sizeof reply);
    const bool asked = !r;
    if (r == 0 && wait)
    {
        int id = atoi(reply), tty = isatty(2);
        bool told = false;
        snprintf(req, sizeof req, "job %d", id);
        while ((r = cb_ipc_request(req, reply, sizeof reply)) == 0 && strncmp(reply, "done ", 5))
        {
            if (tty)
                fprintf(stderr, "\rcompressing %3d%%", strncmp(reply, "running", 7) ? 0 : atoi(reply + 8));
            const char *why = strncmp(reply, "running ", 8) ? NULL : strchr(reply + 8, ' ');
            if (why && why[1] && !told)
            {
                LOGW("%s%s; trying again until it works", tty ? "\r" : "", why + 1);
                told = true;
            }
            cb_sleep_ms(150);
        }
        if (tty)
            fprintf(stderr, "\r                 \r");
        if (r == 0)
        {
            puts(reply + 5);
            int64_t size = cb_file_size(reply + 5);
            if (mb && size > mb * 1000000LL)
                LOGW("%.1f MB is as small as it gets at full resolution; save fewer seconds",
                     size / 1e6);
        }
    }
    if (r < 0 && asked)
        LOGW("the recording was stopped; the clip is still being finished");
    else if (r < 0)
        LOGE("Trophy is not recording; start it with `trophy-clips run`");
    else if (r)
        LOGE("%s", reply);
    return r != 0;
usage:
    LOGE("usage: trophy-clips save [seconds] [--size MB] [--no-wait]");
    return 2;
}

static const cb_config *list_cfg;

static void print_app(const char *id, const char *name, const char *binary, int track)
{
    const char *t = track < 0 ? "-" : list_cfg->tracks[track].name;
    if (plain)
        printf("%s\t%s\t%s\n", id, name, t);
    else
        printf("%-30s %-30s %s\n", id, name, t);
}

static int cmd_pool(int argc, char **argv)
{
    char err[768], reply[4096];
    cb_pool p = { 0 };
    int changed = 0;
    bool add = argc > 3 && !strcmp(argv[2], "add"), del = argc > 3 && !strcmp(argv[2], "remove");
    if (argc < 2 || (argc > 2 && !add && !del))
    {
        LOGE("usage: trophy-clips pool NAME [add|remove APP...]");
        return 2;
    }
    if (cb_pool_load(&p, argv[1], err, sizeof err))
        goto bad;
    for (int i = 3; i < argc; i++)
    {
        int r = add ? cb_pool_add(&p, argv[i], err, sizeof err) : cb_pool_remove(&p, argv[i]);
        if (r < 0)
            goto bad;
        if (!r)
            LOGW("%s is %s the pool", argv[i], add ? "already in" : "not in");
        changed += r;
    }
    if (changed)
    {
        if (cb_pool_save(&p, err, sizeof err))
            goto bad;
        cb_ipc_request("reload-pools", reply, sizeof reply); /* if one is running */
    }
    if (argc == 2)
        for (int i = 0; i < p.n; i++)
            puts(p.apps[i]);
    cb_pool_free(&p);
    return 0;
bad:
    LOGE("%s", err);
    cb_pool_free(&p);
    return 1;
}

static void print_encoder(const char *codec, const char *name, int ok)
{
    printf("%-6s %-14s %s\n", codec, name, ok ? "works" : "-");
}

int main(int argc, char **argv)
{
    const char *cmd = argc > 1 ? argv[1] : "help";
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif
    setenv("SVT_LOG", "1", 0); /* SVT-AV1 prints pages of statistics otherwise */
    if (!strcmp(cmd, "run"))
        return cmd_run(argc - 1, argv + 1);
    if (!strcmp(cmd, "finish"))
        return cmd_finish(argc - 1, argv + 1);
    if (!strcmp(cmd, "save"))
        return cmd_save(argc - 1, argv + 1);
    if (!strcmp(cmd, "pool"))
        return cmd_pool(argc - 1, argv + 1);
    if (!strcmp(cmd, "status") || !strcmp(cmd, "stop"))
        return cmd_client(cmd);
    if (!strcmp(cmd, "apps") || !strcmp(cmd, "encoders"))
    {
        cb_config cfg;
        char err[512];
        int r = load_config(&cfg, argc - 1, argv + 1);
        if (r)
            return r - 1;
        if (!strcmp(cmd, "encoders"))
        {
            cb_venc_list(&cfg, print_encoder);
            return 0;
        }
        list_cfg = &cfg;
        if (!plain)
            printf("%-30s %-30s %s\n", "APPLICATION", "CALLS ITSELF", "TRACK");
        if (cb_capture_list_apps(&cfg, print_app, err, sizeof err))
        {
            LOGE("%s", err);
            return 1;
        }
        return 0;
    }
    bool help = !strcmp(cmd, "help") || !strcmp(cmd, "--help") || !strcmp(cmd, "-h");
    fputs(usage, help ? stdout : stderr);
    return help ? 0 : 2;
}
