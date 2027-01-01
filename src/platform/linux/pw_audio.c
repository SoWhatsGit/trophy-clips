/* SPDX-License-Identifier: GPL-3.0-or-later */
/* One PipeWire capture stream per track. Desktop and microphone tracks are
 * connected by the session manager. For application tracks we watch the graph
 * and link every matching application's output ports to the track's input
 * ports ourselves; PipeWire mixes them, and what the user hears is untouched.
 *
 * The mix has two streams, one for the speakers and one for the microphone, and we add them up. Both in one stream would
 * make PipeWire run the two devices in step: the microphone's clock then leads, and the speakers change their sample rate
 * whenever a recording starts, which people hear. */
#include "core/atrack.h"
#include "core/os.h"
#include "platform/linux/internal.h"

#include <spa/param/audio/format-utils.h>
#include <spa/utils/result.h>
#include <spa/utils/ringbuffer.h>
#include <libavutil/mathematics.h>
#include <stdlib.h>
#include <string.h>

typedef struct
{
    struct spa_list link;
    cb_pw_audio *a;
    uint32_t id;
    struct pw_node *proxy;
    struct spa_hook listener;
    char app[128], binary[128], node[128];
    int track; /* -1: not recorded */
    bool known;
} app_node;

typedef struct
{
    struct spa_list link;
    uint32_t id, node;
    bool output, monitor;
    char channel[16];
} port;

typedef struct
{
    struct spa_list link;
    uint32_t out, in; /* port ids */
    struct pw_proxy *proxy;
} track_link;

#define FRAME_BYTES ((uint32_t)(CB_CHANNELS * sizeof(float)))
#define RING_BYTES (1u << 20) /* 2.7 seconds; must be a power of two */
#define DRAIN_NS (20 * 1000000L)

/* The mix: a ring of samples, by position on the timeline. */
#define MIX (1 << 16)      /* 1.4 s; a power of two */
#define LATE (CB_RATE / 5) /* how long to wait for both: PipeWire hands out up to 8192 samples at once */
#define JITTER (CB_RATE * 4 / 100)
#define BLOCK 480

typedef struct
{ /* precedes its samples in the ring */
    int64_t ts, frames;
} chunk;

typedef struct
{
    cb_pw_audio *a;
    int index;
    bool mic;                   /* the microphone's half of a mix */
    int64_t next;               /* of a mix: where its next sample belongs; -1: not known */
    struct spa_ringbuffer ring; /* realtime thread -> loop thread */
    void *mem;
    struct pw_stream *stream;
    struct spa_hook listener;
    bool warned;
} track;

struct cb_pw_audio
{
    const cb_config *cfg;
    cb_recorder *rec;
    struct pw_core *core;
    struct pw_loop *loop;
    struct spa_source *timer;
    struct pw_registry *registry;
    struct spa_hook listener;
    struct spa_list apps, ports, links;
    track tracks[CB_MAX_TRACKS], mics[CB_MAX_TRACKS]; /* mics: for mixes only */
    float (*mix[CB_MAX_TRACKS])[CB_CHANNELS];         /* NULL: the track has one stream */
    int64_t base, sent;                               /* when the timeline of the mixes begins, and how far they were handed on */
    cb_pool pools[CB_MAX_TRACKS];                     /* loop thread only */
};

static bool routed(cb_source s)
{
    return s == CB_SRC_APP || s == CB_SRC_REST || s == CB_SRC_POOL;
}

/* ---- linking ---- */

/* Which stereo sides (1: left, 2: right) a channel is heard on. */
static int sides(const char *ch)
{
    static const char *const left[] = { "FL", "SL", "RL", "FLC", "TFL", "TRL", 0 };
    static const char *const right[] = { "FR", "SR", "RR", "FRC", "TFR", "TRR", 0 };
    for (int i = 0; left[i]; i++)
    {
        if (!strcmp(ch, left[i]))
            return 1;
        if (!strcmp(ch, right[i]))
            return 2;
    }
    return strcmp(ch, "LFE") ? 3 : 0; /* MONO, FC, unknown: both */
}

static bool linked(cb_pw_audio *a, uint32_t out, uint32_t in)
{
    track_link *l;
    spa_list_for_each(l, &a->links, link)
        if (l->out == out && l->in == in)
            return true;
    return false;
}

static void make_link(cb_pw_audio *a, const port *out, const port *in)
{
    char on[16], op[16], in_[16], ip[16];
    snprintf(on, sizeof on, "%u", out->node);
    snprintf(op, sizeof op, "%u", out->id);
    snprintf(in_, sizeof in_, "%u", in->node);
    snprintf(ip, sizeof ip, "%u", in->id);
    /* Passive: recording must not keep an idle application or device awake. */
    struct spa_dict_item items[] = {
        { PW_KEY_LINK_OUTPUT_NODE, on },
        { PW_KEY_LINK_OUTPUT_PORT, op },
        { PW_KEY_LINK_INPUT_NODE, in_ },
        { PW_KEY_LINK_INPUT_PORT, ip },
        { PW_KEY_LINK_PASSIVE, "true" },
        { PW_KEY_OBJECT_LINGER, "false" },
    };
    track_link *l = calloc(1, sizeof *l);
    if (!l)
        return;
    l->out = out->id;
    l->in = in->id;
    l->proxy = pw_core_create_object(a->core, "link-factory", PW_TYPE_INTERFACE_Link,
                                     PW_VERSION_LINK, &SPA_DICT_INIT_ARRAY(items), 0);
    if (!l->proxy)
    {
        free(l);
        return;
    }
    spa_list_append(&a->links, &l->link);
}

static void link_free(track_link *l)
{
    pw_proxy_destroy(l->proxy);
    spa_list_remove(&l->link);
    free(l);
}

static void link_nodes(cb_pw_audio *a, uint32_t src, uint32_t dst)
{
    port *o, *i;
    spa_list_for_each(o, &a->ports, link)
    {
        if (o->node != src || !o->output || o->monitor)
            continue;
        spa_list_for_each(i, &a->ports, link)
            if (i->node == dst && !i->output && (sides(o->channel) & sides(i->channel)) &&
                !linked(a, o->id, i->id))
                make_link(a, o, i);
    }
}

static void unlink_node(cb_pw_audio *a, uint32_t node)
{
    port *p;
    track_link *l, *lt;
    spa_list_for_each(p, &a->ports, link)
        if (p->node == node)
            spa_list_for_each_safe(l, lt, &a->links, link)
                if (l->out == p->id)
                    link_free(l);
}

static uint32_t track_node(const track *t)
{
    return t->stream ? pw_stream_get_node_id(t->stream) : SPA_ID_INVALID;
}

/* Creates whatever links are missing. Cheap and idempotent, so it simply runs
 * after every change to the graph. */
static void relink(cb_pw_audio *a)
{
    app_node *n;
    uint32_t dst;
    spa_list_for_each(n, &a->apps, link)
        if (n->track >= 0 && routed(a->cfg->tracks[n->track].source) &&
            (dst = track_node(&a->tracks[n->track])) != SPA_ID_INVALID)
            link_nodes(a, n->id, dst);
}

/* ---- graph ---- */

static void copy_prop(char *out, size_t n, const struct spa_dict *d, const char *key)
{
    const char *v = d ? spa_dict_lookup(d, key) : NULL;
    if (v)
        snprintf(out, n, "%s", v);
}

static void route(app_node *n)
{
    cb_pw_audio *a = n->a;
    int to = cb_config_route(a->cfg, a->pools, n->app, n->binary, n->node);
    if (to == n->track && n->known)
        return;
    unlink_node(a, n->id); /* or it would be on both tracks */
    n->track = to;
    n->known = true;
    if (a->rec)
        LOGI("audio: %s (%s) -> %s", *n->app ? n->app : n->node, *n->binary ? n->binary : "?",
             to < 0 || !routed(a->cfg->tracks[to].source) ? "only in the mix"
                                                          : a->cfg->tracks[to].name);
}

void cb_pw_audio_reload_pools(cb_pw_audio *a)
{
    app_node *n;
    cb_config_load_pools(a->cfg, a->pools);
    spa_list_for_each(n, &a->apps, link)
        if (n->known)
            route(n);
    relink(a);
}

static void on_node_info(void *ud, const struct pw_node_info *info)
{
    app_node *n = ud;
    if (n->known || !info->props)
        return;
    copy_prop(n->app, sizeof n->app, info->props, PW_KEY_APP_NAME);
    copy_prop(n->binary, sizeof n->binary, info->props, PW_KEY_APP_PROCESS_BINARY);
    copy_prop(n->node, sizeof n->node, info->props, PW_KEY_NODE_NAME);
    route(n);
    relink(n->a);
}

static const struct pw_node_events node_events = {
    PW_VERSION_NODE_EVENTS,
    .info = on_node_info,
};

static void on_global(void *ud, uint32_t id, uint32_t perm, const char *type, uint32_t version,
                      const struct spa_dict *props)
{
    cb_pw_audio *a = ud;
    if (!props)
        return;
    if (!strcmp(type, PW_TYPE_INTERFACE_Node))
    {
        const char *class = spa_dict_lookup(props, PW_KEY_MEDIA_CLASS);
        if (!class || strcmp(class, "Stream/Output/Audio"))
            return;
        const char *name = spa_dict_lookup(props, PW_KEY_NODE_NAME);
        if (name && !strcmp(name, CB_SOUND_NODE)) /* our own: only in the mix, and nobody's program */
            return;
        app_node *n = calloc(1, sizeof *n);
        if (!n)
            return;
        n->a = a;
        n->id = id;
        n->track = -1;
        n->proxy = pw_registry_bind(a->registry, id, type, PW_VERSION_NODE, 0);
        if (!n->proxy)
        {
            free(n);
            return;
        }
        spa_list_append(&a->apps, &n->link);
        pw_node_add_listener(n->proxy, &n->listener, &node_events, n);
    }
    else if (!strcmp(type, PW_TYPE_INTERFACE_Port))
    {
        const char *node = spa_dict_lookup(props, PW_KEY_NODE_ID);
        const char *dir = spa_dict_lookup(props, PW_KEY_PORT_DIRECTION);
        const char *mon = spa_dict_lookup(props, PW_KEY_PORT_MONITOR);
        port *p = node && dir ? calloc(1, sizeof *p) : NULL;
        if (!p)
            return;
        p->id = id;
        p->node = (uint32_t)atoi(node);
        p->output = !strcmp(dir, "out");
        p->monitor = mon && spa_atob(mon);
        copy_prop(p->channel, sizeof p->channel, props, PW_KEY_AUDIO_CHANNEL);
        spa_list_append(&a->ports, &p->link);
        relink(a);
    }
}

static void app_free(app_node *n)
{
    spa_hook_remove(&n->listener);
    pw_proxy_destroy((struct pw_proxy *)n->proxy);
    spa_list_remove(&n->link);
    free(n);
}

static void on_global_remove(void *ud, uint32_t id)
{
    cb_pw_audio *a = ud;
    app_node *n, *nt;
    port *p, *pt;
    track_link *l, *lt;
    spa_list_for_each_safe(l, lt, &a->links, link)
        if (l->out == id || l->in == id)
            link_free(l);
    spa_list_for_each_safe(p, pt, &a->ports, link)
        if (p->id == id)
        {
            spa_list_remove(&p->link);
            free(p);
        }
    spa_list_for_each_safe(n, nt, &a->apps, link)
        if (n->id == id)
            app_free(n);
}

static const struct pw_registry_events registry_events = {
    PW_VERSION_REGISTRY_EVENTS,
    .global = on_global,
    .global_remove = on_global_remove,
};

/* ---- streams ---- */

static void on_state(void *ud, enum pw_stream_state old, enum pw_stream_state state,
                     const char *error)
{
    track *t = ud;
    const char *name = t->a->cfg->tracks[t->index].name;
    const char *half = t->mic ? "'s microphone" : "";
    LOGN("track %s%s: %s", name, half, pw_stream_state_as_string(state));
    /* The track goes silent and the rest carries on. The session manager keeps
     * retrying, for instance until a microphone is plugged in. */
    if (state == PW_STREAM_STATE_ERROR && !t->warned)
        LOGW("track %s%s is silent for now: %s", name, half, error ? error : "unknown error");
    if (state == PW_STREAM_STATE_ERROR || state == PW_STREAM_STATE_STREAMING)
        t->warned = state == PW_STREAM_STATE_ERROR;
    relink(t->a); /* the stream's node id may have just become known */
}

/* Runs on PipeWire's realtime thread. The graph may cycle every few
 * milliseconds, and a cycle we are late for is lost, so only copy here. */
static void on_process(void *ud)
{
    track *t = ud;
    struct pw_buffer *b;
    struct pw_time tm = { 0 };
    pw_stream_get_time_n(t->stream, &tm, sizeof tm);
    int64_t end = tm.now ? tm.now : cb_now_ns();
    if (tm.now && tm.rate.denom)
        end -= tm.delay * CB_NS * tm.rate.num / tm.rate.denom;

    while ((b = pw_stream_dequeue_buffer(t->stream)))
    {
        struct spa_data *d = &b->buffer->datas[0];
        if (d->data && d->chunk->offset <= d->maxsize)
        {
            uint32_t bytes = SPA_MIN(d->chunk->size, d->maxsize - d->chunk->offset);
            int64_t n = bytes / FRAME_BYTES;
            chunk c = { .frames = n, .ts = end - n * CB_NS / CB_RATE };
            uint32_t at;
            int32_t used = spa_ringbuffer_get_write_index(&t->ring, &at);
            bytes = (uint32_t)n * FRAME_BYTES;
            if (n && used >= 0 && used + sizeof c + bytes <= RING_BYTES)
            {
                spa_ringbuffer_write_data(&t->ring, t->mem, RING_BYTES, at % RING_BYTES, &c,
                                          sizeof c);
                spa_ringbuffer_write_data(&t->ring, t->mem, RING_BYTES,
                                          (at + sizeof c) % RING_BYTES,
                                          SPA_PTROFF(d->data, d->chunk->offset, void), bytes);
                spa_ringbuffer_write_update(&t->ring, at + sizeof c + bytes);
            }
        }
        pw_stream_queue_buffer(t->stream, b);
    }
}

static int64_t position(const cb_pw_audio *a, int64_t ns)
{
    return av_rescale(ns - a->base, CB_RATE, CB_NS);
}

static void add_to_mix(track *t, const float *pcm, int n, int64_t ts)
{
    cb_pw_audio *a = t->a;
    float (*mix)[CB_CHANNELS] = a->mix[t->index];
    int64_t at = position(a, ts);
    /* Timestamps wobble; samples follow each other. */
    if (t->next < 0 || llabs(at - t->next) > JITTER)
        t->next = at;
    at = t->next;
    t->next += n;
    const int64_t from = SPA_MAX(at, a->sent), to = SPA_MIN(at + n, a->sent + MIX);
    for (int64_t p = from; p < to; p++)
        for (int c = 0; c < CB_CHANNELS; c++)
            mix[p & (MIX - 1)][c] += pcm[(p - at) * CB_CHANNELS + c];
}

/* Takes what PipeWire's thread has put into the ring of a stream. */
static void drain(track *t)
{
    cb_pw_audio *a = t->a;
    uint32_t at;
    while (spa_ringbuffer_get_read_index(&t->ring, &at) >= (int32_t)sizeof(chunk))
    {
        chunk c;
        float pcm[1024 * CB_CHANNELS];
        spa_ringbuffer_read_data(&t->ring, t->mem, RING_BYTES, at % RING_BYTES, &c, sizeof c);
        at += sizeof c;
        for (int64_t done = 0; done < c.frames;)
        {
            int n = (int)SPA_MIN(c.frames - done, 1024);
            int64_t ts = c.ts + done * CB_NS / CB_RATE;
            spa_ringbuffer_read_data(&t->ring, t->mem, RING_BYTES, at % RING_BYTES, pcm,
                                     n * FRAME_BYTES);
            if (a->mix[t->index])
                add_to_mix(t, pcm, n, ts);
            else
                cb_recorder_audio(a->rec, t->index, pcm, n, ts);
            at += n * FRAME_BYTES;
            done += n;
        }
        spa_ringbuffer_read_update(&t->ring, at);
    }
}

/* Runs on the ordinary loop thread, where encoding may take its time. */
static void on_timer(void *ud, uint64_t expirations)
{
    cb_pw_audio *a = ud;
    for (int i = 0; i < a->cfg->n_tracks; i++)
    {
        drain(&a->tracks[i]);
        if (a->mix[i])
            drain(&a->mics[i]);
    }

    /* As soon as both halves of every mix are there. One that says nothing, such as speakers that sleep, is not waited for longer. */
    const int64_t late = position(a, cb_now_ns()) - LATE;
    int64_t upto = INT64_MAX;
    for (int i = 0; i < a->cfg->n_tracks; i++)
        if (a->mix[i])
            upto = SPA_MIN(upto, SPA_MIN(a->tracks[i].next, a->mics[i].next));
    upto = upto == INT64_MAX ? late : SPA_MAX(upto, late);
    if (upto - a->sent > MIX)
    { /* the computer slept; the recorder fills the hole */
        for (int i = 0; i < a->cfg->n_tracks; i++)
            if (a->mix[i])
                memset(a->mix[i], 0, MIX * sizeof *a->mix[i]);
        a->sent = upto;
    }
    for (; a->sent + BLOCK <= upto; a->sent += BLOCK)
        for (int i = 0; i < a->cfg->n_tracks; i++)
        {
            if (!a->mix[i])
                continue;
            float out[BLOCK][CB_CHANNELS];
            const int k = (int)(a->sent & (MIX - 1)), n = SPA_MIN(BLOCK, MIX - k);
            memcpy(out, a->mix[i] + k, n * sizeof *out);
            memcpy(out + n, a->mix[i], (BLOCK - n) * sizeof *out);
            memset(a->mix[i] + k, 0, n * sizeof *out);
            memset(a->mix[i], 0, (BLOCK - n) * sizeof *out);
            cb_recorder_audio(a->rec, i, out[0], BLOCK, a->base + av_rescale(a->sent, CB_NS, CB_RATE));
        }
}

static const struct pw_stream_events stream_events = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = on_state,
    .process = on_process,
};

static int track_start(cb_pw_audio *a, int i, bool mic)
{
    const cb_track_cfg *c = &a->cfg->tracks[i];
    track *t = mic ? &a->mics[i] : &a->tracks[i];
    t->a = a;
    t->index = i;
    t->mic = mic;
    t->next = -1;
    spa_ringbuffer_init(&t->ring);
    if (!(t->mem = malloc(RING_BYTES)))
        return -1;

    /* A large latency request: we are in no hurry, and a small one would make
     * the whole graph wake up more often. */
    struct pw_properties *p = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture",
        PW_KEY_MEDIA_ROLE, "Production", PW_KEY_NODE_LATENCY, "2048/48000", NULL);
    pw_properties_setf(p, PW_KEY_NODE_NAME, "trophy-clips.%s%s", c->name, mic ? ".mic" : "");
    pw_properties_setf(p, PW_KEY_NODE_DESCRIPTION, "Trophy: %s%s", c->name, mic ? " (microphone)" : "");
    enum pw_stream_flags flags = PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS;
    if (routed(c->source))
    {
        /* Tell the session manager to leave this one alone. */
        pw_properties_set(p, PW_KEY_NODE_AUTOCONNECT, "false");
        pw_properties_set(p, PW_KEY_NODE_ALWAYS_PROCESS, "true");
    }
    else
    {
        flags |= PW_STREAM_FLAG_AUTOCONNECT;
        if (c->source == CB_SRC_DESKTOP || (c->source == CB_SRC_ALL && !mic))
            pw_properties_set(p, PW_KEY_STREAM_CAPTURE_SINK, "true");
        if (*c->match)
            pw_properties_set(p, PW_KEY_TARGET_OBJECT, c->match);
    }
    t->stream = pw_stream_new(a->core, c->name, p);
    if (!t->stream)
        return -1;
    pw_stream_add_listener(t->stream, &t->listener, &stream_events, t);

    uint8_t buf[512];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof buf);
    const struct spa_pod *fmt = spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat,
                                                           &SPA_AUDIO_INFO_RAW_INIT(.format = SPA_AUDIO_FORMAT_F32, .rate = CB_RATE,
                                                                                    .channels = CB_CHANNELS,
                                                                                    .position = { SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR }));
    return pw_stream_connect(t->stream, PW_DIRECTION_INPUT, PW_ID_ANY, flags, &fmt, 1);
}

cb_pw_audio *cb_pw_audio_start(struct pw_core *core, const cb_config *cfg, cb_recorder *rec)
{
    cb_pw_audio *a = calloc(1, sizeof *a);
    if (!a)
        return NULL;
    a->cfg = cfg;
    a->rec = rec;
    a->core = core;
    spa_list_init(&a->apps);
    spa_list_init(&a->ports);
    spa_list_init(&a->links);
    cb_config_load_pools(cfg, a->pools);
    a->base = cb_now_ns();

    if (rec)
    {
        struct timespec every = { 0, DRAIN_NS };
        a->loop = pw_context_get_main_loop(pw_core_get_context(core));
        a->timer = pw_loop_add_timer(a->loop, on_timer, a);
        if (!a->timer)
        {
            cb_pw_audio_stop(&a);
            return NULL;
        }
        pw_loop_update_timer(a->loop, a->timer, &every, &every, false);
    }

    bool any_routed = !rec;
    for (int i = 0; i < cfg->n_tracks && rec; i++)
    {
        any_routed |= routed(cfg->tracks[i].source) || cfg->tracks[i].source == CB_SRC_ALL;
        const bool mix = cfg->tracks[i].source == CB_SRC_ALL;
        if ((mix && !(a->mix[i] = calloc(MIX, sizeof *a->mix[i]))) || track_start(a, i, false) < 0 ||
            (mix && track_start(a, i, true) < 0))
        {
            LOGE("track %s: cannot create a PipeWire stream", cfg->tracks[i].name);
            cb_pw_audio_stop(&a);
            return NULL;
        }
    }
    if (any_routed)
    {
        a->registry = pw_core_get_registry(core, PW_VERSION_REGISTRY, 0);
        if (!a->registry)
        {
            cb_pw_audio_stop(&a);
            return NULL;
        }
        pw_registry_add_listener(a->registry, &a->listener, &registry_events, a);
    }
    return a;
}

void cb_pw_audio_stop(cb_pw_audio **pa)
{
    cb_pw_audio *a = *pa;
    if (!a)
        return;
    app_node *n, *nt;
    port *p, *pt;
    track_link *l, *lt;
    spa_list_for_each_safe(l, lt, &a->links, link)
        link_free(l);
    spa_list_for_each_safe(p, pt, &a->ports, link)
        free(p);
    spa_list_for_each_safe(n, nt, &a->apps, link)
        app_free(n);
    if (a->registry)
    {
        spa_hook_remove(&a->listener);
        pw_proxy_destroy((struct pw_proxy *)a->registry);
    }
    if (a->timer)
        pw_loop_destroy_source(a->loop, a->timer);
    for (int i = 0; i < CB_MAX_TRACKS; i++)
    {
        track *both[] = { &a->tracks[i], &a->mics[i] };
        for (int k = 0; k < 2; k++)
        {
            if (both[k]->stream)
            {
                spa_hook_remove(&both[k]->listener);
                pw_stream_destroy(both[k]->stream);
            }
            free(both[k]->mem);
        }
        free(a->mix[i]);
        cb_pool_free(&a->pools[i]);
    }
    free(a);
    *pa = NULL;
}

void cb_pw_audio_each_app(cb_pw_audio *a, void (*cb)(const char *, const char *, const char *, int))
{
    app_node *n;
    spa_list_for_each(n, &a->apps, link)
        cb(cb_app_identity(n->app, n->binary, n->node), *n->app ? n->app : n->node, n->binary,
           n->track);
}

void cb_pw_audio_game(cb_pw_audio *a, const cb_pool *games, cb_focus *f)
{
    app_node *n;
    spa_list_for_each(n, &a->apps, link)
    {
        const char *names[] = { cb_app_identity(n->app, n->binary, n->node), n->app, n->binary,
                                n->node };
        cb_focus_set(f, games, names, 4, "", false);
        if (*f->game)
            return;
    }
    memset(f, 0, sizeof *f);
}
