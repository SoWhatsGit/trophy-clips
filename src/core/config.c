/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/config.h"
#include "core/hotkey.h"
#include "core/name.h"
#include "core/os.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FAIL(...) return snprintf(err, errn, __VA_ARGS__), -1

void cb_config_defaults(cb_config *c)
{
    memset(c, 0, sizeof *c);
    c->seconds = 60;
    strcpy(c->codec, "auto");
    strcpy(c->encoder, "auto");
    strcpy(c->nvidia, "cuda");
    strcpy(c->capture, "auto");
    c->fps = 60;
    c->bitrate_kbps = 40000;
    c->keyint = 2;
    c->cursor = 1;
    c->direct = 1;
    strcpy(c->audio_codec, "aac");
    c->audio_kbps = 160;
    strcpy(c->save_codec, "hevc");
    strcpy(c->efficient_codec, "hevc");
    strcpy(c->save_quality, "balanced");
    strcpy(c->save_effort, "normal");
    c->discard = 1;
    c->sounds = 1;
    c->updates = 1;
    strcpy(c->container, "mp4");
    strcpy(c->shortcut, "Alt+F10"); /* as in ShadowPlay */
    cb_default_clip_dir(c->dir, sizeof c->dir);
    strcpy(c->name, "{title} {date}_{time}");
    strcpy(c->game_folders, "title");
}

static char *trim(char *s)
{
    while (isspace((unsigned char)*s))
        s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1]))
        *--e = 0;
    return s;
}

static int64_t lesser(int64_t a, int64_t b)
{
    return a < b ? a : b;
}

static int one_of(const char *v, const char *const *list)
{
    for (; *list; list++)
        if (!strcmp(v, *list))
            return 1;
    return 0;
}

static int set_int(int *out, const char *key, const char *v, int lo, int hi, char *err, size_t errn)
{
    char *end;
    errno = 0;
    long n = strtol(v, &end, 10);
    if (errno || end == v || *end || n < lo || n > hi)
        FAIL("%s must be a number from %d to %d, not '%s'", key, lo, hi, v);
    *out = (int)n;
    return 0;
}

static int set_str(char *out, size_t n, const char *key, const char *v, char *err, size_t errn)
{
    if (strlen(v) >= n)
        FAIL("%s is too long", key);
    strcpy(out, v);
    return 0;
}

int cb_config_set(cb_config *c, const char *key, const char *v, char *err, size_t errn)
{
    static const char *const codecs[] = { "auto", "h264", "hevc", "av1", 0 };
    static const char *const acodecs[] = { "aac", "opus", "flac", 0 };
    static const char *const scodecs[] = { "hevc", "av1", "h264", "copy", 0 };
    static const char *const qualities[] = { "high", "balanced", "small", 0 };
    static const char *const efforts[] = { "fast", "normal", "slow", 0 };
    static const char *const captures[] = { "auto", "driver", "portal", 0 };
    static const char *const containers[] = { "mp4", "mkv", 0 };
    static const char *const nvidia[] = { "cuda", "d3d11", 0 };

    if (!strcmp(key, "seconds"))
        return set_int(&c->seconds, key, v, 1, 3600, err, errn);
    if (!strcmp(key, "queue_mb")) /* up to 0.1.5, as the next one */
        return 0;
    if (!strcmp(key, "max_mb"))
    { /* for the recording alone */
        int mb;
        if (set_int(&mb, key, v, 0, 1 << 20, err, errn))
            return -1;
        c->memory_mb = mb ? (int)lesser(2 * (int64_t)mb, 1 << 20) : c->memory_mb;
        return 0;
    }
    if (!strcmp(key, "memory_mb"))
        return set_int(&c->memory_mb, key, v, 0, 1 << 20, err, errn);
    if (!strcmp(key, "fps"))
        return set_int(&c->fps, key, v, 1, 500, err, errn);
    if (!strcmp(key, "bitrate"))
        return set_int(&c->bitrate_kbps, key, v, 100, 500000, err, errn);
    if (!strcmp(key, "light"))
        return set_int(&c->light, key, v, 0, 1, err, errn);
    if (!strcmp(key, "keyint"))
        return set_int(&c->keyint, key, v, 1, 30, err, errn);
    if (!strcmp(key, "direct"))
        return set_int(&c->direct, key, v, 0, 1, err, errn);
    if (!strcmp(key, "cursor"))
        return set_int(&c->cursor, key, v, 0, 1, err, errn);
    if (!strcmp(key, "audio_bitrate"))
        return set_int(&c->audio_kbps, key, v, 16, 512, err, errn);
    if (!strcmp(key, "encoder"))
        return set_str(c->encoder, sizeof c->encoder, key, v, err, errn);
    if (!strcmp(key, "nvidia"))
    {
        if (!strcmp(v, "try")) /* the test versions up to 0.1.5 */
            v = "cuda";
        if (!one_of(v, nvidia))
            FAIL("nvidia must be cuda or d3d11, not '%s'", v);
        return set_str(c->nvidia, sizeof c->nvidia, key, v, err, errn);
    }
    if (!strcmp(key, "pw_target"))
        return set_str(c->pw_target, sizeof c->pw_target, key, v, err, errn);
    if (!strcmp(key, "monitor"))
        return set_str(c->monitor, sizeof c->monitor, key, v, err, errn);
    if (!strcmp(key, "capture"))
    {
        if (!one_of(v, captures))
            FAIL("capture must be auto, driver or portal, not '%s'", v);
        return set_str(c->capture, sizeof c->capture, key, v, err, errn);
    }
    if (!strcmp(key, "codec"))
    {
        if (!one_of(v, codecs))
            FAIL("codec must be auto, h264, hevc or av1, not '%s'", v);
        return set_str(c->codec, sizeof c->codec, key, v, err, errn);
    }
    if (!strcmp(key, "save_effort"))
    {
        if (!one_of(v, efforts))
            FAIL("save_effort must be fast, normal or slow, not '%s'", v);
        return set_str(c->save_effort, sizeof c->save_effort, key, v, err, errn);
    }
    if (!strcmp(key, "save_passes"))
        return set_int(&c->save_passes, key, v, 0, 9, err, errn);
    if (!strcmp(key, "save_mb"))
        return set_int(&c->save_mb, key, v, 0, 1 << 20, err, errn);
    if (!strcmp(key, "sounds"))
        return set_int(&c->sounds, key, v, 0, 1, err, errn);
    if (!strcmp(key, "updates"))
        return set_int(&c->updates, key, v, 0, 1, err, errn);
    if (!strcmp(key, "discard"))
        return set_int(&c->discard, key, v, 0, 1, err, errn);
    if (!strcmp(key, "shortcut"))
    {
        cb_hotkey h;
        if (!strcmp(v, "none"))
            v = "";
        if (cb_hotkey_parse(&h, v, err, errn) < 0)
            return -1;
        return set_str(c->shortcut, sizeof c->shortcut, key, v, err, errn);
    }
    if (!strcmp(key, "efficient_codec"))
    {
        static const char *const ok[] = { "hevc", "av1", "h264", NULL };
        if (!one_of(v, ok))
            FAIL("efficient_codec must be hevc, av1 or h264, not '%s'", v);
        return set_str(c->efficient_codec, sizeof c->efficient_codec, key, v, err, errn);
    }
    if (!strcmp(key, "save_codec"))
    {
        if (!one_of(v, scodecs))
            FAIL("save_codec must be hevc, av1, h264 or copy, not '%s'", v);
        return set_str(c->save_codec, sizeof c->save_codec, key, v, err, errn);
    }
    if (!strcmp(key, "save_quality"))
    {
        if (!one_of(v, qualities))
            FAIL("save_quality must be high, balanced or small, not '%s'", v);
        return set_str(c->save_quality, sizeof c->save_quality, key, v, err, errn);
    }
    if (!strcmp(key, "audio"))
    {
        if (strcmp(v, "single") && strcmp(v, "multi"))
            FAIL("audio must be single or multi, not '%s'", v);
        c->single = !strcmp(v, "single");
        return 0;
    }
    if (!strcmp(key, "audio_codec"))
    {
        if (!one_of(v, acodecs))
            FAIL("audio_codec must be aac, opus or flac, not '%s'", v);
        return set_str(c->audio_codec, sizeof c->audio_codec, key, v, err, errn);
    }
    if (!strcmp(key, "container"))
    {
        if (!one_of(v, containers))
            FAIL("container must be mp4 or mkv, not '%s'", v);
        return set_str(c->container, sizeof c->container, key, v, err, errn);
    }
    if (!strcmp(key, "name"))
    {
        if (cb_name_check(v, err, errn))
            return -1;
        return set_str(c->name, sizeof c->name, key, v, err, errn);
    }
    if (!strcmp(key, "game_folders"))
    {
        if (strcmp(v, "title") && strcmp(v, "app") && strcmp(v, "off"))
            FAIL("game_folders must be title, app or off, not '%s'", v);
        return set_str(c->game_folders, sizeof c->game_folders, key, v, err, errn);
    }
    if (!strcmp(key, "dir"))
    {
        const char *home = getenv("HOME");
        if (!home)
            home = getenv("USERPROFILE");
        char buf[1024];
        if (v[0] == '~' && (v[1] == '/' || !v[1]) && home)
            snprintf(buf, sizeof buf, "%s%s", home, v + 1);
        else
            snprintf(buf, sizeof buf, "%s", v);
        return set_str(c->dir, sizeof c->dir, key, buf, err, errn);
    }
    FAIL("unknown setting '%s'", key);
}

int cb_config_add_track(cb_config *c, const char *spec, char *err, size_t errn)
{
    char buf[320];
    if (snprintf(buf, sizeof buf, "%s", spec) >= (int)sizeof buf)
        FAIL("track is too long: %s", spec);
    char *src = strchr(buf, '=');
    if (!src)
        FAIL("track must look like name=desktop|mic|rest|app:<match>|pool:<name>, not '%s'", spec);
    *src++ = 0;
    char *match = strchr(src, ':');
    if (match)
        *match++ = 0;
    char *name = trim(buf);
    src = trim(src);
    match = match ? trim(match) : (char *)"";

    if (c->n_extra == CB_MAX_EXTRA)
        FAIL("at most %d tracks can be added", CB_MAX_EXTRA);
    cb_track_cfg *t = &c->extra[c->n_extra];
    if (!*name || strlen(name) >= sizeof t->name)
        FAIL("track names must be 1 to %zu characters: '%s'", sizeof t->name - 1, name);
    if (!strcmp(name, "mix") || !strcmp(name, "game") || !strcmp(name, "mic"))
        FAIL("the tracks mix, game and mic are always there; pick another name than '%s'", name);
    for (int i = 0; i < c->n_extra; i++)
        if (!strcmp(c->extra[i].name, name))
            FAIL("track '%s' is defined twice", name);

    if (!strcmp(src, "desktop"))
        t->source = CB_SRC_DESKTOP;
    else if (!strcmp(src, "mic"))
        t->source = CB_SRC_MIC;
    else if (!strcmp(src, "rest"))
        t->source = CB_SRC_REST;
    else if (!strcmp(src, "app"))
        t->source = CB_SRC_APP;
    else if (!strcmp(src, "pool"))
        t->source = CB_SRC_POOL;
    else
        FAIL("track '%s': unknown source '%s'", name, src);
    if (t->source == CB_SRC_POOL && !cb_pool_name_ok(match))
        FAIL("track '%s' needs a pool name of letters, digits, - or _, e.g. %s=pool:games", name,
             name);
    if (t->source == CB_SRC_APP && !*match)
        FAIL("track '%s' needs an application, e.g. %s=app:discord", name, name);
    if (strlen(match) >= sizeof t->match)
        FAIL("track '%s': match is too long", name);
    strcpy(t->name, name);
    strcpy(t->match, match);
    c->n_extra++;
    return 0;
}

int cb_config_parse(cb_config *c, const char *text, char *err, size_t errn)
{
    char line[1024], msg[256];
    for (int no = 1; *text; no++)
    {
        size_t len = strcspn(text, "\n");
        if (len >= sizeof line)
            FAIL("line %d is too long", no);
        memcpy(line, text, len);
        line[len] = 0;
        text += len + (text[len] == '\n');

        char *s = trim(line);
        if (!*s || *s == '#' || *s == ';')
            continue;
        char *eq = strchr(s, '=');
        if (!eq)
            FAIL("line %d: expected key = value", no);
        *eq = 0;
        char *key = trim(s), *val = trim(eq + 1);
        int r = strcmp(key, "track") ? cb_config_set(c, key, val, msg, sizeof msg)
                                     : cb_config_add_track(c, val, msg, sizeof msg);
        if (r)
            FAIL("line %d: %s", no, msg);
    }
    return 0;
}

int cb_config_load(cb_config *c, const char *path, int optional, char *err, size_t errn)
{
    FILE *f = fopen(path, "rb");
    if (!f)
    {
        if (optional && errno == ENOENT)
            return 0;
        FAIL("%s: %s", path, strerror(errno));
    }
    char *text = calloc(1, 65537), msg[320];
    if (!text)
    {
        fclose(f);
        FAIL("out of memory");
    }
    size_t n = fread(text, 1, 65536, f);
    int bad = ferror(f) || n == 65536;
    fclose(f);
    int r = bad ? -1 : cb_config_parse(c, text, msg, sizeof msg);
    free(text);
    if (bad)
        FAIL("%s: could not be read, or is over 64 KiB", path);
    if (r)
        FAIL("%s: %s", path, msg);
    return 0;
}

size_t cb_config_text(const cb_config *c, char *out, size_t n)
{
    static const char *const sources[] = { "desktop", "mic", "app", "rest", "", "pool" };
    size_t len = 0;
#define ADD(...) len += (size_t)snprintf(len < n ? out + len : NULL, len < n ? n - len : 0, __VA_ARGS__)
    ADD("# Trophy settings; `trophy-clips help` explains them\n"
        "seconds = %d\nmemory_mb = %d\ncodec = %s\nencoder = %s\nfps = %d\nbitrate = %d\n"
        "light = %d\nkeyint = %d\ncursor = %d\naudio_codec = %s\naudio_bitrate = %d\n",
        c->seconds, c->memory_mb, c->codec, c->encoder, c->fps, c->bitrate_kbps, c->light, c->keyint,
        c->cursor, c->audio_codec, c->audio_kbps);
    ADD("save_codec = %s\nsave_quality = %s\nsave_effort = %s\nsave_passes = %d\n"
        "save_mb = %d\ndiscard = %d\nsounds = %d\n"
        "shortcut = %s\ndir = %s\ncontainer = %s\n",
        c->save_codec, c->save_quality,
        c->save_effort, c->save_passes, c->save_mb, c->discard, c->sounds, *c->shortcut ? c->shortcut : "none", c->dir, c->container);
    if (!strcmp(c->save_codec, "copy"))
        ADD("efficient_codec = %s\n", c->efficient_codec);
    ADD("name = %s\ngame_folders = %s\n", c->name, c->game_folders);
    ADD("capture = %s\n", c->capture);
    if (!c->direct) /* likewise */
        ADD("direct = 0\n");
    if (strcmp(c->nvidia, "cuda")) /* so that the next version decides */
        ADD("nvidia = %s\n", c->nvidia);
    if (!c->updates) /* likewise, and only Windows has them */
        ADD("updates = 0\n");
    if (*c->monitor)
        ADD("monitor = %s\n", c->monitor);
    if (*c->pw_target)
        ADD("pw_target = %s\n", c->pw_target);
    ADD("audio = %s\n", c->single ? "single" : "multi");
    for (int i = 0; i < c->n_extra; i++)
    {
        const cb_track_cfg *t = &c->extra[i];
        ADD("track = %s=%s%s%s\n", t->name, sources[t->source], *t->match ? ":" : "",
            t->match);
    }
#undef ADD
    return len;
}

int cb_config_write(const cb_config *c, const char *path, char *err, size_t errn)
{
    char tmp[1024], text[8192];
    if (snprintf(tmp, sizeof tmp, "%s.new", path) >= (int)sizeof tmp)
        FAIL("%s: name too long", path);
    if (cb_config_text(c, text, sizeof text) >= sizeof text)
        FAIL("could not write %s", path);
    FILE *f = fopen(tmp, "wb");
    if (!f)
        FAIL("%s: %s", tmp, strerror(errno));
    fputs(text, f);
    int bad = ferror(f);
    if (fclose(f) || bad || cb_replace_file(tmp, path))
    {
        remove(tmp);
        FAIL("could not write %s", path);
    }
    return 0;
}

int cb_config_resolve(cb_config *c, char *err, size_t errn)
{
    int rest = 0;
    for (int i = 0; i < c->n_extra; i++)
        rest += c->extra[i].source == CB_SRC_REST;
    if (rest > 1)
        FAIL("only one track can have the source 'rest'");
    if (!*c->dir)
        FAIL("dir is empty");
    memset(c->tracks, 0, sizeof c->tracks);
    c->tracks[0] = (cb_track_cfg){ "mix", CB_SRC_ALL, "" };
    c->n_tracks = 1;
    if (c->single)
        return 0;
    c->tracks[1] = (cb_track_cfg){ "game", CB_SRC_POOL, CB_GAME_POOL };
    c->tracks[2] = (cb_track_cfg){ "mic", CB_SRC_MIC, "" };
    memcpy(c->tracks + CB_FIXED_TRACKS, c->extra, (size_t)c->n_extra * sizeof *c->extra);
    c->n_tracks = CB_FIXED_TRACKS + c->n_extra;
    return 0;
}

/* FLAC is variable; this bounds it. */
static int audio_kbps(const cb_config *c)
{
    return (strcmp(c->audio_codec, "flac") ? c->audio_kbps : 1500) * c->n_tracks;
}

/* The ring also holds up to a GOP and a second more than asked for, and encoders
 * do not hit the bitrate exactly. Too much would make clips shorter. */
static double ring_seconds(const cb_config *c)
{
    return (c->seconds + c->keyint + 1) / 0.85;
}

int cb_config_memory_mb(const cb_config *c, int video_kbps)
{
    return (int)((video_kbps + audio_kbps(c)) * 125. * ring_seconds(c) / (1 << 20)) + 1;
}

/* Bits for a pixel: 200 Mbit/s at 1440p120. With Apex Legends, which is as hard as it gets, 213 instead of 322 there
 * cost the compressed clip 0.2 points of VMAF. */
#define PLENTY 0.452

int cb_config_most_kbps(int width, int height)
{
    return width * (int64_t)height < 3840 * 1080 ? 200000 : 400000;
}

int cb_config_plenty_kbps(int width, int height, int fps)
{
    const double kbps = width * (double)height * fps * PLENTY / 1000;
    const int most = cb_config_most_kbps(width, height);
    return kbps < 40000 ? 40000 : kbps < most ? (int)kbps
                                              : most;
}

void cb_config_auto_memory(cb_config *c, int64_t total)
{
    const int64_t mb = (total >> 20) / 4;
    c->quarter_mb = (int)(mb < 512 ? 512 : lesser(mb, 1 << 20));
}


int cb_config_most_mb(const cb_config *c)
{
    if (!c->quarter_mb)
        return c->memory_mb;
    if (!c->memory_mb)
        return c->quarter_mb < 4 * 512 ? 512 : c->quarter_mb / 4;
    return (int)lesser(c->memory_mb, c->quarter_mb);
}

int cb_config_ring_mb(const cb_config *c)
{
    const int most = cb_config_most_mb(c);
    if (strcmp(c->save_codec, "copy"))
        return most > 1 ? most / 2 : most;
    /* The file gets as large, so only if somebody asked for more than the bitrate. */
    return c->memory_mb ? most : 0;
}

int cb_config_video_kbps(const cb_config *c)
{
    const bool copy = !strcmp(c->save_codec, "copy");
    int most = c->bitrate_kbps;
    if (cb_config_ring_mb(c))
    {
        double fits = cb_config_ring_mb(c) * (double)(1 << 20) / 125 / ring_seconds(c) - audio_kbps(c);
        fits = fits < 500 ? 500 : fits > 500000 ? 500000
                                                : fits;
        most = (int)fits;
    }
    if (!copy || !c->save_mb)
        return most;
    /* A clip starts at a keyframe, so it can be that much longer. The rest is
     * for the container, and for encoders that do not hit the bitrate exactly. */
    double kbps = (c->save_mb * 8000. / (c->seconds + c->keyint) - audio_kbps(c)) * 0.92;
    if (kbps < 500)
        kbps = 500;
    return kbps < most ? (int)kbps : most;
}

int cb_config_peak_kbps(const cb_config *c, int kbps)
{
    double most = kbps * 1.5;
    if (cb_config_ring_mb(c))
    {
        const double fits = cb_config_ring_mb(c) * (double)(1 << 20) / 125 / (c->seconds + c->keyint + 1) - audio_kbps(c);
        most = fits < most ? fits : most;
    }
    if (!strcmp(c->save_codec, "copy") && c->save_mb)
    {
        const double fits = c->save_mb * 8000. / (c->seconds + c->keyint) - audio_kbps(c);
        most = fits < most ? fits : most;
    }
    return most > kbps ? (int)most : kbps;
}

int64_t cb_config_card_queue(int64_t total)
{
    if (total < 1LL << 30) /* not known, or a chip in the processor, which uses the computer's memory */
        return 128 << 20;
    const int64_t part = total / 32;
    return part < 64 << 20 ? 64 << 20 : part > 256 << 20 ? 256 << 20
                                                         : part;
}

size_t cb_config_max_bytes(const cb_config *c)
{
    if (cb_config_ring_mb(c))
        return (size_t)cb_config_ring_mb(c) << 20;
    /* Twice what the bitrates predict. The ring also holds up to a GOP and a
     * second more than asked for. */
    size_t kbps = cb_config_video_kbps(c) + audio_kbps(c);
    return kbps * 125 * (c->seconds + c->keyint + 1) * 2;
}

static int matches(const char *list, const char *s)
{
    if (!s || !*s)
        return 0;
    char buf[256];
    snprintf(buf, sizeof buf, "%s", list);
    char *save = NULL;
    for (char *t = strtok_r(buf, ",", &save); t; t = strtok_r(NULL, ",", &save))
    {
        t = trim(t);
        if (*t && cb_strcasestr(s, t))
            return 1;
    }
    return 0;
}

void cb_config_load_pools(const cb_config *c, cb_pool *pools)
{
    char err[768];
    for (int i = 0; i < CB_MAX_TRACKS; i++)
    {
        cb_pool_free(&pools[i]);
        if (i < c->n_tracks && c->tracks[i].source == CB_SRC_POOL &&
            cb_pool_load(&pools[i], c->tracks[i].match, err, sizeof err))
            LOGW("track %s: %s", c->tracks[i].name, err);
    }
}

int cb_config_route(const cb_config *c, const cb_pool *pools, const char *app, const char *bin,
                    const char *node)
{
    const bool other = cb_name_no_game(app) || cb_name_no_game(bin);
    int rest = -1;
    for (int i = 0; i < c->n_tracks; i++)
    {
        const cb_track_cfg *t = &c->tracks[i];
        if (t->source == CB_SRC_ALL || t->source == CB_SRC_REST ||
            (i == 1 && t->source == CB_SRC_POOL && !pools[i].n && !other))
            rest = i;
        if (t->source == CB_SRC_APP &&
            (matches(t->match, app) || matches(t->match, bin) || matches(t->match, node)))
            return i;
        if (t->source == CB_SRC_POOL && (cb_pool_has(&pools[i], app) ||
                                         cb_pool_has(&pools[i], bin) ||
                                         cb_pool_has(&pools[i], node)))
            return i;
    }
    /* A game that nobody had to add. */
    if (!other && (cb_name_game(app) || cb_name_game(bin)))
        for (int i = 0; i < c->n_tracks; i++)
            if (c->tracks[i].source == CB_SRC_POOL && !strcmp(c->tracks[i].match, CB_GAME_POOL))
                return i;
    return rest;
}
