/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Records what the graphics driver is showing, without asking the desktop.
 * trophy-clips-kms gets us the buffers; the GPU puts them together (the mouse cursor
 * and video are often separate layers) and converts them to what encoders take. */
#include "core/os.h"
#include "platform/linux/internal.h"
#include "platform/linux/kms_proto.h"
#include "platform/linux/nv12.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <drm_fourcc.h>
#include <drm_mode.h>
#include <errno.h>
#include <fcntl.h>
#include <gbm.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <xcb/randr.h>
#include <xcb/xcb.h>

extern char **environ;

#define SLOTS 2 /* pictures on their way from the GPU */

struct cb_kms
{
    const cb_config *cfg;
    cb_recorder *rec;
    cb_thread thread;
    bool running;
    atomic_bool stop;
    int sock;
    pid_t helper;
    cb_kms_request want;
    cb_kms_reply re;
    int fds[CB_KMS_FDS];
    uint32_t n_fds;

    int card;
    struct gbm_device *gbm;
    EGLDisplay dpy;
    EGLContext ctx;
    GLuint prog, tex, target, fbo, pbo[SLOTS];
    GLint u_pos, u_src;
    cb_nv12 nv12;
    int screen; /* the card the monitor is on, to ask about HDR; -1: unknown */
    uint32_t connector;
    float peak; /* of a screen in HDR, in cd/m2; 0: not in HDR */
    int64_t peak_due;
    bool wayland;
    cb_kms_reply seen; /* what the last picture was made of */
    int64_t seen_until;
    int64_t ts[SLOTS]; /* 0: empty */
    int slot, w, h;
    AVFrame *frame;
    PFNEGLCREATEIMAGEKHRPROC create_image;
    PFNEGLDESTROYIMAGEKHRPROC destroy_image;
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC image_to_texture;
};

/* ---- helper ---- */

static void helper_path(char *out, size_t n)
{
    char exe[512];
    const char *o = getenv("TROPHY_KMS_HELPER"); /* for tests */
    ssize_t len = readlink("/proc/self/exe", exe, sizeof exe - 1);
    exe[len > 0 ? len : 0] = 0;
    char *slash = strrchr(exe, '/');
    if (slash)
        *slash = 0;
    snprintf(out, n, "%s", o ? o : "");
    if (!o)
        snprintf(out, n, "%s/trophy-clips-kms", exe); /* beside us when not installed */
    if (!o && access(out, X_OK))
        snprintf(out, n, "%s/../lib/trophy-clips/trophy-clips-kms", exe);
}

static int start_helper(cb_kms *k)
{
    char path[600];
    int sv[2], e;
    helper_path(path, sizeof path);
    if (access(path, X_OK))
        return -errno;
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv))
        return -errno;
    struct timeval tv = { .tv_sec = 3 };
    setsockopt(sv[0], SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    /* dup2 onto itself would keep the close-on-exec flag */
    int end = fcntl(sv[1], F_DUPFD_CLOEXEC, CB_KMS_SOCKET + 1);
    close(sv[1]);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, end, CB_KMS_SOCKET);
    char *argv[] = { path, NULL };
    e = end < 0 ? EMFILE : posix_spawn(&k->helper, path, &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    if (end >= 0)
        close(end);
    if (e)
    {
        k->helper = 0;
        close(sv[0]);
        return -e;
    }
    k->sock = sv[0];
    return 0;
}

static void drop_fds(cb_kms *k)
{
    while (k->n_fds)
        close(k->fds[--k->n_fds]);
}

/* Asks what is on the screen; 0 or a negative errno. */
static int look(cb_kms *k)
{
    union
    {
        char buf[CMSG_SPACE(CB_KMS_FDS * sizeof(int))];
        struct cmsghdr align;
    } c;
    struct iovec io = { &k->re, sizeof k->re };
    struct msghdr m = { .msg_iov = &io, .msg_iovlen = 1, .msg_control = c.buf, .msg_controllen = sizeof c.buf };
    drop_fds(k);
    if (send(k->sock, &k->want, sizeof k->want, MSG_NOSIGNAL) != sizeof k->want)
        return -EPIPE;
    ssize_t n = recvmsg(k->sock, &m, MSG_CMSG_CLOEXEC);
    for (struct cmsghdr *h = n > 0 ? CMSG_FIRSTHDR(&m) : NULL; h; h = CMSG_NXTHDR(&m, h))
        if (h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS)
        {
            k->n_fds = (uint32_t)((h->cmsg_len - CMSG_LEN(0)) / sizeof(int));
            memcpy(k->fds, CMSG_DATA(h), k->n_fds * sizeof(int));
        }
    if (n != sizeof k->re)
        return -EPIPE;
    if (k->re.n_layers > CB_KMS_LAYERS || k->re.n_fds != k->n_fds)
        return -EPROTO;
    return -k->re.error;
}

/* The primary monitor, which only the X server knows; Wayland desktops tell
 * theirs too. Leaves name empty if there is no telling. */
static void primary_monitor(char *name, size_t n)
{
    xcb_connection_t *c = xcb_connect(NULL, NULL);
    if (!xcb_connection_has_error(c))
    {
        xcb_window_t root = xcb_setup_roots_iterator(xcb_get_setup(c)).data->root;
        xcb_randr_get_output_primary_reply_t *p = xcb_randr_get_output_primary_reply(
            c, xcb_randr_get_output_primary(c, root), NULL);
        xcb_randr_get_output_info_reply_t *o = p && p->output ? xcb_randr_get_output_info_reply(
                                                                    c, xcb_randr_get_output_info(c, p->output, 0), NULL)
                                                              : NULL;
        if (o)
            snprintf(name, n, "%.*s", xcb_randr_get_output_info_name_length(o),
                     (const char *)xcb_randr_get_output_info_name(o));
        free(o);
        free(p);
    }
    xcb_disconnect(c);
}

/* ---- GPU ---- */

static const char vertex[] =
    "#version 300 es\n"
    "uniform vec4 pos;\n" /* left, top, right, bottom in clip space */
    "uniform mat3 src;\n" /* corner of the quad -> texture */
    "out vec2 uv;\n"
    "void main() {\n"
    "  vec2 c = vec2(gl_VertexID & 1, gl_VertexID >> 1);\n"
    "  uv = (src * vec3(c, 1.0)).xy;\n"
    "  gl_Position = vec4(mix(pos.xy, pos.zw, c), 0.0, 1.0);\n"
    "}\n";
static const char fragment[] =
    "#version 300 es\n"
    "#extension GL_OES_EGL_image_external_essl3 : require\n"
    "precision highp float;\n"
    "uniform samplerExternalOES tex;\n"
    "in vec2 uv;\n"
    "out vec4 color;\n"
    "void main() { color = texture(tex, uv); }\n";

/* ---- HDR ---- */

/* Everybody may read this, so the helper needs not know. */
static bool connector_prop(int fd, uint32_t connector, const char *name, uint64_t *v)
{
    bool found = false;
    drmModeObjectProperties *o = drmModeObjectGetProperties(fd, connector, DRM_MODE_OBJECT_CONNECTOR);
    for (uint32_t i = 0; o && i < o->count_props && !found; i++)
    {
        drmModePropertyRes *p = drmModeGetProperty(fd, o->props[i]);
        if (p && !strcmp(p->name, name))
        {
            *v = o->prop_values[i];
            found = true;
        }
        drmModeFreeProperty(p);
    }
    drmModeFreeObjectProperties(o);
    return found;
}

static void find_screen(cb_kms *k)
{
    for (int c = 0; c < 8 && k->screen < 0; c++)
    {
        char path[32], name[32];
        snprintf(path, sizeof path, "/dev/dri/card%d", c);
        int fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0)
            continue;
        drmModeRes *res = drmModeGetResources(fd);
        for (int i = 0; res && i < res->count_connectors && k->screen < 0; i++)
        {
            uint64_t crtc = 0;
            drmModeConnector *n = drmModeGetConnectorCurrent(fd, res->connectors[i]);
            if (!n)
                continue;
            const char *type = drmModeGetConnectorTypeName(n->connector_type);
            snprintf(name, sizeof name, "%s-%u", type ? type : "Unknown", n->connector_type_id);
            drmModeFreeConnector(n);
            if (!strcmp(name, k->re.monitor) &&
                connector_prop(fd, res->connectors[i], "CRTC_ID", &crtc) && crtc)
            {
                k->screen = fd;
                k->connector = res->connectors[i];
            }
        }
        drmModeFreeResources(res);
        if (k->screen < 0)
            close(fd);
    }
}

/* HDR can be switched at any time. */
static void look_for_hdr(cb_kms *k, int64_t now)
{
    if (now < k->peak_due)
        return;
    k->peak_due = now + CB_NS;
    uint64_t id = 0;
    float peak = 0;
    if (k->screen < 0 || !connector_prop(k->screen, k->connector, "HDR_OUTPUT_METADATA", &id))
        return;
    drmModePropertyBlobRes *b = id ? drmModeGetPropertyBlob(k->screen, (uint32_t)id) : NULL;
    if (b && b->length >= sizeof(struct hdr_output_metadata))
    {
        const struct hdr_metadata_infoframe *m = &((const struct hdr_output_metadata *)b->data)->hdmi_metadata_type1;
        if (m->eotf == 2) /* PQ */
            peak = m->max_display_mastering_luminance ? m->max_display_mastering_luminance : 1000;
    }
    drmModeFreePropertyBlob(b);
    if ((peak > 0) != (k->peak > 0))
        LOGI(peak > 0 ? "the screen is in HDR (up to %.0f cd/m2); clips get normal colours" : "the screen has left HDR", peak);
    k->peak = peak;
}

static int gpu_open(cb_kms *k)
{
    static const EGLint attribs[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE };
    k->card = open(k->re.render_node, O_RDWR | O_CLOEXEC);
    if (k->card < 0 || !(k->gbm = gbm_create_device(k->card)))
        return -1;
    k->dpy = eglGetPlatformDisplay(EGL_PLATFORM_GBM_KHR, k->gbm, NULL);
    if (!k->dpy || !eglInitialize(k->dpy, NULL, NULL) || !eglBindAPI(EGL_OPENGL_ES_API))
        return -1;
    k->ctx = eglCreateContext(k->dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, attribs);
    if (!k->ctx || !eglMakeCurrent(k->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, k->ctx))
        return -1;
    k->create_image = (void *)eglGetProcAddress("eglCreateImageKHR");
    k->destroy_image = (void *)eglGetProcAddress("eglDestroyImageKHR");
    k->image_to_texture = (void *)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    if (!k->create_image || !k->destroy_image || !k->image_to_texture)
        return -1;

    if (!(k->prog = cb_gl_program(vertex, fragment)))
        return -1;
    k->u_pos = glGetUniformLocation(k->prog, "pos");
    k->u_src = glGetUniformLocation(k->prog, "src");
    glGenTextures(1, &k->tex);
    glGenFramebuffers(1, &k->fbo);
    glGenBuffers(SLOTS, k->pbo);
    LOGD("reading %s through %s", k->re.monitor, (const char *)glGetString(GL_RENDERER));
    return 0;
}

static void gpu_close(cb_kms *k)
{
    if (k->dpy)
    {
        eglMakeCurrent(k->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (k->ctx)
            eglDestroyContext(k->dpy, k->ctx); /* and everything in it */
        eglTerminate(k->dpy);
        eglReleaseThread();
    }
    if (k->gbm)
        gbm_device_destroy(k->gbm);
    if (k->card >= 0)
        close(k->card);
    if (k->screen >= 0)
        close(k->screen);
}

static int resize(cb_kms *k, int w, int h)
{
    if (k->target)
        glDeleteTextures(1, &k->target);
    glGenTextures(1, &k->target);
    glBindTexture(GL_TEXTURE_2D, k->target);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGB10_A2, w, h);
    glBindFramebuffer(GL_FRAMEBUFFER, k->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, k->target, 0);
    for (int i = 0; i < SLOTS; i++)
    {
        k->ts[i] = 0;
        glBindBuffer(GL_PIXEL_PACK_BUFFER, k->pbo[i]);
        glBufferData(GL_PIXEL_PACK_BUFFER, (GLsizeiptr)cb_nv12_size(w, h), NULL, GL_STREAM_READ);
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    k->w = w;
    k->h = h;
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        return -1;
    return cb_nv12_resize(&k->nv12, w, h);
}

static EGLImageKHR import(cb_kms *k, const cb_kms_layer *l)
{
    static const EGLint names[4][5] = {
#define P(i) { EGL_DMA_BUF_PLANE##i##_FD_EXT, EGL_DMA_BUF_PLANE##i##_OFFSET_EXT, \
               EGL_DMA_BUF_PLANE##i##_PITCH_EXT, EGL_DMA_BUF_PLANE##i##_MODIFIER_LO_EXT, \
               EGL_DMA_BUF_PLANE##i##_MODIFIER_HI_EXT }
        P(0), P(1), P(2), P(3)
#undef P
    };
    EGLint a[7 + 4 * 10], n = 0;
    a[n++] = EGL_WIDTH, a[n++] = (EGLint)l->w;
    a[n++] = EGL_HEIGHT, a[n++] = (EGLint)l->h;
    a[n++] = EGL_LINUX_DRM_FOURCC_EXT, a[n++] = (EGLint)l->fourcc;
    for (uint32_t i = 0; i < l->n_planes && i < 4; i++)
    {
        if (l->fd[i] >= k->n_fds)
            return EGL_NO_IMAGE_KHR;
        a[n++] = names[i][0], a[n++] = k->fds[l->fd[i]];
        a[n++] = names[i][1], a[n++] = (EGLint)l->offset[i];
        a[n++] = names[i][2], a[n++] = (EGLint)l->pitch[i];
        if (l->modifier != DRM_FORMAT_MOD_INVALID)
        {
            a[n++] = names[i][3], a[n++] = (EGLint)(l->modifier & 0xffffffff);
            a[n++] = names[i][4], a[n++] = (EGLint)(l->modifier >> 32);
        }
    }
    a[n] = EGL_NONE;
    return k->create_image(k->dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, a);
}

static int draw(cb_kms *k, const cb_kms_layer *l)
{
    EGLImageKHR img = import(k, l);
    if (img == EGL_NO_IMAGE_KHR)
        return -1;
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, k->tex);
    k->image_to_texture(GL_TEXTURE_EXTERNAL_OES, img);
    bool scaled = (int)l->sw != l->dw || (int)l->sh != l->dh;
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, scaled ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, scaled ? GL_LINEAR : GL_NEAREST);

    /* The hardware turns the picture counter-clockwise after mirroring it, so
     * going from the screen back to the buffer means turning clockwise. */
    float ox = 0, oy = 0, xx = 1, xy = 0, yx = 0, yy = 1; /* u = ox + xx*cx + yx*cy, ... */
    if (l->rotation & DRM_MODE_ROTATE_90)
        ox = 1, xx = 0, yx = -1, xy = 1, yy = 0;
    else if (l->rotation & DRM_MODE_ROTATE_180)
        ox = 1, oy = 1, xx = -1, yy = -1;
    else if (l->rotation & DRM_MODE_ROTATE_270)
        oy = 1, xx = 0, yx = 1, xy = -1, yy = 0;
    if (l->rotation & DRM_MODE_REFLECT_X)
        ox = 1 - ox, xx = -xx, yx = -yx;
    if (l->rotation & DRM_MODE_REFLECT_Y)
        oy = 1 - oy, xy = -xy, yy = -yy;
    float su = (float)(l->sw / l->w), sv = (float)(l->sh / l->h);
    float u0 = (float)(l->sx / l->w), v0 = (float)(l->sy / l->h);
    const GLfloat src[9] = { xx * su, xy * sv, 0, yx * su, yy * sv, 0, u0 + ox * su, v0 + oy * sv, 1 };
    glUniformMatrix3fv(k->u_src, 1, GL_FALSE, src);
    /* Rows are read from the bottom of GL's picture, so the top goes there. */
    glUniform4f(k->u_pos, 2.f * l->x / k->w - 1, 2.f * l->y / k->h - 1,
                2.f * (l->x + l->dw) / k->w - 1, 2.f * (l->y + l->dh) / k->h - 1);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    k->destroy_image(k->dpy, img);
    return 0;
}

static int by_order(const void *a, const void *b)
{
    const cb_kms_layer *x = a, *y = b;
    return (x->order > y->order) - (x->order < y->order);
}

/* Hands on the oldest picture; by now the GPU has finished it. */
static void deliver(cb_kms *k, int slot)
{
    size_t size = cb_nv12_size(k->w, k->h);
    if (!k->ts[slot])
        return;
    glBindBuffer(GL_PIXEL_PACK_BUFFER, k->pbo[slot]);
    uint8_t *px = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, (GLsizeiptr)size, GL_MAP_READ_BIT);
    if (px)
    {
        AVFrame *f = k->frame;
        f->width = k->w;
        f->height = k->h;
        f->format = AV_PIX_FMT_NV12;
        f->colorspace = AVCOL_SPC_BT709;
        f->color_range = AVCOL_RANGE_MPEG;
        f->data[0] = px;
        f->linesize[0] = f->linesize[1] = cb_nv12_stride(k->w);
        f->data[1] = px + (size_t)f->linesize[0] * k->h;
        cb_recorder_video(k->rec, f, k->ts[slot]);
        f->data[0] = f->data[1] = NULL;
        glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
    }
    k->ts[slot] = 0;
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
}

/* 0, or -1 if this GPU cannot read what is on the screen. */
static int take_picture(cb_kms *k, int64_t ts)
{
    int drawn = 0;
    cb_kms_reply *re = &k->re;
    if ((re->w != k->w || re->h != k->h) && resize(k, re->w, re->h))
        return -1;
    qsort(re->layers, re->n_layers, sizeof *re->layers, by_order);
    glBindFramebuffer(GL_FRAMEBUFFER, k->fbo);
    glViewport(0, 0, k->w, k->h);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(k->prog);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA); /* colours come multiplied already */
    for (uint32_t i = 0; i < re->n_layers; i++)
    {
        if (re->layers[i].cursor && !k->cfg->cursor)
            continue;
        if (drawn)
            glEnable(GL_BLEND);
        else
            glDisable(GL_BLEND);
        drawn += !draw(k, &re->layers[i]);
    }
    cb_nv12_draw(&k->nv12, k->target, k->peak);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, k->pbo[k->slot]);
    glReadPixels(0, 0, cb_nv12_stride(k->w) / 4, cb_nv12_rows(k->h), GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glFlush();
    k->ts[k->slot] = ts;
    k->slot = (k->slot + 1) % SLOTS;
    deliver(k, k->slot);
    return drawn && glGetError() == GL_NO_ERROR ? 0 : -1;
}

/* Whether the screen still shows the last picture, which the recorder repeats itself. A
 * Wayland desktop never draws on what is being shown; an X server may. */
static bool unchanged(cb_kms *k, int64_t now)
{
    cb_kms_reply *re = &k->re;
    uint32_t n = 0;
    bool known = k->wayland;
    for (uint32_t i = 0; i < re->n_layers; i++)
    {
        if (re->layers[i].cursor && !k->cfg->cursor)
            continue;
        known = known && re->layers[i].fb;
        re->layers[n++] = re->layers[i];
    }
    re->n_layers = n;
    if (known && now < k->seen_until && re->w == k->seen.w && re->h == k->seen.h && n == k->seen.n_layers &&
        !memcmp(re->layers, k->seen.layers, n * sizeof *re->layers))
        return true;
    k->seen = *re;
    /* Numbers are used again, and a cursor may be drawn in place. */
    k->seen_until = now + CB_NS / 4;
    return false;
}

/* Those on their way still have to be handed on. */
static void no_picture(cb_kms *k)
{
    k->ts[k->slot] = 0;
    k->slot = (k->slot + 1) % SLOTS;
    deliver(k, k->slot);
}

/* ---- */

static void *kms_thread(void *arg)
{
    cb_kms *k = arg;
    int64_t due = cb_now_ns(), every = CB_NS / k->cfg->fps;
    int bad = 0;
    cb_thread_urgent();
    if (!eglMakeCurrent(k->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, k->ctx))
    {
        cb_recorder_fail(k->rec, "screen capture: lost the GPU");
        return NULL;
    }
    while (!k->stop)
    {
        int64_t now = cb_now_ns();
        if (due > now)
        {
            struct timespec ts = { (due - now) / CB_NS, (due - now) % CB_NS };
            nanosleep(&ts, NULL);
        }
        due = SPA_MAX(due + every, cb_now_ns() - every);
        now = cb_now_ns();
        int r = look(k);
        if (r == -EPIPE || r == -EPROTO || r == -EPERM)
        {
            cb_recorder_fail(k->rec, "screen capture: the helper trophy-clips-kms stopped working");
            break;
        }
        /* Off, or being set up differently: the last picture stays. */
        if (r < 0)
        {
            due = cb_now_ns() + 100 * 1000000LL;
            continue;
        }
        look_for_hdr(k, now);
        if (unchanged(k, now))
            no_picture(k);
        else
            bad = take_picture(k, now) ? bad + 1 : 0;
        drop_fds(k);
        if (bad == 3 * k->cfg->fps)
        {
            cb_recorder_fail(k->rec, "screen capture: the GPU cannot read the screen any more");
            break;
        }
    }
    eglMakeCurrent(k->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    return NULL;
}

cb_kms *cb_kms_start(const cb_config *cfg, cb_recorder *rec, char *err, size_t errn)
{
    cb_kms *k = calloc(1, sizeof *k);
    if (!k)
        return NULL;
    k->cfg = cfg;
    k->rec = rec;
    k->sock = k->card = k->screen = -1;
    k->wayland = getenv("WAYLAND_DISPLAY") != NULL;
    int r = start_helper(k);
    if (r < 0)
    {
        snprintf(err, errn, r == -ENOENT ? "the helper trophy-clips-kms is not installed" : "cannot start the helper trophy-clips-kms");
        goto fail;
    }
    snprintf(k->want.monitor, sizeof k->want.monitor, "%s", cfg->monitor);
    if (!*cfg->monitor)
        primary_monitor(k->want.monitor, sizeof k->want.monitor);
    r = look(k);
    if (r == -ENODATA && !*cfg->monitor && *k->want.monitor)
    {
        *k->want.monitor = 0; /* the X server uses other names */
        r = look(k);
    }
    if (r < 0)
    {
        if (r == -EPERM)
            snprintf(err, errn, "the helper trophy-clips-kms lacks its permission");
        else if (r == -ENODATA && *cfg->monitor)
            snprintf(err, errn, "there is no monitor %s, or it is off", cfg->monitor);
        else
            snprintf(err, errn, "the graphics driver does not say what is on the screen (%s)",
                     strerror(-r));
        goto fail;
    }
    if (k->re.monitors > 1 && !*k->want.monitor)
        LOGW("recording %s; set `monitor` to choose another", k->re.monitor);
    snprintf(k->want.monitor, sizeof k->want.monitor, "%s", k->re.monitor); /* stay with it */
    if (!(k->frame = av_frame_alloc()) || gpu_open(k) || resize(k, k->re.w, k->re.h))
    {
        snprintf(err, errn, "cannot use the GPU %s", k->re.render_node);
        goto fail;
    }
    /* See whether it works at all while the portal is still an option. */
    bool works = true;
    for (uint32_t i = 0; i < k->re.n_layers; i++)
    {
        EGLImageKHR img = import(k, &k->re.layers[i]);
        if (img != EGL_NO_IMAGE_KHR)
            k->destroy_image(k->dpy, img);
        else if (!k->re.layers[i].cursor)
            works = false;
    }
    drop_fds(k);
    find_screen(k);
    eglMakeCurrent(k->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (!works)
    {
        snprintf(err, errn, "this GPU cannot read the screen's format");
        goto fail;
    }
    if (cb_thread_start(&k->thread, kms_thread, k, "screen"))
    {
        snprintf(err, errn, "could not start a thread");
        goto fail;
    }
    k->running = true;
    LOGI("recording %s straight from the graphics driver", k->re.monitor);
    return k;
fail:
    cb_kms_stop(&k);
    return NULL;
}

void cb_kms_stop(cb_kms **pk)
{
    cb_kms *k = *pk;
    if (!k)
        return;
    k->stop = true;
    if (k->running)
        cb_thread_join(k->thread);
    drop_fds(k);
    gpu_close(k);
    if (k->sock >= 0)
        close(k->sock); /* which ends the helper */
    if (k->helper > 0)
        waitpid(k->helper, NULL, 0);
    av_frame_free(&k->frame);
    free(k);
    *pk = NULL;
}
