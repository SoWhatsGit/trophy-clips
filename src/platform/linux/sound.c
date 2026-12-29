/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/atrack.h"
#include "core/os.h"
#include "platform/linux/internal.h"
#include "platform/sound.h"

#include <errno.h>
#include <spa/param/audio/format-utils.h>
#include <string.h>

#define FRAME 4u    /* bytes: two channels of 16 bit */
#define GIVE_UP_S 3 /* there may be no output at all */

typedef struct
{
    struct pw_main_loop *loop;
    struct pw_stream *stream;
    const uint8_t *data;
    size_t left;
    bool done;
    char *err;
    size_t errn;
} player;

static void on_process(void *ud)
{
    player *p = ud;
    struct pw_buffer *b = pw_stream_dequeue_buffer(p->stream);
    if (!b)
        return;
    struct spa_data *d = &b->buffer->datas[0];
    size_t n = d->data ? SPA_MIN(p->left, (size_t)d->maxsize / FRAME * FRAME) : 0;
    if (b->requested)
        n = SPA_MIN(n, (size_t)b->requested * FRAME);
    if (n)
        memcpy(d->data, p->data, n);
    p->data += n;
    p->left -= n;
    d->chunk->offset = 0;
    d->chunk->stride = FRAME;
    d->chunk->size = (uint32_t)n;
    pw_stream_queue_buffer(p->stream, b);
    if (!p->left)
        pw_stream_flush(p->stream, true);
}

static void on_drained(void *ud)
{
    player *p = ud;
    p->done = true;
    pw_main_loop_quit(p->loop);
}

static void on_state(void *ud, enum pw_stream_state old, enum pw_stream_state state, const char *error)
{
    player *p = ud;
    if (state != PW_STREAM_STATE_ERROR && (state != PW_STREAM_STATE_UNCONNECTED || old == PW_STREAM_STATE_UNCONNECTED))
        return;
    snprintf(p->err, p->errn, "%s", error ? error : "disconnected");
    pw_main_loop_quit(p->loop);
}

static void on_timeout(void *ud, uint64_t expirations)
{
    player *p = ud;
    snprintf(p->err, p->errn, "nothing took it for %d s", GIVE_UP_S);
    pw_main_loop_quit(p->loop);
}

static const struct pw_stream_events events = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = on_state,
    .process = on_process,
    .drained = on_drained,
};

/* It says nothing of being a notification: desktops have one volume for all of those, and people mute it.
 * A connection of its own, as the capture's may be busy, or gone by the time a clip fails. */
bool cb_sound_wav(const uint8_t *wav, size_t n, char *err, size_t errn)
{
    player p = { .data = wav + CB_WAV_HEADER, .left = n - CB_WAV_HEADER, .err = err, .errn = errn };
    uint8_t space[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(space, sizeof space);
    const struct spa_pod *format = spa_format_audio_raw_build(
        &b, SPA_PARAM_EnumFormat,
        &SPA_AUDIO_INFO_RAW_INIT(.format = SPA_AUDIO_FORMAT_S16_LE, .rate = CB_RATE, .channels = CB_CHANNELS,
                                 .position = { SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR }));
    struct timespec limit = { .tv_sec = GIVE_UP_S };
    pw_init(NULL, NULL);
    snprintf(err, errn, "cannot set up PipeWire");
    if ((p.loop = pw_main_loop_new(NULL)))
    {
        struct spa_source *timer = pw_loop_add_timer(pw_main_loop_get_loop(p.loop), on_timeout, &p);
        p.stream = pw_stream_new_simple(pw_main_loop_get_loop(p.loop), "Trophy", /* pw_audio.c knows it by its name */
                                        pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback", PW_KEY_APP_NAME, "Trophy",
                                                          PW_KEY_NODE_NAME, CB_SOUND_NODE, NULL),
                                        &events, &p);
        if (p.stream && timer && pw_stream_connect(p.stream, PW_DIRECTION_OUTPUT, PW_ID_ANY, PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS, &format, 1) >= 0)
        {
            pw_loop_update_timer(pw_main_loop_get_loop(p.loop), timer, &limit, NULL, false);
            pw_main_loop_run(p.loop);
        }
        else
        {
            snprintf(err, errn, "cannot connect to PipeWire: %s", strerror(errno));
        }
        if (p.stream)
            pw_stream_destroy(p.stream);
        if (timer)
            pw_loop_destroy_source(pw_main_loop_get_loop(p.loop), timer);
        pw_main_loop_destroy(p.loop);
    }
    pw_deinit();
    return p.done;
}
