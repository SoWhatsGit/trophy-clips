/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Unit tests for the parts that need neither a GPU nor a desktop. */
#include "core/config.h"
#include "core/diary.h"
#include "core/gpu.h"
#include "core/hotkey.h"
#include "core/name.h"
#include "core/os.h"
#include "core/park.h"
#include "core/ring.h"
#include "core/trial.h"
#include "core/usage.h"
#include "core/venc.h"

#include <libavutil/mathematics.h>
#include <libavutil/avutil.h>
#include <libavutil/error.h>
#include <math.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

static int failures;
#define CHECK(x) \
    do \
    { \
        if (!(x)) \
        { \
            fprintf(stderr, "%s:%d: failed: %s\n", __FILE__, __LINE__, #x); \
            failures++; \
        } \
    } while (0)

static void push(cb_ring *r, int stream, int64_t pts, int rate, bool key, int size)
{
    AVPacket *p = av_packet_alloc();
    if (!p || av_new_packet(p, size) < 0)
        abort();
    p->stream_index = stream;
    p->pts = p->dts = pts;
    p->time_base = (AVRational){ 1, rate };
    p->flags = key ? AV_PKT_FLAG_KEY : 0;
    CHECK(cb_ring_push(r, p) == 0);
    av_packet_free(&p);
}

/* 10 fps, a keyframe each second, and 20 ms audio packets */
static void fill(cb_ring *r, int seconds, int size)
{
    for (int f = 0; f < seconds * 10; f++)
    {
        for (int a = 0; a < 5; a++)
            push(r, 1, (f * 5 + a) * 960, 48000, true, 10);
        push(r, 0, f, 10, f % 10 == 0, size);
    }
}

static int wrong_bytes(const cb_snapshot *s)
{
    int wrong = 0;
    for (int i = 0; i < s->n; i++)
        for (int k = 0; k < s->pkts[i]->size + AV_INPUT_BUFFER_PADDING_SIZE; k++)
            wrong += s->pkts[i]->data[k] != (k < s->pkts[i]->size ? (uint8_t)(i * 31 + k * 7 + k / 251) : 0);
    return wrong;
}

static void free_context(void *opaque, uint8_t *data)
{
    AVCodecContext *x = (AVCodecContext *)data;
    avcodec_free_context(&x);
}

/* Clips on the drive come back as they were, also after Trophy ended, and also in part. */
static void test_park(void)
{
    cb_snapshot s, back;
    cb_clip_about a = { .name = "Some Game \xc3\xbc", .folder = "Some Game", .max_bytes = 25000000, .codec = "av1", .quality = "small", .effort = "slow", .passes = 3, .n_st = 2 }, b;
    atomic_bool stop = true;
    cb_park *park = NULL;
    char path[4][1200];
#ifdef _WIN32
    _putenv_s("TROPHY_HOME", "test_park.tmp");
#else
    setenv("XDG_CACHE_HOME", "/proc/self/cwd/test_park.tmp", 1); /* only absolute ones count */
#endif
    /* This damages and deletes files, so never in the user's own folder, where clips may be waiting. */
    char cache[1000];
    cb_cache_dir(cache, sizeof cache);
    CHECK(strstr(cache, "test_park.tmp"));
    if (!strstr(cache, "test_park.tmp"))
        return;
    AVCodecContext *v = avcodec_alloc_context3(NULL), *sound = avcodec_alloc_context3(NULL);
    v->codec_type = AVMEDIA_TYPE_VIDEO;
    v->codec_id = AV_CODEC_ID_HEVC;
    v->width = 2560;
    v->height = 1440;
    v->pix_fmt = AV_PIX_FMT_NV12;
    v->colorspace = AVCOL_SPC_BT709;
    v->framerate = (AVRational){ 10, 1 };
    v->time_base = (AVRational){ 1, 10 };
    v->extradata = av_mallocz(5 + AV_INPUT_BUFFER_PADDING_SIZE);
    memcpy(v->extradata, "extra", v->extradata_size = 5);
    sound->codec_type = AVMEDIA_TYPE_AUDIO;
    sound->codec_id = AV_CODEC_ID_AAC;
    sound->sample_fmt = AV_SAMPLE_FMT_FLTP;
    sound->sample_rate = 48000;
    sound->time_base = (AVRational){ 1, 48000 };
    av_channel_layout_default(&sound->ch_layout, 2);
    a.st[0].title = "video";
    a.st[1] = (cb_mux_stream){ sound, "mix" };
    AVBufferRef *about = av_buffer_create((uint8_t *)v, sizeof *v, free_context, NULL, AV_BUFFER_FLAG_READONLY);

    cb_ring *r = cb_ring_new(60 * 1000000, 1 << 30);
    fill(r, 20, 100000); /* more than one piece */
    CHECK(cb_ring_snapshot(r, 60 * 1000000, CB_RING_ALL, &s) == 0);
    cb_ring_free(&r);
    int64_t bytes = 0;
    for (int i = 0; i < s.n; i++)
    {
        AVPacket *p = s.pkts[i];
        CHECK(av_packet_make_writable(p) == 0);
        for (int k = 0; k < p->size; k++)
            p->data[k] = (uint8_t)(i * 31 + k * 7 + k / 251);
        memset(p->data + p->size, 0, AV_INPUT_BUFFER_PADDING_SIZE);
        if (!p->stream_index)
            p->opaque_ref = av_buffer_ref(about);
        bytes += p->size;
    }
    av_buffer_unref(&about);
    CHECK(bytes > 10 << 20);

    /* `dir` is a file: only the cache folder is left */
    CHECK(cb_park_write(&s, &a, "test_core.nowhere", &stop, &park) == AVERROR_EXIT && !park);
    CHECK(cb_park_find("test_core.nowhere", path, 4) == 0);
    stop = false;
    CHECK(cb_park_write(&s, &a, "test_core.nowhere", &stop, &park) == 0 && park);
    if (!park)
        return;
    cb_park_let_go(&s);
    CHECK(!s.pkts[0]->buf && cb_park_read(&s, park) == 0 && wrong_bytes(&s) == 0);

    /* Trophy ends, and starts again */
    cb_park_leave(&park);
    CHECK(cb_park_find("test_core.nowhere", path, 4) == 1);
    CHECK(cb_park_open(path[0], &back, &b, &park) == 0);
    CHECK(!strcmp(b.name, a.name) && !strcmp(b.folder, a.folder) && b.max_bytes == a.max_bytes && b.n_st == 2);
    CHECK(!strcmp(b.codec, "av1") && !strcmp(b.quality, "small") && !strcmp(b.effort, "slow") && b.passes == 3);
    CHECK(!strcmp(b.st[1].title, "mix") && b.st[1].enc->sample_rate == 48000 && b.st[1].enc->ch_layout.nb_channels == 2);
    CHECK(back.n == s.n && back.start == s.start && back.end_us == s.end_us);
    const AVCodecContext *x = cb_snapshot_enc(&back);
    CHECK(x && x->width == 2560 && x->codec_id == AV_CODEC_ID_HEVC && x->pix_fmt == AV_PIX_FMT_NV12 && x->framerate.num == 10);
    CHECK(x && x->extradata_size == 5 && !memcmp(x->extradata, "extra", 5));
    CHECK(cb_park_try(park) == 0 && cb_park_read(&back, park) == 0 && wrong_bytes(&back) == 0);
    int differ = 0;
    for (int i = 0; i < s.n; i++)
        differ += s.pkts[i]->pts != back.pkts[i]->pts || s.pkts[i]->flags != back.pkts[i]->flags ||
                  s.pkts[i]->stream_index != back.pkts[i]->stream_index || s.pkts[i]->duration != back.pkts[i]->duration;
    CHECK(differ == 0);
    cb_snapshot_free(&back);
    cb_park_leave(&park);

    /* the power went off while it was written: what is there counts */
    FILE *f = fopen(path[0], "rb");
    char *all = malloc((size_t)bytes);
    size_t half = f && all ? fread(all, 1, (size_t)bytes / 2, f) : 0;
    if (f)
        fclose(f);
    remove(path[0]);
    CHECK((f = fopen(path[0], "wb")) && fwrite(all, 1, half, f) == half);
    if (f)
        fclose(f);
    CHECK(cb_park_open(path[0], &back, &b, &park) == 0);
    CHECK(cb_park_try(park) == 1 && cb_park_crashes(park) == 0 && cb_park_read(&back, park) == 0);
    CHECK(back.n > s.n / 3 && back.n < s.n * 2 / 3 && wrong_bytes(&back) == 0);
    cb_snapshot_free(&back);
    cb_park_leave(&park);
#if !defined _WIN32 && !defined __SANITIZE_ADDRESS__
    /* a crash counts as one, being killed does not, nor does one when that clip is done with */
    static const int how[] = { SIGKILL, SIGSEGV, SIGKILL, SIGABRT, 0 };
    for (int i = 0, crashes = 0; i < 5; i++)
    {
        fflush(NULL);
        const pid_t child = fork();
        if (!child)
        {
            const intptr_t log = cb_append_open("/dev/null");
            cb_crash_log(log, "test");
            if (cb_park_open(path[0], &back, &b, &park) < 0 || cb_park_try(park) != 2 + i || cb_park_crashes(park) != crashes)
                _exit(9);
            if (!how[i])
                cb_park_leave(&park);
            if (how[i] == SIGABRT)
                abort();
            raise(how[i] ? how[i] : SIGSEGV);
            _exit(8);
        }
        int status = 0;
        CHECK(child > 0 && waitpid(child, &status, 0) == child && WIFSIGNALED(status));
        crashes += how[i] == SIGSEGV || how[i] == SIGABRT;
        CHECK(cb_park_open(path[0], &back, &b, &park) == 0 && cb_park_crashes(park) == crashes);
        cb_snapshot_free(&back);
        cb_park_leave(&park);
    }
#endif
    /* or right at the beginning: gone */
    CHECK((f = fopen(path[0], "wb")) && fwrite(all, 1, 1000, f) == 1000);
    if (f)
        fclose(f);
    CHECK(cb_park_open(path[0], &back, &b, &park) == AVERROR_INVALIDDATA && !cb_exists(path[0]));
    free(all);

    /* next to the clips, where there is room; and found after somebody has chosen another folder for them */
    const char *const queue = "test_park.tmp/clips/" CB_PARK_QUEUE;
    CHECK(cb_mkdir_p("test_park.tmp/clips") == 0 && cb_mkdir_p("test_park.tmp/full") == 0);
    CHECK(cb_park_write(&s, &a, "test_park.tmp/clips", &stop, &park) == 0 && park);
    CHECK(cb_park_find("test_park.tmp/clips", path, 4) == 1 && !strncmp(path[0], queue, strlen(queue)));
    cb_park_leave(&park);
    CHECK(cb_park_find("test_park.tmp/other", path, 4) == 1 && !strncmp(path[0], queue, strlen(queue)));
    CHECK(cb_park_open(path[0], &back, &b, &park) == 0 && cb_park_read(&back, park) == 0 && wrong_bytes(&back) == 0);
    cb_snapshot_free(&back);
    cb_park_done(&park);
    CHECK(!cb_exists(queue) && cb_exists("test_park.tmp/clips")); /* it was the last one */
    /* that folder cannot be: the cache folder takes it */
    CHECK((f = fopen("test_park.tmp/full/" CB_PARK_QUEUE, "wb")) && !fclose(f));
    CHECK(cb_park_write(&s, &a, "test_park.tmp/full", &stop, &park) == 0 && park);
    CHECK(cb_park_find("test_park.tmp/full", path, 4) == 1 && !strstr(path[0], CB_PARK_QUEUE));
    cb_park_done(&park);
    CHECK(cb_park_find("test_park.tmp/full", path, 4) == 0);
    remove("test_park.tmp/full/" CB_PARK_QUEUE);
    cb_snapshot_free(&s);
    avcodec_free_context(&sound);

    cb_config c;
    cb_config_defaults(&c);
    CHECK(cb_config_most_mb(&c) == 0 && cb_config_ring_mb(&c) == 0); /* the computer's memory is not known */
    cb_config_auto_memory(&c, 64LL << 30);
    CHECK(cb_config_most_mb(&c) == 4096 && cb_config_ring_mb(&c) == 2048);
    cb_config_auto_memory(&c, 4LL << 30); /* a sixteenth would be too little for anything */
    CHECK(cb_config_most_mb(&c) == 512);
    cb_config_auto_memory(&c, 64LL << 30);
    c.memory_mb = 4000;
    CHECK(cb_config_most_mb(&c) == 4000 && cb_config_ring_mb(&c) == 2000);
    cb_config_auto_memory(&c, 8LL << 30); /* never more than a quarter of the computer's */
    CHECK(cb_config_most_mb(&c) == 2048 && cb_config_ring_mb(&c) == 1024);
    strcpy(c.save_codec, "copy"); /* nothing waits there */
    CHECK(cb_config_ring_mb(&c) == 2048);
    c.memory_mb = 0;
    CHECK(cb_config_ring_mb(&c) == 0);
    CHECK(cb_config_card_queue(16LL << 30) == 256 << 20 && cb_config_card_queue(4LL << 30) == 128 << 20);
    CHECK(cb_config_card_queue(1LL << 30) == 64 << 20 && cb_config_card_queue(0) == 128 << 20);
}

/* data/programs.txt: each name once, and found where it is. */
static void test_programs(void)
{
    CHECK(cb_name_game("CS2.exe") && cb_name_game("hl") && cb_name_game("Quake Champions") && !cb_name_game("hl3"));
    CHECK(!cb_name_game("cs264") && !cb_name_game("") && !cb_name_game(NULL) && !cb_name_game("[games]") && !cb_name_game("cod # Call of Duty"));
    CHECK(cb_name_no_game("obs64.exe") && cb_name_no_game("obs") && cb_name_no_game("gimp-3.0") && cb_name_no_game("firefox-bin"));
    CHECK(cb_name_no_game("ts3client_win64.exe") && cb_name_no_game("ZOOM") && cb_name_no_game("LEDKeeper2.exe"));
    CHECK(!cb_name_no_game("zoomer") && !cb_name_no_game("cs2") && !cb_name_no_game("") && !cb_name_no_game("[not games]"));
    char path[1024], line[400], seen[400][CB_APP_NAME];
    int n = 0, games = -1;
    snprintf(path, sizeof path, "%s", __FILE__);
    char *dir = strstr(path, "tests/test_core.c");
    if (!dir)
        return;
    strcpy(dir, "data/programs.txt");
    FILE *f = fopen(path, "r");
    if (!f)
        return; /* the program is somewhere else than its source */
    while (fgets(line, sizeof line, f))
    {
        line[strcspn(line, "#\r\n")] = 0;
        size_t k = strlen(line);
        while (k && line[k - 1] == ' ')
            line[--k] = 0;
        if (*line == '[')
            games = !strcmp(line, "[games]");
        if (!k || *line == '[')
            continue;
        CHECK(games >= 0 && k < CB_APP_NAME && n < 400);
        CHECK(cb_name_game(line) == (games == 1) && cb_name_no_game(line) == !games);
        for (int i = 0; i < n; i++)
            CHECK(strcasecmp(seen[i], line));
        snprintf(seen[n++], CB_APP_NAME, "%s", line);
    }
    fclose(f);
    CHECK(n > 140);
}

/* What leaves the ring goes back to the system, also between packets that stay. */
static void test_ring_memory(void)
{
    cb_load before, full, still;
    cb_load_now(&before);
    cb_ring *r = cb_ring_new(10 * 1000000, 1 << 30);
    for (int i = 0; i < 600; i++)
    {
        push(r, 0, i, 30, i % 30 == 0, 300000 + i * 7919 % 400000);
        push(r, 1, i * 1600, 48000, true, 300 + i % 200);
    }
    cb_load_now(&full);
    CHECK(full.mine - before.mine > 100000000);
    for (int i = 600; i < 1200; i++)
    {
        push(r, 0, i, 30, i % 30 == 0, 20);
        push(r, 1, i * 1600, 48000, true, 300 + i % 200);
    }
    cb_load_now(&still);
#ifndef __SANITIZE_ADDRESS__ /* which holds on to what the test itself has freed */
    CHECK(still.mine - before.mine < 30000000);
#endif
    cb_ring_free(&r);
}

static void test_ring(void)
{
    cb_snapshot s;
    cb_ring_stats st;
    cb_ring *r = cb_ring_new(10 * 1000000, 1 << 30);
    CHECK(cb_ring_snapshot(r, 1000000, CB_RING_ALL, &s) == AVERROR(EAGAIN));
    push(r, 0, 0, 10, false, 5); /* no keyframe yet: nothing decodable */
    CHECK(cb_ring_snapshot(r, 1000000, CB_RING_ALL, &s) == AVERROR(EAGAIN));
    cb_ring_free(&r);

    r = cb_ring_new(10 * 1000000, 1 << 30);
    fill(r, 100, 1000);
    cb_ring_get_stats(r, &st);
    CHECK(st.duration_us == 10 * 1000000);
    CHECK(st.bytes < 14 * 10 * 1050); /* old data really is dropped */

    /* newest frame is 99.9 s, so the last 10 s start at the 89 s keyframe */
    CHECK(cb_ring_snapshot(r, 10 * 1000000, CB_RING_ALL, &s) == 0);
    CHECK(s.start == 890 && s.start_tb.den == 10);
    int video = 0, audio = 0;
    int64_t first_audio = INT64_MAX;
    for (int i = 0; i < s.n; i++)
    {
        if (s.pkts[i]->stream_index == 0)
        {
            if (!video++)
                CHECK(s.pkts[i]->flags & AV_PKT_FLAG_KEY);
        }
        else
        {
            audio++;
            if (s.pkts[i]->pts < first_audio)
                first_audio = s.pkts[i]->pts;
        }
    }
    CHECK(video == 110);
    /* the audio pushed just before that keyframe belongs to the clip too, and
     * the decoders get 160 ms more */
    CHECK(first_audio == 89 * 48000 - 8 * 960);
    CHECK(audio == 558);

    /* a snapshot survives the buffer moving on, and going away */
    AVPacket *p = s.pkts[0];
    int size = p->size;
    fill(r, 1, 1000);
    cb_ring_free(&r);
    CHECK(p->size == size && p->data);
    cb_snapshot_free(&s);

    /* short saves, and asking for more than there is */
    r = cb_ring_new(60 * 1000000, 1 << 30);
    fill(r, 5, 100);
    CHECK(cb_ring_snapshot(r, 1 * 1000000, CB_RING_ALL, &s) == 0 && s.start == 30);
    cb_snapshot_free(&s);
    CHECK(cb_ring_snapshot(r, 60 * 1000000, CB_RING_ALL, &s) == 0 && s.start == 0);
    cb_snapshot_free(&s);
    cb_ring_free(&r);

    /* discarding keeps the unfinished group of pictures, and recording goes on */
    r = cb_ring_new(60 * 1000000, 1 << 30);
    fill(r, 5, 100);
    CHECK(cb_ring_snapshot(r, 60 * 1000000, CB_RING_ALL, &s) == 0);
    push(r, 0, 50, 10, true, 100);
    cb_ring_discard(r, &s);
    cb_snapshot_free(&s);
    CHECK(cb_ring_snapshot(r, 60 * 1000000, CB_RING_ALL, &s) == 0 && s.start == 40);
    cb_snapshot_free(&s);
    cb_ring_free(&r);

    /* with an end, clips follow each other without a gap or a repeated frame */
    r = cb_ring_new(60 * 1000000, 1 << 30);
    fill(r, 5, 100);
    CHECK(cb_ring_wait_key(r, 4500000, 2, 0) == CB_RING_ALL);
    CHECK(cb_ring_wait_key(r, 3000000, 2, 0) == 3000000);
    CHECK(cb_ring_snapshot(r, 60 * 1000000, 3000000, &s) == 0 && s.start == 0);
    for (int i = 0; i < s.n; i++)
        CHECK(av_rescale_q(s.pkts[i]->pts, s.pkts[i]->time_base, AV_TIME_BASE_Q) < 3000000);
    cb_ring_discard(r, &s);
    cb_snapshot_free(&s);
    CHECK(cb_ring_snapshot(r, 60 * 1000000, CB_RING_ALL, &s) == 0 && s.start == 30);
    cb_snapshot_free(&s);
    cb_ring_free(&r);

    /* if a cut is not possible they overlap, and sound that is late is not lost */
    r = cb_ring_new(60 * 1000000, 1 << 30);
    fill(r, 4, 100);
    for (int f = 40; f < 65; f++)
        push(r, 0, f, 10, f % 10 == 0, 100);
    CHECK(cb_ring_wait_key(r, 5000000, 2, 0) == CB_RING_ALL);
    CHECK(cb_ring_snapshot(r, 60 * 1000000, CB_RING_ALL, &s) == 0);
    cb_ring_discard(r, &s);
    cb_snapshot_free(&s);
    CHECK(cb_ring_snapshot(r, 60 * 1000000, CB_RING_ALL, &s) == 0 && s.start == 30);
    cb_snapshot_free(&s);
    cb_ring_free(&r);

    /* the byte limit wins over the duration */
    r = cb_ring_new(60 * 1000000, 100 * 1000);
    fill(r, 60, 1000);
    cb_ring_get_stats(r, &st);
    CHECK(st.bytes <= 100 * 1000 + 11 * 1050);
    CHECK(cb_ring_snapshot(r, 60 * 1000000, CB_RING_ALL, &s) == 0);
    CHECK(s.pkts[0] != NULL);
    cb_snapshot_free(&s);
    cb_ring_free(&r);
}

static void test_pool(void)
{
    char err[768];
    cb_pool p = { 0 };
#ifdef _WIN32
    _putenv_s("TROPHY_HOME", "test_pools.tmp/trophy-clips");
#else
    setenv("XDG_CONFIG_HOME", "/proc/self/cwd/test_pools.tmp", 1);
#endif
    CHECK(cb_pool_load(&p, "games", err, sizeof err) == 0 && p.n == 0);
    CHECK(cb_pool_add(&p, " Rust ", err, sizeof err) == 1);
    CHECK(cb_pool_add(&p, "rust", err, sizeof err) == 0);
    CHECK(cb_pool_add(&p, "Hades II.exe", err, sizeof err) == 1);
    CHECK(cb_pool_add(&p, "", err, sizeof err) == -1);
    CHECK(cb_pool_add(&p, "a\nb", err, sizeof err) == -1);
    CHECK(cb_pool_save(&p, err, sizeof err) == 0);
    CHECK(cb_pool_load(&p, "games", err, sizeof err) == 0 && p.n == 2);

    cb_config c;
    cb_pool pools[CB_MAX_TRACKS] = { 0 };
    cb_config_defaults(&c);
    CHECK(cb_config_parse(&c, "track=voice=app:discord", err, sizeof err) == 0);
    CHECK(cb_config_resolve(&c, err, sizeof err) == 0);
    cb_config_load_pools(&c, pools);
    CHECK(cb_config_route(&c, pools, "SDL Application", "RUST", "x") == 1);
    CHECK(cb_config_route(&c, pools, "hades ii.exe", "wine64-preloader", "x") == 1);
    CHECK(cb_config_route(&c, pools, "RustDesk", "rustdesk", "x") == 0); /* whole names only; just the mix */
    CHECK(cb_config_route(&c, pools, "x", "Discord", "x") == 3);
    CHECK(cb_pool_remove(&p, "RUST") == 1 && cb_pool_remove(&p, "rust") == 0 && p.n == 1);
    CHECK(!strcmp(p.apps[0], "Hades II.exe"));
    CHECK(cb_pool_load(&p, "../evil", err, sizeof err) == -1);
    c.n_tracks = 0;
    CHECK(cb_config_parse(&c, "track=more=pool:../evil", err, sizeof err) == -1);
    cb_config_load_pools(&c, pools);
    cb_pool_free(&p);

    CHECK(!strcmp(cb_app_identity("SDL Application", "factorio", "n"), "factorio"));
    CHECK(!strcmp(cb_app_identity("Hades II.exe", "wine64-preloader", "n"), "Hades II.exe"));
    CHECK(!strcmp(cb_app_identity("", "", "node"), "node"));
    remove("test_pools.tmp/trophy-clips/pools/games");
    remove("test_pools.tmp/trophy-clips/pools");
    remove("test_pools.tmp/trophy-clips");
    remove("test_pools.tmp");
}

static void test_holes(void)
{
    AVPacket *p[3];
    for (int i = 0; i < 3; i++)
    {
        p[i] = av_packet_alloc();
        p[i]->pts = i;
        p[i]->duration = 1;
        p[i]->time_base = (AVRational){ 1, 120 };
    }
    cb_snapshot s = { .pkts = p, .n = 3 };
    CHECK(cb_snapshot_missing_us(&s) == 0);
    p[2]->pts = 3;
    CHECK(cb_snapshot_missing_us(&s) == 8333);
    p[2]->stream_index = 1; /* sound does not count */
    CHECK(cb_snapshot_missing_us(&s) == 0);
    s.n = 0;
    CHECK(cb_snapshot_missing_us(&s) == 0);
    for (int i = 0; i < 3; i++)
        av_packet_free(&p[i]);
}

static void test_config(void)
{
    static const cb_pool pools[CB_MAX_TRACKS];
    cb_config c;
    char err[256];
    cb_config_defaults(&c);
    CHECK(cb_config_parse(&c, "# comment\n\nseconds = 30\n codec=hevc \ntrack = music = app:spotify\n"
                              "track = voice=app: Discord , mumble\ntrack=others=rest",
                          err, sizeof err) == 0);
    CHECK(c.seconds == 30 && !strcmp(c.codec, "hevc") && c.n_extra == 3);
    CHECK(cb_config_resolve(&c, err, sizeof err) == 0 && c.n_tracks == 6);
    CHECK(c.tracks[0].source == CB_SRC_ALL && c.tracks[1].source == CB_SRC_POOL &&
          c.tracks[2].source == CB_SRC_MIC);
    CHECK(cb_config_route(&c, pools, "WEBRTC VoiceEngine", "Discord", "x") == 4);
    CHECK(cb_config_route(&c, pools, "Mumble", NULL, NULL) == 4);
    CHECK(cb_config_route(&c, pools, "SomeGame", "game.exe", "") == 5);
    /* without a `rest` track an empty game pool takes the unclaimed ones */
    c.n_extra = 2;
    CHECK(cb_config_resolve(&c, err, sizeof err) == 0 && c.n_tracks == 5);
    CHECK(cb_config_route(&c, pools, "SomeGame", "game.exe", "") == 1);
    CHECK(cb_config_route(&c, pools, "Media Player", "Microsoft.Media.Player.exe", "") == 0); /* no games, so only in the mix */
    CHECK(cb_config_route(&c, pools, "Firefox", "firefox-bin", "") == 0);
    CHECK(cb_config_route(&c, pools, "Discord", "", "") == 4);
    CHECK(cb_config_route(&c, pools, "Adobe After Effects 2023", "AfterFX.exe", "") == 0);
    /* with games in the pool, only those that are known besides */
    cb_pool some[CB_MAX_TRACKS] = { 0 };
    CHECK(cb_pool_add(&some[1], "MyGame", err, sizeof err) == 1 && cb_pool_add(&some[1], "krita", err, sizeof err) == 1);
    CHECK(cb_config_route(&c, some, "SomeGame", "game.exe", "") == 0);
    CHECK(cb_config_route(&c, some, "Call of Duty", "cod.exe", "") == 1);
    CHECK(cb_config_route(&c, some, "r5apex.exe", "wine64-preloader", "") == 1);
    CHECK(cb_config_route(&c, some, "Apex Legends", "wine64-preloader", "") == 1);
    CHECK(cb_config_route(&c, some, "Krita", "krita", "") == 1); /* somebody wants it there */
    CHECK(cb_config_route(&c, some, "Firefox", "firefox", "") == 0);
    cb_pool_free(&some[1]);
    c.single = 1;
    CHECK(cb_config_resolve(&c, err, sizeof err) == 0 && c.n_tracks == 1);
    CHECK(c.tracks[0].source == CB_SRC_ALL);

    /* what the GUI writes reads back the same */
    cb_config d;
    c.n_extra = 3;
    c.save_mb = 25;
    c.sounds = 0;
    c.save_passes = 3;
    c.light = 1;
    strcpy(c.nvidia, "d3d11");
    c.direct = 0;
    c.updates = 0;
    strcpy(c.save_effort, "slow");
    strcpy(c.name, "{app} {day}");
    strcpy(c.game_folders, "app");
    CHECK(cb_config_write(&c, "test_config.tmp", err, sizeof err) == 0);
    cb_config_defaults(&d);
    CHECK(cb_config_load(&d, "test_config.tmp", 0, err, sizeof err) == 0);
    CHECK(d.seconds == c.seconds && d.save_mb == 25 && d.save_passes == 3 && d.light == 1 && !d.sounds && !strcmp(d.save_effort, "slow") && !strcmp(d.dir, c.dir) && d.n_extra == 3 && d.single);
    CHECK(!strcmp(d.nvidia, "d3d11") && !d.direct && !d.updates);
    CHECK(!strcmp(d.name, "{app} {day}") && !strcmp(d.game_folders, "app"));
    CHECK(!memcmp(&d.extra[1], &c.extra[1], sizeof d.extra[1]));
    remove("test_config.tmp");

    /* clang-format off */
    static const char *const bad[] = {
        "seconds=0", "seconds=abc", "seconds", "nonsense=1", "codec=vp8", "track=x",
        "track=x=app", "track=x=foo", "track==rest", "track=a=rest\ntrack=a=desktop", "track=mic=mic", "track=mix=desktop",
        "audio=stereo",
        "container=avi", "name=", "name=a/b", "name={foo}", "game_folders=1", "save_effort=huge", "save_passes=10", "light=2", "nvidia=opencl", "updates=2", "direct=2", "fps=99999999999999999999",
    };
    /* clang-format on */
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++)
    {
        cb_config_defaults(&c);
        err[0] = 0;
        CHECK(cb_config_parse(&c, bad[i], err, sizeof err) == -1 && err[0]);
    }
    cb_config_defaults(&c);
    CHECK(cb_config_parse(&c, "track=a=rest\ntrack=b=rest", err, sizeof err) == 0);
    CHECK(cb_config_resolve(&c, err, sizeof err) == -1);
}

/* When the recording is the clip, its bitrate follows from the size limit. */
static void test_bitrate(void)
{
    cb_config c;
    char err[256];
    cb_config_defaults(&c);
    c.seconds = 120;
    c.save_mb = 240;
    CHECK(cb_config_resolve(&c, err, sizeof err) == 0);
    CHECK(cb_config_video_kbps(&c) == c.bitrate_kbps); /* it is compressed again */
    strcpy(c.save_codec, "copy");
    int kbps = cb_config_video_kbps(&c);
    double mb = (kbps + c.audio_kbps * c.n_tracks) * 125. * (c.seconds + c.keyint) / 1e6;
    CHECK(mb < 240 && mb > 210);
    c.bitrate_kbps = 8000; /* what was set by hand still is the most */
    CHECK(cb_config_video_kbps(&c) == 8000);
    c.save_mb = 0;
    CHECK(cb_config_video_kbps(&c) == 8000);
    c.save_mb = 1; /* hopeless, but never zero or less */
    CHECK(cb_config_video_kbps(&c) == 500);

    /* Memory decides, but not over the size of an instant clip. */
    cb_config_defaults(&c);
    c.seconds = 90;
    c.memory_mb = 4000;
    CHECK(cb_config_resolve(&c, err, sizeof err) == 0);
    kbps = cb_config_video_kbps(&c);
    CHECK(kbps > 130000 && kbps < 160000);
    mb = (kbps + c.audio_kbps * c.n_tracks) * 125. * (c.seconds + c.keyint + 1) / (1 << 20);
    CHECK(mb < 1750 && cb_config_max_bytes(&c) == (size_t)2000 << 20);
    CHECK(abs(cb_config_memory_mb(&c, kbps) - 2000) <= 1);
    c.memory_mb = 200; /* less of everything, but no shorter */
    CHECK(cb_config_video_kbps(&c) < 8000 && cb_config_video_kbps(&c) > 5000);
    c.memory_mb = 2000;
    strcpy(c.save_codec, "copy"); /* all of it, and without a number the bitrate */
    CHECK(cb_config_video_kbps(&c) == kbps);
    c.memory_mb = 0;
    CHECK(cb_config_video_kbps(&c) == c.bitrate_kbps);

    /* Nothing set: what looks almost lossless, or fits into half of a sixteenth of the memory. */
    CHECK(abs(cb_config_plenty_kbps(2560, 1440, 120) - 200000) < 1000 && cb_config_plenty_kbps(2560, 1440, 240) == 200000);
    CHECK(cb_config_most_kbps(2560, 1440) == 200000 && cb_config_most_kbps(2560, 1600) == 200000);
    CHECK(cb_config_most_kbps(2560, 1080) == 200000 && cb_config_most_kbps(3840, 2160) == 400000);
    CHECK(cb_config_most_kbps(3440, 1440) == 400000 && cb_config_most_kbps(3840, 1080) == 400000);
    CHECK(cb_config_plenty_kbps(1280, 720, 30) == 40000 && cb_config_plenty_kbps(3840, 2160, 120) == 400000);
    cb_config_auto_memory(&c, 8LL << 30);
    CHECK(cb_config_ring_mb(&c) == 0 && cb_config_video_kbps(&c) == c.bitrate_kbps); /* not for instant clips */
    strcpy(c.save_codec, "hevc");
    CHECK(cb_config_ring_mb(&c) == 256 && cb_config_max_bytes(&c) == (size_t)1 << 28);
    CHECK(cb_config_video_kbps(&c) > 15000 && cb_config_video_kbps(&c) < 20000);
    cb_config_auto_memory(&c, 64LL << 30);
    CHECK(cb_config_ring_mb(&c) == 2048 && cb_config_video_kbps(&c) > 130000);

    /* What older versions wrote: the first was for the recording alone. */
    CHECK(cb_config_set(&c, "max_mb", "700", err, sizeof err) == 0 && cb_config_set(&c, "queue_mb", "300", err, sizeof err) == 0);
    CHECK(c.memory_mb == 1400);
    strcpy(c.save_codec, "copy");
    char text[4000];
    strcpy(c.efficient_codec, "av1");
    cb_config_text(&c, text, sizeof text);
    CHECK(strstr(text, "\nefficient_codec = av1\n") != NULL);
    CHECK(strstr(text, "\nmemory_mb = 1400\n") && !strstr(text, "max_mb") && !strstr(text, "queue_mb"));
    CHECK(cb_config_set(&c, "efficient_codec", "copy", err, sizeof err) != 0);
    c.save_mb = 100;
    CHECK(cb_config_video_kbps(&c) < 9000);

    /* A peak that lasts leaves room for the whole clip, and never is below the aim. */
    cb_config_defaults(&c);
    cb_config_resolve(&c, err, sizeof err);
    CHECK(cb_config_peak_kbps(&c, 10000) == 15000);
    cb_config_auto_memory(&c, 34000000000);
    c.seconds = 30;
    kbps = cb_config_video_kbps(&c);
    const int peak = cb_config_peak_kbps(&c, kbps);
    CHECK(peak > kbps && peak < kbps * 5 / 4 && cb_config_peak_kbps(&c, kbps / 2) == kbps / 2 * 3 / 2);
    CHECK((peak + 480) * 125. * (c.seconds + c.keyint + 1) <= (double)cb_config_max_bytes(&c));
    strcpy(c.save_codec, "copy");
    c.save_mb = 50;
    kbps = cb_config_video_kbps(&c);
    CHECK(cb_config_peak_kbps(&c, kbps) >= kbps && (cb_config_peak_kbps(&c, kbps) + 480) / 8000. * (c.seconds + c.keyint) <= 50);

    /* An eighth of the threads, but all the small cores up to a quarter. */
    CHECK(cb_saving_threads(4, 0) == 1 && cb_saving_threads(8, 0) == 2 && cb_saving_threads(16, 0) == 2 && cb_saving_threads(32, 0) == 4);
    CHECK(cb_saving_threads(20, 4) == 4 && cb_saving_threads(32, 16) == 8 && cb_saving_threads(16, 8) == 4 && cb_saving_threads(12, 8) == 3);
}

static void test_hotkey(void)
{
    static const struct
    {
        const char *in, *xdg;
    } good[] = {
        { "Alt+`", "ALT+grave" },
        { "ctrl+shift+f9", "CTRL+SHIFT+F9" },
        { "Meta+S", "LOGO+s" },
        { "F12", "F12" },
        { "Ctrl+Alt+PgUp", "CTRL+ALT+Prior" },
        { "Alt+-", "ALT+minus" },
        { "Print", "Print" },
    };
    static const char *const bad[] = { "S", "Shift+S", "Alt+", "Alt", "F25", "Ctrl+Foo", "+" };
    char err[200], out[64];
    cb_hotkey h;
    for (size_t i = 0; i < sizeof good / sizeof *good; i++)
    {
        CHECK(cb_hotkey_parse(&h, good[i].in, err, sizeof err) == 1);
        cb_hotkey_xdg(&h, out, sizeof out);
        CHECK(!strcmp(out, good[i].xdg));
    }
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++)
        CHECK(cb_hotkey_parse(&h, bad[i], err, sizeof err) == -1);
    CHECK(cb_hotkey_parse(&h, "", err, sizeof err) == 0);
}

static void check_name(const char *pattern, const cb_focus *f, const char *want)
{
    struct tm t = { .tm_year = 126, .tm_mon = 11, .tm_mday = 7, .tm_hour = 8, .tm_min = 24, .tm_sec = 3, .tm_isdst = -1 };
    char out[121];
    cb_name_expand(pattern, &t, f, out, sizeof out);
    if (strcmp(out, want))
        fprintf(stderr, "'%s' became '%s', not '%s'\n", pattern, out, want);
    CHECK(!strcmp(out, want));
}

static void check_game(const char *exe, const char *title, bool full, const char *want)
{
    char pooled[][CB_APP_NAME] = { "cs2", "hl2.exe", "javaw.exe" };
    cb_pool games = { "games", pooled, 3 };
    cb_focus f;
    cb_focus_set(&f, &games, &exe, 1, title, full);
    if (strcmp(f.game, want))
        fprintf(stderr, "'%s' of %s is '%s', not '%s'\n", title, exe, f.game, want);
    CHECK(!strcmp(f.game, want));
}

static void test_name(void)
{
    static const char *const bad[] = { "", "a/b", "a\\b", "{}", "{titel}", "{date", "x{" };
    char err[256], out[121], small[8];
    cb_focus none = { "", "" }, tf = { "hl2", "Team Fortress 2" };
    /* The game that was just left names the clip, if it is in there and nothing else is a game. */
    cb_focus now = none, cs = { "cs2", "Counter-Strike 2" };
    CHECK(!cb_focus_linger(&now, &none, 0, 60) && !*now.game);
    CHECK(!cb_focus_linger(&now, &tf, 31 * CB_NS, 60) && !cb_focus_linger(&now, &tf, 12 * CB_NS, 10) && !*now.game);
    CHECK(cb_focus_linger(&now, &tf, 5 * CB_NS, 10) && !strcmp(now.game, "Team Fortress 2") && !strcmp(now.app, "hl2"));
    CHECK(!cb_focus_linger(&cs, &tf, CB_NS, 60) && !strcmp(cs.app, "cs2"));
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++)
        CHECK(cb_name_check(bad[i], err, sizeof err) == -1);
    CHECK(cb_name_check("{title} {date}_{time}", err, sizeof err) == 0);
    CHECK(!cb_name_wants_focus("clip {date}") && cb_name_wants_focus("{app}"));

    check_name("{title} {date}_{time}", &tf, "Team Fortress 2 2026-12-07_08-24-03");
    check_name("{title} {date}_{time}", &none, "Trophy Clip 2026-12-07_08-24-03");
    check_name("{app} {year}{month}{day}-{hour}{minute}{second}", &tf, "hl2 20261207-082403");
    check_name("...", &none, "Trophy Clip");
    check_name("50% {day}", &none, "50% 07");

    static const char *const clean[][2] = {
        { "Counter-Strike: Global Offensive", "Counter-Strike Global Offensive" },
        { "../../etc/passwd", "etc passwd" },
        { "..", "" },
        { " a.\n", "a" },
        { "nul", "_nul" },
        { "COM1.x", "_COM1.x" },
        { "Console", "Console" },
        { "a\xff\xc3(b", "a (b" },
        { "\xc3\x89t\xc3\xa9", "\xc3\x89t\xc3\xa9" },
    };
    for (size_t i = 0; i < sizeof clean / sizeof *clean; i++)
    {
        cb_name_clean(clean[i][0], out, sizeof out);
        CHECK(!strcmp(out, clean[i][1]));
    }
    cb_name_clean("aaaaaa\xc3\xa9", small, sizeof small); /* no half characters */
    CHECK(!strcmp(small, "aaaaaa"));

    /* one program, many games */
    check_game("hl2.exe", "Team Fortress 2 - Direct3D 9 - 64 Bit", false, "Team Fortress 2");
    check_game("hl2.exe", "Counter-Strike Source", true, "Counter-Strike Source");
    check_game("hl2.exe", "", true, "hl2");
    check_game("hl.exe", "Counter-Strike", true, "Counter-Strike");
    check_game("hl_linux", "Counter-Strike", true, "Counter-Strike"); /* from Steam */
    check_game("hl.exe", "Half-Life", true, "Half-Life");
    check_game("hl.exe", "Counter-Strike 1.6", true, "Counter-Strike 1.6");
    check_game("hl.exe", "Half-Life", false, "Half-Life"); /* known, so also in a window */
    check_game("x.exe", "Some Game", false, "");           /* neither known, nor in the pool, nor full screen */
    check_game("javaw.exe", "Minecraft* 1.21.4 - Singleplayer", false, "Minecraft");
    check_game("javaw.exe", "Minecraft Dungeons", false, "Minecraft Dungeons");
    check_game("x.exe", "Some Game v0.9.1", true, "Some Game");
    check_game("x.exe", "Quake Champions CLIENT 1.31.RETAIL.239135 241448", true, "Quake Champions");
    check_game("x.exe", "Some Game 2 Version 1.2.3 (beta)", true, "Some Game 2");
    check_game("x.exe", "1.2.3", true, "1.2.3");
    check_game("x.exe", "F.E.A.R. 3", true, "F.E.A.R. 3");
    check_game("x.exe", "Thief 2X v. 1", true, "Thief 2X v. 1");
    check_game("firefox", "Video - Mozilla Firefox", true, "");
    check_game("spectacle", "Spectacle", true, "");
    check_game("SnippingTool.exe", "Snipping Tool", true, "");
    check_game("firefox-bin", "Video", true, "");
    check_game("obs64.exe", "OBS", true, "");
    check_game("mpvenom.exe", "Venom", true, "Venom");
    check_game("", "Something", true, "");
}

static void gpu_file(int node, const char *name, const void *data, size_t n)
{
    char path[256];
    snprintf(path, sizeof path, "test_gpus.tmp/renderD%d/device", node);
    CHECK(cb_mkdir_p(path) == 0);
    snprintf(path, sizeof path, "test_gpus.tmp/renderD%d/device/%s", node, name);
    FILE *f = fopen(path, "wb");
    CHECK(f && fwrite(data, 1, n, f) == n);
    if (f)
        fclose(f);
}

static void fake_gpu(int node, const char *vendor, const char *vram, int metrics, const char *slot)
{
    char s[64] = { (char)0x80, 0, (char)metrics, 2 };
    gpu_file(node, "gpu_metrics", s, metrics ? sizeof s : 0);
    gpu_file(node, "vendor", vendor, strlen(vendor));
    gpu_file(node, "mem_info_vram_total", vram, strlen(vram));
    snprintf(s, sizeof s, "DRIVER=x\nPCI_SLOT_NAME=%s\n", slot);
    gpu_file(node, "uevent", s, strlen(s));
}

static void test_gpus(void)
{
    int n[CB_MAX_GPUS];
    CHECK(cb_gpu_order("test_gpus.tmp/none", n) == 0);
    /* a processor with a generous share of the memory, and a card */
    fake_gpu(128, "0x1002\n", "34359738368\n", 2, "0000:0d:00.0");
    fake_gpu(129, "0x1002\n", "17095983104\n", 1, "0000:03:00.0");
    CHECK(cb_gpu_order("test_gpus.tmp", n) == 2 && n[0] == 129 && n[1] == 128);
    /* the same without the table, and numbered the other way around */
    fake_gpu(128, "0x1002\n", "17095983104\n", 0, "0000:03:00.0");
    fake_gpu(129, "0x1002\n", "536870912\n", 0, "0000:0d:00.0");
    CHECK(cb_gpu_order("test_gpus.tmp", n) == 2 && n[0] == 128 && n[1] == 129);
    /* two cards: the larger one */
    fake_gpu(129, "0x1002\n", "25753026560\n", 1, "0000:04:00.0");
    CHECK(cb_gpu_order("test_gpus.tmp", n) == 2 && n[0] == 129 && n[1] == 128);
    /* Intel, built in and as a card */
    fake_gpu(128, "0x8086\n", "", 0, "0000:00:02.0");
    fake_gpu(129, "0x8086\n", "", 0, "0000:03:00.0");
    CHECK(cb_gpu_order("test_gpus.tmp", n) == 2 && n[0] == 129 && n[1] == 128);
}

static void *idle(void *stop)
{
    while (!*(atomic_bool *)stop)
        cb_sleep_ms(5);
    return NULL;
}

/* As in the recorder, where libraries have threads by the time of cb_events_init. */
static void test_events(void)
{
    atomic_bool stop = false;
    cb_thread t;
    CHECK(cb_thread_start(&t, idle, &stop, "idle") == 0);
    CHECK(cb_events_init() == 0);
    CHECK(cb_events_wait(-1, 0) == 0);
    cb_events_save();
    CHECK(cb_events_wait(-1, 2000) == CB_EV_SAVE);
#ifndef _WIN32
    /* The desktop ends programs with SIGTERM or SIGHUP when logging out. */
    static const struct
    {
        int sig, event;
    } signals[] = {
        { SIGUSR1, CB_EV_SAVE },
        { SIGTERM, CB_EV_QUIT | CB_EV_LEAVE },
        { SIGHUP, CB_EV_QUIT | CB_EV_HANGUP },
        { SIGINT, CB_EV_QUIT },
    };
    for (int i = 0; i < 4; i++)
    {
        kill(getpid(), signals[i].sig);
        CHECK(cb_events_wait(-1, 2000) == signals[i].event);
    }
    CHECK(cb_events_wait(-1, 0) == 0);
#else
    /* The computer is shut down. Without a display Wine has no windows. */
    HWND w = NULL;
    for (int i = 0; !w && i < 20; i++, Sleep(50))
        w = FindWindowA("TrophyRecorder", NULL);
    if (w)
    {
        PostMessageA(w, WM_ENDSESSION, TRUE, 0);
        CHECK(cb_events_wait(-1, 2000) == (CB_EV_QUIT | CB_EV_LEAVE));
    }
    else
    {
        puts("no windows here: not tried how a shutdown is heard of");
    }
#endif
    stop = true;
    cb_thread_join(t);
}

static bool has(const AVCodecParameters *par, const char *what, int n)
{
    for (int i = 0; i + n <= par->extradata_size; i++)
        if (!memcmp(par->extradata + i, what, (size_t)n))
            return true;
    return false;
}

/* What Mesa's driver for an RX 9070 wrote into the first picture, and what FFmpeg had said
 * before: with the second, not one picture could be decoded. */
static void test_headers(void)
{
#define VPS "\0\0\0\1\x40\x01\x0c\x01\xff\xff\x01\x60\0\0\3\0\xb0\0\0\3\0\0\3\0\x99\x2c\x0c\0\0\3\0\4\0\0\3\0\xf3\xa0"
#define SPS "\0\0\0\1\x42\x01\x01\x01\x60\0\0\3\0\xb0\0\0\3\0\0\3\0\x99\xa0\x01\x40\x20\x05\xa1\x62\x4b\x92"
    static const uint8_t wrong[] = VPS SPS "\x4d\xa3\x01\x68\x08\0\0\3\0\x08\0\0\3\x01\xe6\xbe\x10\x08\x20"
                                           "\0\0\0\1\x44\x01\xc0\x62\x19\x30\x22\x40";
    static const uint8_t picture[] = VPS SPS "\x42\x95\xa3\x01\x68\x08\0\0\3\0\x08\0\0\3\x01\xe6\x20"
                                             "\0\0\0\1\x44\x01\xc0\x77\xc0\x89"
                                             "\0\0\0\1\x26\x01\xaf\x05\x28\x30\xe0\x8c";
    const int headers = (int)sizeof picture - 1 - 12; /* all but the picture itself */
    AVCodecParameters *par = avcodec_parameters_alloc();
    AVPacket *p = av_packet_alloc();
    par->codec_type = AVMEDIA_TYPE_VIDEO;
    par->codec_id = AV_CODEC_ID_HEVC;
    par->extradata_size = (int)sizeof wrong - 1;
    par->extradata = av_mallocz(sizeof wrong + AV_INPUT_BUFFER_PADDING_SIZE);
    memcpy(par->extradata, wrong, sizeof wrong - 1);

    /* A picture that says nothing changes nothing. */
    CHECK(av_new_packet(p, 12) == 0);
    memcpy(p->data, picture + headers, 12);
    CHECK(cb_venc_real_headers(par, p) == 0);
    CHECK(par->extradata_size == (int)sizeof wrong - 1 && !memcmp(par->extradata, wrong, sizeof wrong - 1));
    av_packet_unref(p);

    CHECK(av_new_packet(p, (int)sizeof picture - 1) == 0);
    memcpy(p->data, picture, sizeof picture - 1);
    CHECK(cb_venc_real_headers(par, p) == 0);
    /* The padding between them may differ, so compare how they end. */
    CHECK(has(par, "\x42\x95\xa3\x01\x68\x08", 6) && has(par, "\x44\x01\xc0\x77\xc0\x89", 6));
    CHECK(!has(par, "\x4d\xa3\x01\x68\x08", 5) && !has(par, "\x44\x01\xc0\x62", 4));
    CHECK(!has(par, "\x26\x01\xaf", 3));       /* nothing of the picture */
    CHECK(p->size == (int)sizeof picture - 1); /* the packet stays as it was */
    av_packet_free(&p);
    avcodec_parameters_free(&par);
}

static void play(const char *path, cb_trial_way n, int minutes, int hz, double fps)
{
    cb_trial_start(path, n);
    if (n)
        cb_trial_works(path);
    for (int i = 0; i < minutes; i++)
        cb_trial_minute(path, n, "Some Game: Part 2", 2560, 1440, hz, fps + i % 3, 50);
}

static void test_trial(void)
{
    const char *path = "test_trial.tmp";
    char text[4096], why[256];
    remove(path);
    cb_trial_report(path, text, sizeof text);
    CHECK(!*text && !cb_trial_is_broken(path, why, sizeof why));
    /* nobody who never turned it on hears of it */
    play(path, CB_WAY_CUDA, 12, 144, 100);
    cb_trial_report(path, text, sizeof text);
    CHECK(!*text);
    play(path, CB_WAY_D3D11, 1, 144, 107);
    cb_trial_report(path, text, sizeof text);
    CHECK(strstr(text, "Too early to tell"));
    play(path, CB_WAY_CUDA, 24, 144, 100);
    play(path, CB_WAY_D3D11, 12, 144, 107);
    play(path, CB_WAY_D3D11, 12, 144, 107);
    cb_trial_report(path, text, sizeof text);
    CHECK(strstr(text, "games show 6.9% more frames (1 game)."));
    CHECK(strstr(text, "Some Game: Part 2 (144 Hz): CUDA 101 fps in 36 min, Direct3D 11 108 fps in 25 min"));
    CHECK(strstr(text, "going through memory"));
    /* frames that stay on the card are another matter: only they count from then on */
    play(path, CB_WAY_D3D11_DIRECT, 12, 144, 111);
    cb_trial_report(path, text, sizeof text);
    CHECK(strstr(text, "Too early to tell") && strstr(text, "12 min with Direct3D 11 and frames staying on the card (and 25 min through memory"));
    play(path, CB_WAY_D3D11_DIRECT, 12, 144, 111);
    cb_trial_report(path, text, sizeof text);
    CHECK(strstr(text, "games show 10.9% more frames (1 game)."));
    /* a frame rate that the screen limits says nothing */
    remove(path);
    for (int i = 0; i < 4; i++)
        play(path, i & 1 ? CB_WAY_D3D11_DIRECT : CB_WAY_CUDA, 12, 60, 59);
    cb_trial_report(path, text, sizeof text);
    CHECK(strstr(text, "Nothing to see"));
    /* what does not work here is not tried again, unless somebody wants that */
    cb_trial_broken(path, "the video was damaged");
    CHECK(cb_trial_is_broken(path, why, sizeof why) && !strcmp(why, "the video was damaged"));
    cb_trial_report(path, text, sizeof text);
    CHECK(strstr(text, "does not work here (the video was damaged)"));
    cb_trial_again(path);
    CHECK(!cb_trial_is_broken(path, why, sizeof why));
    /* nor what takes the recorder down; stopping it early is no sign of that */
    remove(path);
    for (int i = 0; i < 5; i++)
    {
        cb_trial_start(path, true);
        cb_trial_stopped(path);
    }
    for (int i = 0; i < 3; i++)
    {
        CHECK(!cb_trial_is_broken(path, why, sizeof why));
        cb_trial_start(path, true);
    }
    CHECK(cb_trial_is_broken(path, why, sizeof why) && strstr(why, "3 times"));
    /* and nonsense in the file does no harm */
    FILE *f = fopen(path, "wb");
    fputs("minute 7 1x1 1 1 1 x\nminute 1 1x1 1 nan 1 x\nminute\nminute 1 1x1 60 30 1 \n\nstart\nstopped\nstart new\n", f);
    fclose(f);
    CHECK(!cb_trial_is_broken(path, why, sizeof why));
    cb_trial_report(path, text, sizeof text);
    CHECK(strstr(text, "Too early to tell"));
    remove(path);
}

/* ---- the diary ---- */

static char *diary(bool before)
{
    char path[600];
    static char text[1 << 20];
    cb_diary_path(path, sizeof path, before);
    FILE *f = fopen(path, "rb");
    text[f ? fread(text, 1, sizeof text - 1, f) : 0] = 0;
    if (f)
        fclose(f);
    return text;
}

static int count(const char *text, const char *what)
{
    int n = 0;
    while ((text = strstr(text, what)))
    {
        n++;
        text++;
    }
    return n;
}

static void test_diary(const char *self)
{
    char path[600], line[400];
#ifdef _WIN32
    _putenv_s("TROPHY_HOME", "test_diary.tmp/trophy-clips");
#else
    setenv("XDG_STATE_HOME", "/proc/self/cwd/test_diary.tmp", 1);
#endif
    for (int i = 0; i < 2; i++)
    {
        cb_diary_path(path, sizeof path, i);
        remove(path);
    }
    cb_diary_open("recorder", true);
    LOGN("only for the diary");
    LOGD("for nobody");
    LOGW("two\nlines");
    char *t = diary(false);
    CHECK(strstr(t, " recorder: only for the diary\n") && strstr(t, " recorder: warning: two lines\n"));
    CHECK(!strstr(t, "for nobody"));
    int y, mo, d, h, mi, s, ms;
    CHECK(sscanf(t, "%d-%d-%d %d:%d:%d.%d ", &y, &mo, &d, &h, &mi, &s, &ms) == 7 && t[23] == ' ');

    /* the same again and again is one line; too many are left out, but no error */
    for (int i = 0; i < 1000; i++)
        LOGN("same");
    for (int i = 0; i < 1000; i++)
        LOGN("line %d", i);
    cb_log_level = -1; /* nothing on the terminal */
    LOGE("important");
    cb_log_level = CB_INFO;
    t = diary(false);
    CHECK(count(t, ": same\n") == 1 && strstr(t, "(that 999 more times)\n"));
    CHECK(count(t, ": line ") > 100 && count(t, ": line ") < 200 && strstr(t, "error: important\n"));
    cb_diary_close();
    LOGN("after the end");
    CHECK(!strstr(diary(false), "after the end"));

    /* how the time before ended */
    cb_diary_open("recorder", true);
    cb_diary_begin();
    CHECK(!strstr(diary(false), "the time before"));
    LOGN("memory: 30 GB");
    cb_diary_close(); /* as if the computer had gone off */
    cb_diary_open("recorder", true);
    cb_diary_begin();
    t = diary(false);
    CHECK(count(t, "warning: the time before, Trophy ended without a word") == 1 && strstr(t, "its memory then: 30 GB\n"));
    CHECK(strstr(t, "Processor: ") && strstr(t, "Memory: ") && strstr(t, "System: "));
    cb_diary_end();
    cb_diary_close();
    cb_diary_open("recorder", true);
    cb_diary_begin();
    CHECK(count(diary(false), "warning: the time before") == 1);
    cb_diary_close();

    /* two files, and it is known across them */
    cb_diary_path(path, sizeof path, false);
    FILE *f = fopen(path, "ab");
    memset(line, 'x', sizeof line - 2);
    line[sizeof line - 2] = '\n';
    line[sizeof line - 1] = 0;
    for (int i = 0; f && i < 6000; i++)
        fputs(line, f);
    if (f)
        fclose(f);
    cb_diary_open("recorder", true);
    LOGN("in the new one");
    CHECK(cb_file_size(path) < 1000 && strstr(diary(false), "in the new one"));
    cb_diary_path(path, sizeof path, true);
    CHECK(cb_file_size(path) > 2000000);
    cb_diary_close();

#if !defined __SANITIZE_ADDRESS__
    /* a crash says where */
    snprintf(line, sizeof line, "\"%s\" crash", self);
    CHECK(system(line) != 0);
    t = strstr(diary(false), "error: crashed: ");
    CHECK(t && count(t, "test_core") > 0);
#else
    (void)self;
#endif
}

static void __attribute__((noinline)) crash(void)
{
    volatile int *volatile nowhere = NULL;
    *nowhere = 1;
}

static void test_computer(void)
{
    char text[4096];
    cb_load l;
    cb_computer(text, sizeof text);
    printf("%s", text);
    cb_system_trouble(text, sizeof text);
    printf("%s", text);
    cb_load_now(&l);
    CHECK(l.total > (1 << 28) && l.free > 0 && l.free <= l.total && l.mine > (1 << 20) && l.mine < l.total);
    CHECK(l.cpu_all > 0 && l.cpu_busy >= 0 && l.cpu_busy <= l.cpu_all && l.cpu_mine > 0);
    CHECK(cb_disk_free(".") > 0 && cb_disk_free("no/such/folder") == -1);
}

#ifndef _WIN32
/* A program in the made-up /proc: so many ms of encoding on card 3, through a file that is open twice. */
static void use_card(int pid, const char *comm, const char *exe, const char *card, const char *engines)
{
    char path[128], file[160];
    for (int fd = 5; fd < 7; fd++)
    {
        snprintf(path, sizeof path, "test_usage.tmp/%d/fd", pid);
        CHECK(cb_mkdir_p(path) == 0);
        snprintf(file, sizeof file, "%s/%d", path, fd);
        unlink(file);
        CHECK(symlink("/dev/dri/renderD128", file) == 0);
        snprintf(path, sizeof path, "test_usage.tmp/%d/fdinfo", pid);
        CHECK(cb_mkdir_p(path) == 0);
        snprintf(file, sizeof file, "%s/%d", path, fd);
        FILE *f = fopen(file, "w");
        fprintf(f, "pos:\t0\ndrm-driver:\tamdgpu\ndrm-client-id:\t%d\ndrm-pdev:\t%s\n%s", pid, card, engines);
        fclose(f);
    }
    snprintf(path, sizeof path, "test_usage.tmp/%d/comm", pid);
    FILE *f = fopen(path, "w");
    fprintf(f, "%s\n", comm);
    fclose(f);
    snprintf(path, sizeof path, "test_usage.tmp/%d/exe", pid);
    unlink(path);
    CHECK(symlink(exe, path) == 0);
}

static void use_cards(long long ms)
{
    char e[256];
    const int me = (int)getpid();
    snprintf(e, sizeof e, "drm-engine-gfx:\t%lld ns\ndrm-engine-enc:\t%lld ns\ndrm-engine-dec:\t%lld ns\n", ms * 9000000, ms * 600000, ms * 1000);
    use_card(me, "trophy-clips", "/usr/bin/trophy-clips", "0000:03:00.0", e);
    snprintf(e, sizeof e, "drm-engine-enc:\t%lld ns\n", 7000000000 + ms * 900000);
    use_card(me + 1, "gpu-screen-reco", "/usr/bin/gpu-screen-recorder", "0000:03:00.0", e);
    use_card(me + 2, "elsewhere", "/usr/bin/elsewhere", "0000:15:00.0", e);
    snprintf(e, sizeof e, "drm-engine-gfx:\t%lld ns\n", ms * 900000);
    use_card(me + 3, "game", "/usr/bin/wine", "0000:03:00.0", e);
}
#endif

static void test_usage(void)
{
    CHECK(!strcmp(cb_usage_recorder("obs64"), "OBS") && !strcmp(cb_usage_recorder("AMDRSServ"), "AMD Software"));
    CHECK(!cb_usage_recorder("Discord") && !cb_usage_recorder("trophy-clips") && !cb_usage_recorder(""));
    cb_video_user u[4];
    double all = -1;
#ifndef _WIN32
    use_cards(0);
    cb_usage *f = cb_usage_new("test_usage.tmp");
    CHECK(f && cb_usage_look(f, u, 4, &all) == 0 && all == 0);
    int64_t t = cb_now_ns();
    cb_sleep_ms(200);
    use_cards(200); /* 120 ms of ours and 180 of theirs */
    int n = cb_usage_look(f, u, 4, &all);
    const double secs = (double)(cb_now_ns() - t) / 1e9;
    printf("video part: %.0f%%, %d programs, %s %.0f%%, %s %.0f%%\n", all, n, u[0].name, u[0].percent, u[1].name, u[1].percent);
    CHECK(n == 2 && !strcmp(u[0].name, "gpu-screen-recorder") && !strcmp(u[1].name, "trophy-clips"));
    CHECK(u[1].percent > 11 / secs && u[1].percent < 65 && fabs(u[0].percent / u[1].percent - 1.5) < .01);
    CHECK(fabs(all - u[0].percent - u[1].percent) < .01);
    CHECK(cb_usage_look(f, u, 4, &all) == 0 && all == 0); /* nobody did anything */
    cb_usage_free(&f);
    CHECK(!f);
    CHECK(system("rm -r test_usage.tmp") == 0);
#endif
    /* the real one: this program uses no graphics card */
    cb_usage *r = cb_usage_new(NULL);
    if (r)
    {
        cb_usage_look(r, u, 4, &all);
        cb_sleep_ms(50);
        CHECK(cb_usage_look(r, u, 4, &all) == 0 && all == 0);
    }
    cb_usage_free(&r);
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "crash"))
    {
#ifdef _WIN32
        SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS); /* no window about it */
#endif
        cb_diary_open("recorder", true);
        crash();
    }
    test_headers();
    test_trial();
    test_events();
    test_gpus();
    test_bitrate();
    test_hotkey();
    test_name();
    test_ring();
    test_ring_memory();
    test_programs();
    test_park();
    test_holes();
    test_config();
    test_pool();
    test_computer();
    test_usage();
    test_diary(argv[0]);
    if (!failures)
        puts("ok");
    return failures != 0;
}
