/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef CB_CONFIG_H
#define CB_CONFIG_H

#include "core/pool.h"

#include <stddef.h>
#include <stdint.h>

#define CB_MAX_TRACKS 9
#define CB_FIXED_TRACKS 3 /* mix, game, mic */
#define CB_MAX_EXTRA (CB_MAX_TRACKS - CB_FIXED_TRACKS)
#define CB_GAME_POOL "games"

typedef enum
{
    CB_SRC_DESKTOP, /* everything the default output plays */
    CB_SRC_MIC,     /* default input */
    CB_SRC_APP,     /* applications matching `match` */
    CB_SRC_REST,    /* applications no APP or POOL track claims */
    CB_SRC_ALL,     /* DESKTOP and MIC mixed */
    CB_SRC_POOL,    /* applications in the saved list `match`, see pool.h */
} cb_source;

typedef struct
{
    char name[32];
    cb_source source;
    /* APP: comma-separated, case-insensitive substrings of the app's name or
     * binary. POOL: the pool's name. DESKTOP/MIC: optional device node name. */
    char match[256];
} cb_track_cfg;

typedef struct
{
    int seconds;
    int max_mb;   /* memory for the buffer; 0: automatic */
    int auto_mb;  /* no setting: the most on this computer, see cb_config_auto_memory; 0: not known */
    int percent;  /* no setting: of the bitrate for clips that are compressed again; 0: all */
    int queue_mb; /* and for clips being saved or waiting for that; 0: see cb_config_queue_mb */

    char codec[16];   /* auto | h264 | hevc | av1 */
    char encoder[32]; /* auto | nvenc | vaapi | software | FFmpeg encoder name */
    char nvidia[8];   /* Windows: cuda | d3d11 | try (see trial.h), how pictures get to NVENC */
    int direct;       /* the encoder reads frames in the graphics card's memory, if it can: AMD, and Intel on Linux */
    int fps;
    int bitrate_kbps;
    int light;  /* spend less of the processor where it has to record, for a worse picture */
    int keyint; /* seconds between keyframes: the precision of a clip's start */
    int cursor;
    char capture[8];     /* Linux: auto | driver | portal */
    char monitor[32];    /* with the driver: such as DP-1; empty: the primary one */
    char pw_target[128]; /* record this PipeWire video node; skips the portal */

    char audio_codec[16]; /* aac | opus | flac */
    int audio_kbps;
    /* The layout is fixed. Track 1 has everything mixed, because video players
     * play only the first one. With `single` that is all; otherwise track 2 is
     * the game pool, track 3 the default input, and `extra` follows. */
    int single;
    cb_track_cfg extra[CB_MAX_EXTRA];
    int n_extra;
    cb_track_cfg tracks[CB_MAX_TRACKS]; /* filled in by cb_config_resolve */
    int n_tracks;

    /* How a clip is stored. Recording favours speed; saving can take its time. */
    char save_codec[8];    /* hevc | av1 | h264 | copy: keep what was recorded */
    char save_quality[12]; /* high | balanced | small */
    char save_effort[8];   /* fast | normal | slow: smaller for the same quality */
    int save_passes;       /* tries at meeting save_mb, more only if none fits; 0: automatic */
    int sounds;            /* tell by a sound that a clip was saved, or was not */
    int save_mb;           /* upper limit on the file size; 0: none */
    int discard;           /* forget what was saved, so clips do not overlap */

    char shortcut[48]; /* keys that save a clip, see hotkey.h; empty: none */
    char dir[512];
    char name[128];       /* of the file, see name.h */
    char game_folders[8]; /* one for each game, called by its title or app, or off */
    char container[8];    /* mp4 | mkv */
} cb_config;

void cb_config_defaults(cb_config *c);
/* Return 0, or -1 with a message in err. A missing file is not an error for
 * cb_config_load when `optional` is set. */
int cb_config_load(cb_config *c, const char *path, int optional, char *err, size_t errn);
/* As it would stand in the file. Returns the length it needs, like snprintf. */
size_t cb_config_text(const cb_config *c, char *out, size_t n);
/* Replaces the file. */
int cb_config_write(const cb_config *c, const char *path, char *err, size_t errn);
int cb_config_parse(cb_config *c, const char *text, char *err, size_t errn);
int cb_config_set(cb_config *c, const char *key, const char *value, char *err, size_t errn);
/* Adds a track after the fixed ones: "name=desktop", "name=mic", "name=rest", "name=app:foo,bar",
 * "name=pool:games" */
int cb_config_add_track(cb_config *c, const char *spec, char *err, size_t errn);
/* Checks the settings as a whole and lays out the tracks. */
int cb_config_resolve(cb_config *c, char *err, size_t errn);
/* The recording's video bitrate: the one set, or the best that fits into max_mb,
 * as clips that are compressed again gain from it. With `save_codec = copy` the
 * recording is the clip, so it is no higher than what keeps a full one under
 * save_mb. All need a resolved configuration. */
int cb_config_video_kbps(const cb_config *c);
/* What queue_mb means on a computer with this much memory, in bytes. */
int cb_config_queue_mb(const cb_config *c, int64_t total);
/* Bytes that frames may take in a graphics card with so much memory while they wait for the encoder: games need it. */
int64_t cb_config_card_queue(int64_t total);
/* The max_mb that gives this bitrate. */
int cb_config_memory_mb(const cb_config *c, int video_kbps);
/* From here on more hardly shows in the compressed clip: 0.75 bits per pixel. */
int cb_config_plenty_kbps(int width, int height, int fps);
/* total: the computer's memory. To be called before the two above count. */
void cb_config_auto_memory(cb_config *c, int64_t total);
/* The least of max_mb and an eighth of the computer's memory; 0: the bitrate decides */
int cb_config_ring_mb(const cb_config *c);
size_t cb_config_max_bytes(const cb_config *c);

/* Index of the track an application's audio belongs to, or -1. The first
 * matching track wins. While the game pool is empty, the game track takes
 * whatever no other track claims. What is left is only in the mix, and gets
 * that track's index. pools[i] is the loaded pool of track i. */
int cb_config_route(const cb_config *c, const cb_pool *pools, const char *app_name,
                    const char *binary, const char *node_name);
/* Loads the pool of every POOL track; pools has CB_MAX_TRACKS entries, zeroed
 * or loaded before. A pool that cannot be read is logged and left empty. */
void cb_config_load_pools(const cb_config *c, cb_pool *pools);

#endif
