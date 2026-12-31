/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Records the primary monitor with Desktop Duplication: no border around the
 * screen, no question to the user, and it works with full-screen games. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>

#include "core/os.h"
#include "platform/windows/card.h"
#include "platform/windows/internal.h"
#include "platform/windows/picture.h"

#include <libavutil/frame.h>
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
#define RETRY_MS 200

struct cb_win_video
{
    const cb_config *cfg;
    cb_recorder *rec;
    cb_thread thread;
    HANDLE started, timer;
    atomic_bool stop;
    atomic_llong shown; /* pictures on the screen, also those not taken; -1: not known */
    bool ok;
    char err[256];
    AVFrame *frame;
    int64_t due; /* do not take another picture before this */
    int64_t lost, look_at, memory_told;

    ID3D11Device *dev;
    ID3D11DeviceContext *ctx;
    IDXGIOutputDuplication *dup;
    cb_picture *picture; /* NULL until the first one has come */
    cb_card *card;       /* where frames stay on the graphics card; NULL: they go through memory */
    bool amd, nvidia;    /* whose card it is */
    bool no_card;        /* it was tried */
    bool told_memory;    /* why frames do not stay on it */
    LUID gpu;
    int refused; /* times in a row that the screen could not be had */
    DXGI_MODE_ROTATION rotation;
    bool told;         /* which GPU */
    float white, peak; /* of a screen in HDR, in cd/m2; 0: not in HDR */
    uint8_t *shape;
    UINT shape_size;
    DXGI_OUTDUPL_POINTER_SHAPE_INFO shape_info;
    bool shape_new; /* the picture does not have it yet */
    int cx, cy;
    bool cursor_on;

    /* without Desktop Duplication */
    HDC screen, mem;
    HBITMAP bitmap;
    HGDIOBJ old;
    uint8_t *bits;
    int w, h;
};

/* Sleep() is as coarse as 16 ms. */
static void sleep_until(cb_win_video *v, int64_t t)
{
    int64_t left = t - cb_now_ns();
    if (left <= 0)
        return;
    LARGE_INTEGER rel = { .QuadPart = -(left / 100) };
    if (v->timer && SetWaitableTimer(v->timer, &rel, 0, NULL, NULL, FALSE))
        WaitForSingleObject(v->timer, 1000);
    else
        cb_sleep_ms((int)(left / 1000000));
}

static void deliver(cb_win_video *v, enum AVPixelFormat format, uint8_t *px, int stride, int w, int h,
                    int64_t ts)
{
    bool nv12 = format == AV_PIX_FMT_NV12;
    AVFrame *f = v->frame;
    f->width = w;
    f->height = h;
    f->format = format;
    f->colorspace = nv12 ? AVCOL_SPC_BT709 : AVCOL_SPC_RGB;
    f->color_range = nv12 ? AVCOL_RANGE_MPEG : AVCOL_RANGE_JPEG;
    f->data[0] = px;
    f->data[1] = nv12 ? px + (size_t)stride * h : NULL;
    f->linesize[0] = stride;
    f->linesize[1] = nv12 ? stride : 0;
    cb_recorder_video(v->rec, f, ts);
    f->data[0] = f->data[1] = NULL;
}

/* ---- Desktop Duplication ---- */

/* Worth waiting out: another mode is being set, the lock screen or a UAC
 * prompt is showing, or the graphics driver restarted. */
static bool transient(HRESULT r)
{
    return r == DXGI_ERROR_ACCESS_LOST || r == E_ACCESSDENIED || r == DXGI_ERROR_SESSION_DISCONNECTED ||
           r == DXGI_ERROR_MODE_CHANGE_IN_PROGRESS || r == DXGI_ERROR_DEVICE_REMOVED ||
           r == DXGI_ERROR_DEVICE_RESET || r == DXGI_ERROR_NOT_FOUND || r == DXGI_ERROR_INVALID_CALL;
}

static void device_close(cb_win_video *v)
{
    RELEASE(v->dup);
    cb_picture_free(&v->picture);
    cb_card_close(&v->card);
    RELEASE(v->ctx);
    RELEASE(v->dev);
}

/* An encoder that reads frames on the card is tied to this device, and a new encoder means a clip in two parts. So
 * it stays, if it still works, while the lock screen is up or a game changes to full screen. */
static void dup_close(cb_win_video *v)
{
    if (!v->card || FAILED(ID3D11Device_GetDeviceRemovedReason(v->dev)))
        device_close(v);
    RELEASE(v->dup);
    cb_picture_free(&v->picture);
}

/* The adapter and output showing the primary monitor, whose corner is 0, 0. */
static HRESULT find_primary(IDXGIAdapter1 **adapter, IDXGIOutput1 **output)
{
    IDXGIFactory1 *fac;
    HRESULT r = CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&fac);
    if (FAILED(r))
        return r;
    r = DXGI_ERROR_NOT_FOUND;
    IDXGIAdapter1 *a;
    for (UINT i = 0; FAILED(r) && IDXGIFactory1_EnumAdapters1(fac, i, &a) == S_OK; i++)
    {
        IDXGIOutput *o;
        for (UINT k = 0; FAILED(r) && IDXGIAdapter1_EnumOutputs(a, k, &o) == S_OK; k++)
        {
            DXGI_OUTPUT_DESC d;
            if (SUCCEEDED(IDXGIOutput_GetDesc(o, &d)) && d.AttachedToDesktop &&
                !d.DesktopCoordinates.left && !d.DesktopCoordinates.top)
                r = IDXGIOutput_QueryInterface(o, &IID_IDXGIOutput1, (void **)output);
            RELEASE(o);
        }
        if (SUCCEEDED(r))
            *adapter = a;
        else
            RELEASE(a);
    }
    RELEASE(fac);
    return r;
}

/* How bright Windows shows normal white on this screen in HDR, which people can set. */
static float normal_white(const WCHAR *screen)
{
    UINT32 np = 0, nm = 0;
    float white = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm))
        return 200;
    DISPLAYCONFIG_PATH_INFO *paths = calloc(np + 1, sizeof *paths);
    DISPLAYCONFIG_MODE_INFO *modes = calloc(nm + 1, sizeof *modes);
    if (paths && modes && !QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths, &nm, modes, NULL))
    {
        for (UINT32 i = 0; i < np && !white; i++)
        {
            DISPLAYCONFIG_SOURCE_DEVICE_NAME n = { .header = { DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof n, paths[i].sourceInfo.adapterId, paths[i].sourceInfo.id } };
            DISPLAYCONFIG_SDR_WHITE_LEVEL l = { .header = { DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, sizeof l, paths[i].targetInfo.adapterId, paths[i].targetInfo.id } };
            if (!DisplayConfigGetDeviceInfo(&n.header) && !wcscmp(n.viewGdiDeviceName, screen) &&
                !DisplayConfigGetDeviceInfo(&l.header))
                white = (float)l.SDRWhiteLevel * 80 / 1000;
        }
    }
    free(paths);
    free(modes);
    return white >= 80 ? white : 200;
}

/* The usual way gives a screen in HDR with its highlights cut off. */
static bool dup_open_hdr(cb_win_video *v, IDXGIOutput1 *output)
{
    static const DXGI_FORMAT formats[] = { DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_B8G8R8A8_UNORM };
    IDXGIOutput6 *o = NULL;
    DXGI_OUTPUT_DESC1 d;
    float was = v->white;
    v->white = 0;
    if (SUCCEEDED(IDXGIOutput1_QueryInterface(output, &IID_IDXGIOutput6, (void **)&o)) &&
        SUCCEEDED(IDXGIOutput6_GetDesc1(o, &d)) && d.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 &&
        SUCCEEDED(IDXGIOutput6_DuplicateOutput1(o, (IUnknown *)v->dev, 0, 2, formats, &v->dup)))
    {
        v->white = normal_white(d.DeviceName);
        v->peak = d.MaxLuminance > 0 ? d.MaxLuminance : 1000;
        if (!was)
            LOGI("the screen is in HDR (white at %.0f, up to %.0f cd/m2); clips get normal colours",
                 v->white, v->peak);
    }
    RELEASE(o);
    return v->dup != NULL;
}

/* For the log, once. */
static void tell_gpu(cb_win_video *v, IDXGIAdapter1 *a)
{
    DXGI_ADAPTER_DESC1 d;
    LARGE_INTEGER n;
    char name[256];
    if (v->told || FAILED(IDXGIAdapter1_GetDesc1(a, &d)) ||
        !WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, name, sizeof name, NULL, NULL))
        return;
    if (FAILED(IDXGIAdapter1_CheckInterfaceSupport(a, &IID_IDXGIDevice, &n)))
        n.QuadPart = 0;
    LOGI("the screen is on %s, driver %d.%d.%d.%d", name, HIWORD(n.HighPart), LOWORD(n.HighPart),
         HIWORD(n.LowPart), LOWORD(n.LowPart));
    v->told = true;
}

/* What the encoder gets is drawn on the graphics card, and a game that keeps it busy may let that wait for long. It is
 * very little work, so it may go first. */
static void ask_priority(cb_win_video *v)
{
    IDXGIDevice *d = NULL;
    HRESULT r = ID3D11Device_QueryInterface(v->dev, &IID_IDXGIDevice, (void **)&d);
    if (SUCCEEDED(r))
        r = IDXGIDevice_SetGPUThreadPriority(d, 7); /* the highest that is relative to other programs */
    LOGN("asked to go first on the graphics card: %s (0x%08lx)", SUCCEEDED(r) ? "granted" : "refused", r);
    RELEASE(d);
}

/* For the log, when frames were lost: does Windows have to move things out of the graphics card's memory? */
static void tell_card_memory(cb_win_video *v)
{
    if (!v->dev || cb_now_ns() < v->look_at)
        return;
    v->look_at = cb_now_ns() + CB_NS;
    cb_status s;
    cb_recorder_status(v->rec, &s);
    if (s.dropped == v->lost || (v->memory_told && cb_now_ns() - v->memory_told < 10 * CB_NS))
        return;
    v->lost = s.dropped;
    v->memory_told = cb_now_ns();
    IDXGIDevice *d = NULL;
    IDXGIAdapter *a = NULL;
    IDXGIAdapter3 *a3 = NULL;
    DXGI_QUERY_VIDEO_MEMORY_INFO m;
    if (SUCCEEDED(ID3D11Device_QueryInterface(v->dev, &IID_IDXGIDevice, (void **)&d)) && SUCCEEDED(IDXGIDevice_GetAdapter(d, &a)) &&
        SUCCEEDED(IDXGIAdapter_QueryInterface(a, &IID_IDXGIAdapter3, (void **)&a3)) &&
        SUCCEEDED(IDXGIAdapter3_QueryVideoMemoryInfo(a3, 0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &m)))
        LOGN("frames were lost; of the graphics card's memory Trophy uses %.2f GB, and Windows would give it %.2f",
             (double)m.CurrentUsage / 1e9, (double)m.Budget / 1e9);
    RELEASE(a3);
    RELEASE(a);
    RELEASE(d);
}

/* Whether the encoder may read textures of this device: AMD's does, and NVIDIA's if it is to do without CUDA. */
static bool may_share(const cb_win_video *v)
{
    return v->cfg->direct && (v->amd || (v->nvidia && !strcmp(v->cfg->nvidia, "d3d11")));
}

static HRESULT dup_open(cb_win_video *v)
{
    IDXGIAdapter1 *adapter = NULL;
    IDXGIOutput1 *output = NULL;
    HRESULT r = find_primary(&adapter, &output);
    const bool found = SUCCEEDED(r);
    DXGI_ADAPTER_DESC1 a = { 0 };
    if (SUCCEEDED(r))
        r = IDXGIAdapter1_GetDesc1(adapter, &a);
    if (SUCCEEDED(r))
    {
        if (v->dev && memcmp(&a.AdapterLuid, &v->gpu, sizeof v->gpu))
            device_close(v);
        v->gpu = a.AdapterLuid;
        v->amd = a.VendorId == 0x1002;
        v->nvidia = a.VendorId == 0x10de;
        cb_recorder_card_memory(v->rec, (int64_t)a.DedicatedVideoMemory);
    }
    /* It must be the GPU that drives the monitor, not merely the fastest. If the encoder is to use the device too, it
     * has to be one for video, which not every driver has. */
    for (int video = may_share(v); SUCCEEDED(r) && !v->dev && video >= 0; video--)
    {
        r = D3D11CreateDevice((IDXGIAdapter *)adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL,
                              video ? D3D11_CREATE_DEVICE_VIDEO_SUPPORT : 0, NULL, 0, D3D11_SDK_VERSION, &v->dev, NULL, &v->ctx);
        if (FAILED(r) && video)
            r = S_OK;
        if (v->dev)
            ask_priority(v);
    }
    if (SUCCEEDED(r) && !dup_open_hdr(v, output))
        r = IDXGIOutput1_DuplicateOutput(output, (IUnknown *)v->dev, &v->dup);
    if (SUCCEEDED(r))
    {
        DXGI_OUTDUPL_DESC d;
        IDXGIOutputDuplication_GetDesc(v->dup, &d);
        v->rotation = d.Rotation;
        tell_gpu(v, adapter);
    }
    RELEASE(output);
    RELEASE(adapter);
    /* If it is not only that nobody may see the screen now, a fresh device may help. */
    v->refused = FAILED(r) && r != E_ACCESSDENIED && found ? v->refused + 1 : 0;
    if (FAILED(r) && (!transient(r) || v->refused % 25 == 24))
        device_close(v);
    else if (FAILED(r))
        dup_close(v);
    return r;
}

static HRESULT keep_picture(cb_win_video *v, IDXGIResource *res)
{
    ID3D11Texture2D *tex;
    HRESULT r = IDXGIResource_QueryInterface(res, &IID_ID3D11Texture2D, (void **)&tex);
    if (FAILED(r))
        return r;
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc(tex, &d);
    if (!v->picture)
    {
        bool hdr = d.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
        if (!hdr && d.Format != DXGI_FORMAT_B8G8R8A8_UNORM)
        {
            LOGE("unexpected screen format %d", d.Format);
            r = E_NOTIMPL;
        }
        else
        {
            r = cb_picture_open(&v->picture, v->dev, (int)d.Width, (int)d.Height, v->rotation,
                                hdr ? v->white : 0, v->peak);
            v->shape_new = v->shape_info.Width > 0; /* the cursor may still look the same */
        }
    }
    if (SUCCEEDED(r))
    {
        if (v->card)
            cb_card_lock(v->card);
        r = cb_picture_take(v->picture, tex);
        if (v->card)
            cb_card_unlock(v->card);
    }
    RELEASE(tex);
    return r;
}

static void update_cursor(cb_win_video *v, const DXGI_OUTDUPL_FRAME_INFO *info)
{
    if (info->LastMouseUpdateTime.QuadPart)
    {
        v->cursor_on = info->PointerPosition.Visible;
        v->cx = info->PointerPosition.Position.x;
        v->cy = info->PointerPosition.Position.y;
    }
    if (!info->PointerShapeBufferSize)
        return;
    if (info->PointerShapeBufferSize > v->shape_size)
    {
        uint8_t *p = realloc(v->shape, info->PointerShapeBufferSize);
        if (!p)
            return;
        v->shape = p;
        v->shape_size = info->PointerShapeBufferSize;
    }
    UINT got;
    v->shape_new = SUCCEEDED(IDXGIOutputDuplication_GetFramePointerShape(v->dup, v->shape_size, v->shape,
                                                                         &got, &v->shape_info));
}

static void card_open(cb_win_video *v)
{
    char err[200];
    int w, h;
    cb_picture_size(v->picture, &w, &h);
    if (v->card && cb_card_fits(v->card, w, h))
        return;
    cb_card_close(&v->card);
    if (v->no_card)
        return;
    if (!may_share(v))
    {
        if (!strcmp(v->cfg->nvidia, "d3d11") && !v->told_memory) /* people chose that, and will ask */
            LOGN("frames go through memory: %s", v->cfg->direct ? "the screen is not on the NVIDIA card" : "as set (direct = 0)");
        v->told_memory = true;
        return;
    }
    if (!(v->card = cb_card_open(v->dev, w, h, v->nvidia, err, sizeof err)))
    {
        LOGN("frames go through memory: %s", err);
        v->no_card = true;
    }
}

/* False if it has to go through memory. */
static bool send_from_card(cb_win_video *v, int64_t ts)
{
    AVFrame *f;
    ID3D11RenderTargetView *luma, *chroma;
    card_open(v);
    if (!v->card)
        return false;
    if (cb_card_frame(v->card, &f, &luma, &chroma) < 0)
    {
        LOGW("the graphics card has no room for more frames; they go through memory from now on");
        cb_card_close(&v->card);
        v->no_card = true;
        return false; /* which takes another encoder: see cb_venc_fits */
    }
    cb_card_lock(v->card);
    cb_picture_draw(v->picture, v->cfg->cursor && v->cursor_on, v->cx, v->cy, luma, chroma);
    cb_card_unlock(v->card);
    cb_recorder_video(v->rec, f, ts);
    av_frame_free(&f);
    if (!cb_recorder_direct(v->rec))
    {
        LOGN("frames go through memory: the encoder does not read them on the card");
        cb_card_close(&v->card);
        v->no_card = true;
    }
    return true;
}

static HRESULT send_picture(cb_win_video *v, int64_t ts)
{
    uint8_t *px;
    int stride, w, h;
    if (v->shape_new)
        cb_picture_shape(v->picture, &v->shape_info, v->shape);
    v->shape_new = false;
    if (send_from_card(v, ts))
        return S_OK;
    HRESULT r = cb_picture_fetch(v->picture, v->cfg->cursor && v->cursor_on, v->cx, v->cy, &px, &stride,
                                 &w, &h);
    if (FAILED(r))
        return r;
    deliver(v, AV_PIX_FMT_NV12, px, stride, w, h, ts);
    cb_picture_done(v->picture);
    return S_OK;
}

static HRESULT dup_next(cb_win_video *v)
{
    DXGI_OUTDUPL_FRAME_INFO info;
    IDXGIResource *res = NULL;
    HRESULT r = IDXGIOutputDuplication_AcquireNextFrame(v->dup, 100, &info, &res);
    if (r == DXGI_ERROR_WAIT_TIMEOUT)
        return S_OK; /* nothing moved */
    if (FAILED(r))
        return r;
    int64_t now = cb_now_ns(), ts = now;
    bool drawn = info.LastPresentTime.QuadPart != 0;
    v->shown += info.AccumulatedFrames;
    update_cursor(v, &info);
    if (drawn || !v->picture)
        r = keep_picture(v, res);
    RELEASE(res);
    IDXGIOutputDuplication_ReleaseFrame(v->dup);
    if (FAILED(r))
        return r;
    if (!drawn && !(v->cfg->cursor && info.LastMouseUpdateTime.QuadPart))
        return S_OK;

    LARGE_INTEGER freq;
    int64_t at = drawn ? info.LastPresentTime.QuadPart : info.LastMouseUpdateTime.QuadPart;
    QueryPerformanceFrequency(&freq);
    at = at / freq.QuadPart * CB_NS + at % freq.QuadPart * CB_NS / freq.QuadPart;
    if (at > now - CB_NS && at <= now)
        ts = at;
    /* Less than a whole frame, so as not to miss the next one by a hair. */
    v->due = ts + CB_NS * 3 / 4 / v->cfg->fps;
    return send_picture(v, ts);
}

/* ---- GDI: slow, but works in remote sessions and virtual machines ---- */

static void gdi_close(cb_win_video *v)
{
    if (v->mem)
    {
        if (v->old)
            SelectObject(v->mem, v->old);
        DeleteDC(v->mem);
    }
    if (v->bitmap)
        DeleteObject(v->bitmap);
    if (v->screen)
        ReleaseDC(NULL, v->screen);
    v->mem = NULL;
    v->bitmap = NULL;
    v->old = NULL;
    v->screen = NULL;
}

static bool gdi_open(cb_win_video *v)
{
    v->w = GetSystemMetrics(SM_CXSCREEN);
    v->h = GetSystemMetrics(SM_CYSCREEN);
    BITMAPINFO bi = { .bmiHeader = { sizeof bi.bmiHeader, v->w, -v->h, 1, 32, BI_RGB } };
    v->screen = GetDC(NULL);
    v->mem = v->screen ? CreateCompatibleDC(v->screen) : NULL;
    v->bitmap = v->mem ? CreateDIBSection(v->mem, &bi, DIB_RGB_COLORS, (void **)&v->bits, NULL, 0)
                       : NULL;
    if (!v->bitmap)
    {
        gdi_close(v);
        return false;
    }
    v->old = SelectObject(v->mem, v->bitmap);
    return true;
}

static bool gdi_next(cb_win_video *v)
{
    if (v->w != GetSystemMetrics(SM_CXSCREEN) || v->h != GetSystemMetrics(SM_CYSCREEN))
    {
        gdi_close(v);
        if (!gdi_open(v))
            return false;
    }
    int64_t ts = cb_now_ns();
    v->due = FFMAX(v->due + CB_NS / v->cfg->fps, ts - CB_NS / v->cfg->fps);
    if (!BitBlt(v->mem, 0, 0, v->w, v->h, v->screen, 0, 0, SRCCOPY | CAPTUREBLT))
        return true; /* the lock screen is up */
    CURSORINFO ci = { .cbSize = sizeof ci };
    ICONINFO ii;
    if (v->cfg->cursor && GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING) &&
        GetIconInfo(ci.hCursor, &ii))
    {
        DrawIconEx(v->mem, ci.ptScreenPos.x - (int)ii.xHotspot,
                   ci.ptScreenPos.y - (int)ii.yHotspot, ci.hCursor, 0, 0, 0, NULL, DI_NORMAL);
        DeleteObject(ii.hbmMask);
        if (ii.hbmColor)
            DeleteObject(ii.hbmColor);
    }
    GdiFlush();
    deliver(v, AV_PIX_FMT_BGR0, v->bits, v->w * 4, v->w, v->h, ts);
    return true;
}

/* ---- */

static void *video_thread(void *arg)
{
    cb_win_video *v = arg;
    cb_thread_urgent();
    HRESULT r = dup_open(v);
    bool gdi = FAILED(r) && !transient(r);
    v->ok = !gdi || gdi_open(v);
    if (!v->ok)
        snprintf(v->err, sizeof v->err, "cannot capture the screen (error 0x%08lx)", r);
    else if (gdi)
    {
        LOGW("fast screen capture is not available here (error 0x%08lx); using a slow way", r);
        v->shown = -1;
    }
    bool ok = v->ok;
    SetEvent(v->started); /* from here on, err belongs to the other thread */

    while (ok && !v->stop)
    {
        sleep_until(v, v->due);
        if (gdi)
        {
            if (!(ok = gdi_next(v)))
                cb_recorder_fail(v->rec, "screen capture ended");
            continue;
        }
        tell_card_memory(v);
        r = v->dup ? dup_next(v) : dup_open(v);
        if (SUCCEEDED(r))
            continue;
        LOGN("screen capture interrupted: 0x%08lx", r);
        dup_close(v);
        if (transient(r))
        {
            cb_sleep_ms(RETRY_MS);
        }
        else
        {
            char msg[80];
            snprintf(msg, sizeof msg, "screen capture failed (error 0x%08lx)", r);
            cb_recorder_fail(v->rec, msg);
            ok = false;
        }
    }
    device_close(v);
    gdi_close(v);
    return NULL;
}

bool cb_win_video_shown(cb_win_video *v, int64_t *pictures, int *hz)
{
    DEVMODEW m = { .dmSize = sizeof m };
    *pictures = v->shown;
    *hz = EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &m) ? (int)m.dmDisplayFrequency : 0;
    return *pictures >= 0;
}

cb_win_video *cb_win_video_start(const cb_config *cfg, cb_recorder *rec, char *err, size_t errn)
{
    cb_win_video *v = calloc(1, sizeof *v);
    if (!v)
        return NULL;
    v->cfg = cfg;
    v->rec = rec;
    v->frame = av_frame_alloc();
    v->started = CreateEventW(NULL, TRUE, FALSE, NULL);
    v->timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                      TIMER_ALL_ACCESS);
    if (!v->frame || !v->started || cb_thread_start(&v->thread, video_thread, v, "screen"))
    {
        snprintf(err, errn, "out of memory");
        av_frame_free(&v->frame);
        if (v->started)
            CloseHandle(v->started);
        free(v);
        return NULL;
    }
    WaitForSingleObject(v->started, INFINITE);
    if (!v->ok)
    {
        snprintf(err, errn, "%s", v->err);
        cb_win_video_stop(&v);
    }
    return v;
}

void cb_win_video_stop(cb_win_video **pv)
{
    cb_win_video *v = *pv;
    if (!v)
        return;
    v->stop = true;
    cb_thread_join(v->thread);
    CloseHandle(v->started);
    if (v->timer)
        CloseHandle(v->timer);
    av_frame_free(&v->frame);
    free(v->shape);
    free(v);
    *pv = NULL;
}
