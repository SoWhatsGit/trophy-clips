/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Sound comes from WASAPI: the default output and input as a whole, or single
 * applications through process loopback (Windows 10 2004 and later). Unlike
 * PipeWire, Windows does not mix for us, so each track adds up its sources on
 * a common timeline. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <tlhelp32.h>

#include "core/atrack.h"
#include "core/os.h"
#include "platform/windows/internal.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RELEASE(p) \
    do \
    { \
        if (p) \
            IUnknown_Release((IUnknown *)(p)); \
        (p) = NULL; \
    } while (0)
#define FLAGS (AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | \
               AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY)
#define BUFFER_100NS 5000000LL /* half a second, for when the PC is busy */
#define WATCH_MS 1000          /* how often to look for new applications */

/* The mix of a track: a ring of samples, by position on the timeline. */
#define MIX (1 << 16)      /* 1.4 s; a power of two */
#define LATE (CB_RATE / 8) /* how long to wait for every source */
#define JITTER (CB_RATE * 3 / 100)
#define BLOCK 480

#ifndef VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK
/* audioclientactivationparams.h, which mingw-w64 does not have */
#define VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK L"VAD\\Process_Loopback"
enum
{
    PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE = 0
};
enum
{
    AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK = 1
};
typedef struct
{
    int ActivationType;
    struct
    {
        DWORD TargetProcessId;
        int ProcessLoopbackMode;
    } ProcessLoopbackParams;
} AUDIOCLIENT_ACTIVATION_PARAMS;
#endif

#define MAX_SOURCES 64
#define MAX_APPS 256

typedef enum
{
    FREE,
    SPEAKERS,
    MICROPHONE,
    PROCESS
} kind;

typedef struct
{
    kind kind;
    int track;
    DWORD pid;         /* PROCESS */
    WCHAR device[128]; /* SPEAKERS, MICROPHONE */
    IAudioClient *client;
    IAudioCaptureClient *capture;
    int64_t next;     /* where on the timeline its next sample belongs; -1: unknown */
    atomic_bool dead; /* set by the mixer, cleaned up by the watcher */
} source;

typedef struct
{
    DWORD pid;
    FILETIME born;
    char exe[CB_APP_NAME], title[CB_APP_NAME];
    int track;
    bool failed; /* its sound cannot be recorded; that has been reported */
} app_info;

struct cb_win_audio
{
    const cb_config *cfg;
    cb_recorder *rec;
    cb_thread mixer, watcher;
    bool mixer_runs;
    HANDLE data, wake; /* sound arrived; look for applications now */
    atomic_bool stop;
    int64_t base; /* time of position 0 */
    float (*mix[CB_MAX_TRACKS])[CB_CHANNELS];

    cb_mutex lock; /* sources */
    source src[MAX_SOURCES];

    /* watcher only */
    IMMDeviceEnumerator *devices;
    cb_pool pools[CB_MAX_TRACKS];
    app_info apps[MAX_APPS]; /* as of the last look */
    int n_apps;
    atomic_bool reload;
};

static bool routed(cb_source s)
{
    return s == CB_SRC_APP || s == CB_SRC_REST || s == CB_SRC_POOL;
}

static WAVEFORMATEX stereo_float(void)
{
    WAVEFORMATEX f = { .wFormatTag = WAVE_FORMAT_IEEE_FLOAT, .nChannels = CB_CHANNELS, .nSamplesPerSec = CB_RATE, .wBitsPerSample = 32 };
    f.nBlockAlign = CB_CHANNELS * sizeof(float);
    f.nAvgBytesPerSec = CB_RATE * f.nBlockAlign;
    return f;
}

/* ---- opening sources ---- */

static HRESULT start_client(cb_win_audio *a, source *s, DWORD flags)
{
    WAVEFORMATEX f = stereo_float();
    HRESULT r = IAudioClient_Initialize(s->client, AUDCLNT_SHAREMODE_SHARED, FLAGS | flags,
                                        BUFFER_100NS, 0, &f, NULL);
    if (SUCCEEDED(r))
        r = IAudioClient_SetEventHandle(s->client, a->data);
    if (SUCCEEDED(r))
        r = IAudioClient_GetService(s->client, &IID_IAudioCaptureClient, (void **)&s->capture);
    if (SUCCEEDED(r))
        r = IAudioClient_Start(s->client);
    return r;
}

static HRESULT open_device(cb_win_audio *a, source *s, IMMDevice *dev)
{
    HRESULT r = IMMDevice_Activate(dev, &IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&s->client);
    if (FAILED(r))
        return r;
    return start_client(a, s, s->kind == SPEAKERS ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0);
}

/* Windows answers on a thread of its own choosing through this object. */
typedef struct
{
    IActivateAudioInterfaceCompletionHandler iface;
    atomic_long refs;
    HANDLE done;
} handler;

static HRESULT STDMETHODCALLTYPE h_query(IActivateAudioInterfaceCompletionHandler *i, REFIID id,
                                         void **out)
{
    /* Agile: may be called from any apartment. Required, or it is refused. */
    if (IsEqualIID(id, &IID_IUnknown) || IsEqualIID(id, &IID_IAgileObject) ||
        IsEqualIID(id, &IID_IActivateAudioInterfaceCompletionHandler))
    {
        *out = i;
        IActivateAudioInterfaceCompletionHandler_AddRef(i);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE h_ref(IActivateAudioInterfaceCompletionHandler *i)
{
    return (ULONG)atomic_fetch_add(&((handler *)i)->refs, 1) + 1;
}

static ULONG STDMETHODCALLTYPE h_unref(IActivateAudioInterfaceCompletionHandler *i)
{
    handler *h = (handler *)i;
    ULONG left = (ULONG)atomic_fetch_sub(&h->refs, 1) - 1;
    if (!left)
    {
        CloseHandle(h->done);
        free(h);
    }
    return left;
}

static HRESULT STDMETHODCALLTYPE h_done(IActivateAudioInterfaceCompletionHandler *i,
                                        IActivateAudioInterfaceAsyncOperation *op)
{
    SetEvent(((handler *)i)->done);
    return S_OK;
}

static IActivateAudioInterfaceCompletionHandlerVtbl handler_vtbl = { h_query, h_ref, h_unref, h_done };

static HRESULT open_process(cb_win_audio *a, source *s)
{
    AUDIOCLIENT_ACTIVATION_PARAMS p = {
        .ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK,
        .ProcessLoopbackParams = { s->pid, PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE },
    };
    PROPVARIANT v = { .vt = VT_BLOB };
    v.blob.cbSize = sizeof p;
    v.blob.pBlobData = (BYTE *)&p;

    handler *h = calloc(1, sizeof *h);
    if (!h)
        return E_OUTOFMEMORY;
    h->iface.lpVtbl = &handler_vtbl;
    h->refs = 1;
    h->done = CreateEventW(NULL, TRUE, FALSE, NULL);
    IActivateAudioInterfaceAsyncOperation *op = NULL;
    HRESULT r = ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
                                            &IID_IAudioClient, &v, &h->iface, &op);
    if (SUCCEEDED(r))
    {
        HRESULT got = E_FAIL;
        if (WaitForSingleObject(h->done, 3000) != WAIT_OBJECT_0)
            r = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        else
            r = IActivateAudioInterfaceAsyncOperation_GetActivateResult(op, &got,
                                                                        (IUnknown **)&s->client);
        if (SUCCEEDED(r))
            r = got;
    }
    RELEASE(op);
    h_unref(&h->iface);
    if (SUCCEEDED(r))
        r = start_client(a, s, AUDCLNT_STREAMFLAGS_LOOPBACK);
    return r;
}

static void close_source(source *s)
{
    if (s->client)
        IAudioClient_Stop(s->client);
    RELEASE(s->capture);
    RELEASE(s->client);
}

/* Takes over s, which has been opened, if that worked. */
static void add_source(cb_win_audio *a, source *s)
{
    s->next = -1;
    cb_lock(&a->lock);
    for (int i = 0; i < MAX_SOURCES; i++)
        if (a->src[i].kind == FREE)
        {
            a->src[i] = *s;
            s = NULL;
            break;
        }
    cb_unlock(&a->lock);
    if (s)
        close_source(s);
}

static void remove_source(cb_win_audio *a, source *s)
{
    cb_lock(&a->lock);
    source old = *s;
    memset(s, 0, sizeof *s);
    cb_unlock(&a->lock);
    close_source(&old);
}

/* ---- which applications play sound ---- */

static void to_utf8(char *out, int n, const WCHAR *in)
{
    if (!WideCharToMultiByte(CP_UTF8, 0, in, -1, out, n, NULL, NULL))
        out[0] = 0;
}

/* What the program calls itself: "Discord" for Discord.exe. */
static void read_title(const WCHAR *path, char *out, int n)
{
    DWORD zero, size = GetFileVersionInfoSizeW(path, &zero);
    void *info = size ? malloc(size) : NULL;
    struct
    {
        WORD lang, page;
    } *t;
    WCHAR key[64], *text;
    UINT len;
    out[0] = 0;
    if (info && GetFileVersionInfoW(path, 0, size, info) &&
        VerQueryValueW(info, L"\\VarFileInfo\\Translation", (void **)&t, &len) &&
        len >= sizeof *t)
    {
        swprintf(key, 64, L"\\StringFileInfo\\%04x%04x\\FileDescription", t->lang, t->page);
        if (VerQueryValueW(info, key, (void **)&text, &len) && len)
            to_utf8(out, n, text);
    }
    free(info);
}

static bool describe(app_info *p)
{
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p->pid);
    WCHAR path[1024];
    DWORD n = 1024;
    FILETIME x;
    if (!h)
        return false;
    bool ok = QueryFullProcessImageNameW(h, 0, path, &n) &&
              GetProcessTimes(h, &p->born, &x, &x, &x);
    CloseHandle(h);
    if (!ok)
        return false;
    WCHAR *base = wcsrchr(path, L'\\');
    to_utf8(p->exe, sizeof p->exe, base ? base + 1 : path);
    read_title(path, p->title, sizeof p->title);
    return true;
}

bool cb_win_app_names(unsigned long pid, char exe[CB_APP_NAME], char title[CB_APP_NAME])
{
    app_info i = { .pid = pid };
    bool ok = describe(&i);
    strcpy(exe, i.exe);
    strcpy(title, i.title);
    return ok;
}

static const app_info *find_app(const app_info *apps, int n, DWORD pid)
{
    for (int i = 0; i < n; i++)
        if (apps[i].pid == pid)
            return &apps[i];
    return NULL;
}

/* Applications with an open audio session on any output. Those in `known` are
 * copied from there, which saves reading their files again. */
static int list_apps(IMMDeviceEnumerator *devices, app_info *apps, int max, const app_info *known,
                     int n_known)
{
    int n = 0;
    UINT n_dev = 0;
    IMMDeviceCollection *all = NULL;
    if (FAILED(IMMDeviceEnumerator_EnumAudioEndpoints(devices, eRender, DEVICE_STATE_ACTIVE, &all)))
        return 0;
    IMMDeviceCollection_GetCount(all, &n_dev);
    for (UINT d = 0; d < n_dev; d++)
    {
        IMMDevice *dev = NULL;
        IAudioSessionManager2 *mgr = NULL;
        IAudioSessionEnumerator *list = NULL;
        int count = 0;
        if (SUCCEEDED(IMMDeviceCollection_Item(all, d, &dev)) &&
            SUCCEEDED(IMMDevice_Activate(dev, &IID_IAudioSessionManager2, CLSCTX_ALL, NULL,
                                         (void **)&mgr)) &&
            SUCCEEDED(IAudioSessionManager2_GetSessionEnumerator(mgr, &list)))
            IAudioSessionEnumerator_GetCount(list, &count);
        for (int i = 0; i < count && n < max; i++)
        {
            IAudioSessionControl *c = NULL;
            IAudioSessionControl2 *c2 = NULL;
            AudioSessionState state;
            DWORD pid = 0;
            if (SUCCEEDED(IAudioSessionEnumerator_GetSession(list, i, &c)) &&
                SUCCEEDED(IAudioSessionControl_GetState(c, &state)) &&
                state != AudioSessionStateExpired &&
                SUCCEEDED(IAudioSessionControl_QueryInterface(c, &IID_IAudioSessionControl2,
                                                              (void **)&c2)) &&
                SUCCEEDED(IAudioSessionControl2_GetProcessId(c2, &pid)) && pid &&
                pid != GetCurrentProcessId() && !find_app(apps, n, pid))
            {
                const app_info *old = find_app(known, n_known, pid);
                apps[n] = old ? *old : (app_info){ .pid = pid, .track = -1 };
                if (old || describe(&apps[n]))
                    n++;
            }
            RELEASE(c2);
            RELEASE(c);
        }
        RELEASE(list);
        RELEASE(mgr);
        RELEASE(dev);
    }
    RELEASE(all);
    return n;
}

typedef struct
{
    DWORD pid, parent;
} proc;

static int list_processes(proc **out)
{
    PROCESSENTRY32W e = { .dwSize = sizeof e };
    int n = 0, cap = 0;
    *out = NULL;
    HANDLE h = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    for (BOOL ok = Process32FirstW(h, &e); ok; ok = Process32NextW(h, &e))
    {
        if (n == cap)
        {
            proc *p = realloc(*out, (size_t)(cap = cap ? cap * 2 : 256) * sizeof *p);
            if (!p)
                break;
            *out = p;
        }
        (*out)[n++] = (proc){ e.th32ProcessID, e.th32ParentProcessID };
    }
    CloseHandle(h);
    return n;
}

/* Recording a process includes everything it started, so an application whose
 * ancestor goes to the same track would be heard twice. (If the ancestor goes
 * to another track, its track contains both; Windows offers no way around.) */
static bool covered(const app_info *apps, int n, int i, const proc *procs, int n_procs)
{
    DWORD pid = apps[i].pid;
    for (int depth = 0; depth < 16; depth++)
    {
        DWORD parent = 0;
        for (int k = 0; k < n_procs; k++)
            if (procs[k].pid == pid)
                parent = procs[k].parent;
        if (!parent || parent == pid)
            return false;
        for (int k = 0; k < n; k++)
            /* Ids are reused: a real parent is older than its child. */
            if (apps[k].pid == parent && apps[k].track == apps[i].track &&
                CompareFileTime(&apps[k].born, &apps[i].born) <= 0)
                return true;
        pid = parent;
    }
    return false;
}

static void follow_apps(cb_win_audio *a)
{
    static app_info apps[MAX_APPS]; /* large; there is one watcher */
    int n = list_apps(a->devices, apps, MAX_APPS, a->apps, a->n_apps);
    proc *procs;
    int n_procs = list_processes(&procs);

    for (int i = 0; i < n; i++)
    {
        app_info *p = &apps[i];
        int to = cb_config_route(a->cfg, a->pools, p->title, p->exe, "");
        if (to >= 0 && !routed(a->cfg->tracks[to].source))
            to = -1;
        if (to != p->track || !find_app(a->apps, a->n_apps, p->pid))
            LOGI("audio: %s (%s) -> %s", *p->title ? p->title : p->exe, p->exe,
                 to < 0 ? "only in the mix" : a->cfg->tracks[to].name);
        p->track = to;
    }
    /* Only the watcher changes which sources there are, so it may read them. */
    for (int k = 0; k < MAX_SOURCES; k++)
    {
        source *s = &a->src[k];
        if (s->kind != PROCESS)
            continue;
        const app_info *p = find_app(apps, n, s->pid);
        if (s->dead || !p || p->track != s->track ||
            covered(apps, n, (int)(p - apps), procs, n_procs))
            remove_source(a, s);
    }
    for (int i = 0; i < n; i++)
    {
        app_info *p = &apps[i];
        bool have = p->track < 0 || covered(apps, n, i, procs, n_procs);
        for (int k = 0; k < MAX_SOURCES && !have; k++)
            have = a->src[k].kind == PROCESS && a->src[k].pid == p->pid;
        if (have)
            continue;
        source s = { .kind = PROCESS, .track = p->track, .pid = p->pid };
        HRESULT r = open_process(a, &s);
        if (SUCCEEDED(r))
        {
            add_source(a, &s);
        }
        else
        {
            close_source(&s);
            if (!p->failed)
                LOGW("cannot record the sound of %s (error 0x%08lx); this needs Windows 10 "
                     "version 2004 or later",
                     p->exe, r);
        }
        p->failed = FAILED(r);
    }
    memcpy(a->apps, apps, (size_t)n * sizeof *apps);
    a->n_apps = n;
    free(procs);
}

/* ---- devices ---- */

/* Follows the default device: plugging in a headset must not end the track. */
static void follow_device(cb_win_audio *a, int track, kind k)
{
    IMMDevice *dev = NULL;
    WCHAR id[128] = L"", *p = NULL;
    source *have = NULL;
    if (SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(
            a->devices, k == SPEAKERS ? eRender : eCapture, eConsole, &dev)) &&
        SUCCEEDED(IMMDevice_GetId(dev, &p)))
    {
        wcsncpy(id, p, 127);
        CoTaskMemFree(p);
    }
    for (int i = 0; i < MAX_SOURCES; i++)
        if (a->src[i].kind == k && a->src[i].track == track)
            have = &a->src[i];
    if (have && (have->dead || wcscmp(have->device, id)))
    {
        remove_source(a, have);
        have = NULL;
    }
    if (!have && *id)
    {
        source s = { .kind = k, .track = track };
        wcscpy(s.device, id);
        HRESULT r = open_device(a, &s, dev);
        if (SUCCEEDED(r))
        {
            LOGN("track %s: %s opened", a->cfg->tracks[track].name, k == SPEAKERS ? "output" : "input");
            add_source(a, &s);
        }
        else
        {
            LOGN("track %s: error 0x%08lx", a->cfg->tracks[track].name, r);
            close_source(&s);
        }
    }
    RELEASE(dev);
}

static void *watch_thread(void *arg)
{
    cb_win_audio *a = arg;
    bool com = SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED)), any_routed = false;
    HRESULT r = CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
                                 &IID_IMMDeviceEnumerator, (void **)&a->devices);
    if (FAILED(r))
        LOGE("no sound: the audio service is not available (error 0x%08lx)", r);
    cb_config_load_pools(a->cfg, a->pools);
    for (int i = 0; i < a->cfg->n_tracks; i++)
        any_routed |= routed(a->cfg->tracks[i].source);

    while (!a->stop && a->devices)
    {
        if (atomic_exchange(&a->reload, false))
            cb_config_load_pools(a->cfg, a->pools);
        for (int i = 0; i < a->cfg->n_tracks; i++)
        {
            cb_source s = a->cfg->tracks[i].source;
            if (s == CB_SRC_DESKTOP || s == CB_SRC_ALL)
                follow_device(a, i, SPEAKERS);
            if (s == CB_SRC_MIC || s == CB_SRC_ALL)
                follow_device(a, i, MICROPHONE);
        }
        if (any_routed)
            follow_apps(a);
        WaitForSingleObject(a->wake, WATCH_MS);
    }
    for (int i = 0; i < MAX_SOURCES; i++)
        if (a->src[i].kind != FREE)
            remove_source(a, &a->src[i]);
    RELEASE(a->devices);
    if (com)
        CoUninitialize();
    return NULL;
}

/* ---- mixing ---- */

static int64_t position(const cb_win_audio *a, int64_t ns)
{
    return av_rescale(ns - a->base, CB_RATE, CB_NS);
}

/* Moves what a source has recorded into its track's mix. `sent` is how far the
 * mix has already been handed on. */
static void drain(cb_win_audio *a, source *s, int64_t sent)
{
    for (;;)
    {
        UINT32 n = 0;
        HRESULT r = IAudioCaptureClient_GetNextPacketSize(s->capture, &n);
        if (FAILED(r))
            s->dead = true;
        if (FAILED(r) || !n)
            return;
        BYTE *data;
        DWORD flags;
        UINT64 qpc = 0;
        r = IAudioCaptureClient_GetBuffer(s->capture, &data, &n, &flags, NULL, &qpc);
        if (FAILED(r))
        {
            s->dead = true;
            return;
        }
        if (r != S_OK) /* empty after all */
            return;
        int64_t now = cb_now_ns(), ts = (int64_t)qpc * 100;
        if ((flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) || ts > now || ts < now - 2 * CB_NS)
            ts = now - n * CB_NS / CB_RATE;
        int64_t at = position(a, ts);
        /* Timestamps wobble; samples follow each other. */
        if (s->next < 0 || llabs(at - s->next) > JITTER)
            s->next = at;
        at = s->next;
        s->next += n;
        if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT))
        {
            const float (*in)[CB_CHANNELS] = (const void *)data;
            float (*mix)[CB_CHANNELS] = a->mix[s->track];
            int64_t from = FFMAX(at, sent), to = FFMIN(at + n, sent + MIX);
            for (int64_t p = from; p < to; p++)
                for (int c = 0; c < CB_CHANNELS; c++)
                    mix[p & (MIX - 1)][c] += in[p - at][c];
        }
        IAudioCaptureClient_ReleaseBuffer(s->capture, n);
    }
}

static void *mix_thread(void *arg)
{
    cb_win_audio *a = arg;
    bool com = SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED));
    int64_t sent = 0;
    cb_thread_urgent();
    while (!a->stop)
    {
        WaitForSingleObject(a->data, 10);
        cb_lock(&a->lock);
        for (int i = 0; i < MAX_SOURCES; i++)
            if (a->src[i].kind != FREE && !a->src[i].dead)
                drain(a, &a->src[i], sent);
        cb_unlock(&a->lock);

        int64_t upto = position(a, cb_now_ns()) - LATE;
        if (upto - sent > MIX)
        { /* the PC slept; the recorder fills the hole */
            for (int t = 0; t < a->cfg->n_tracks; t++)
                memset(a->mix[t], 0, MIX * sizeof *a->mix[t]);
            sent = upto;
        }
        for (; sent + BLOCK <= upto; sent += BLOCK)
            for (int t = 0; t < a->cfg->n_tracks; t++)
            {
                float out[BLOCK][CB_CHANNELS];
                for (int i = 0; i < BLOCK; i++)
                {
                    float *m = a->mix[t][(sent + i) & (MIX - 1)];
                    memcpy(out[i], m, sizeof out[i]);
                    memset(m, 0, sizeof out[i]);
                }
                cb_recorder_audio(a->rec, t, out[0], BLOCK,
                                  a->base + av_rescale(sent, CB_NS, CB_RATE));
            }
    }
    if (com)
        CoUninitialize();
    return NULL;
}

cb_win_audio *cb_win_audio_start(const cb_config *cfg, cb_recorder *rec)
{
    cb_win_audio *a = calloc(1, sizeof *a);
    if (!a)
        return NULL;
    a->cfg = cfg;
    a->rec = rec;
    a->base = cb_now_ns();
    cb_mutex_init(&a->lock);
    a->data = CreateEventW(NULL, FALSE, FALSE, NULL);
    a->wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    bool ok = a->data && a->wake;
    for (int i = 0; i < cfg->n_tracks; i++)
        ok &= (a->mix[i] = calloc(MIX, sizeof *a->mix[i])) != NULL;
    ok = ok && !cb_thread_start(&a->mixer, mix_thread, a, "mix");
    a->mixer_runs = ok;
    if (ok && cb_thread_start(&a->watcher, watch_thread, a, "watch"))
    {
        a->watcher = 0;
        ok = false;
    }
    if (!ok)
        cb_win_audio_stop(&a);
    return a;
}

void cb_win_audio_stop(cb_win_audio **pa)
{
    cb_win_audio *a = *pa;
    if (!a)
        return;
    a->stop = true;
    if (a->wake)
        SetEvent(a->wake);
    if (a->mixer_runs)
        cb_thread_join(a->mixer);
    if (a->watcher)
        cb_thread_join(a->watcher);
    for (int i = 0; i < CB_MAX_TRACKS; i++)
    {
        free(a->mix[i]);
        cb_pool_free(&a->pools[i]);
    }
    if (a->data)
        CloseHandle(a->data);
    if (a->wake)
        CloseHandle(a->wake);
    cb_mutex_destroy(&a->lock);
    free(a);
    *pa = NULL;
}

void cb_win_audio_reload_pools(cb_win_audio *a)
{
    a->reload = true;
    SetEvent(a->wake);
}

int cb_win_audio_each_app(const cb_config *cfg,
                          void (*cb)(const char *, const char *, const char *, int),
                          char *err, size_t errn)
{
    IMMDeviceEnumerator *devices = NULL;
    app_info *apps = calloc(MAX_APPS, sizeof *apps);
    cb_pool pools[CB_MAX_TRACKS] = { 0 };
    bool com = SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED));
    HRESULT r = CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
                                 &IID_IMMDeviceEnumerator, (void **)&devices);
    if (FAILED(r) || !apps)
    {
        snprintf(err, errn, "the audio service is not available (error 0x%08lx)", r);
    }
    else
    {
        cb_config_load_pools(cfg, pools);
        int n = list_apps(devices, apps, MAX_APPS, NULL, 0);
        for (int i = 0; i < n; i++)
            cb(cb_app_identity(apps[i].title, apps[i].exe, ""),
               *apps[i].title ? apps[i].title : apps[i].exe, apps[i].exe,
               cb_config_route(cfg, pools, apps[i].title, apps[i].exe, ""));
        for (int i = 0; i < CB_MAX_TRACKS; i++)
            cb_pool_free(&pools[i]);
    }
    bool ok = SUCCEEDED(r) && apps;
    RELEASE(devices);
    if (com)
        CoUninitialize();
    free(apps);
    return ok ? 0 : -1;
}
