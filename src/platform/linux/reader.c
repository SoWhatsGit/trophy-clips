/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/linux/reader.h"
#include "core/gpu.h"
#include "core/os.h"
#include "platform/linux/card.h"
#include "platform/linux/nv12.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <drm_fourcc.h>
#include <drm_mode.h>
#include <fcntl.h>
#include <gbm.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct cb_reader
{
    cb_recorder *rec;
    int drm;
    struct gbm_device *gbm;
    EGLDisplay dpy;
    EGLContext ctx;
    GLuint prog, tex, target, fbo;
    GLint u_pos, u_src, u_gain;
    cb_nv12 nv12;
    int w, h, drawn;
    char node[64];
    cb_card *card; /* NULL: they go through memory */
    bool direct;   /* this is worth trying, still */
    struct
    {
        GLuint pbo;
        GLsync done;
        int64_t ts;
        AVFrame *f; /* that stays on the card; NULL: it is in pbo */
    } slot[CB_READER_SLOTS];
    int first, waiting;
    AVFrame *frame;
    PFNEGLCREATEIMAGEKHRPROC create_image;
    PFNEGLDESTROYIMAGEKHRPROC destroy_image;
    PFNEGLQUERYDMABUFMODIFIERSEXTPROC query_modifiers;
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC image_to_texture;
};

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
    "uniform float gain;\n"
    "in vec2 uv;\n"
    "out vec4 color;\n"
    "void main() { vec4 c = texture(tex, uv); color = vec4(min(c.rgb * gain, 1.0), c.a); }\n";

bool cb_reader_use(cb_reader *r, bool on)
{
    return eglMakeCurrent(r->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, on ? r->ctx : EGL_NO_CONTEXT);
}

/* Whether it is the graphics card that would encode anyway, and not one built into the processor. */
static bool best(const char *node)
{
    int gpu[CB_MAX_GPUS], n = 0;
    return cb_gpu_order("/sys/class/drm", gpu) > 0 && sscanf(node, "/dev/dri/renderD%d", &n) == 1 && n == gpu[0];
}

cb_reader *cb_reader_open(const char *node, cb_recorder *rec, bool direct)
{
    static const EGLint attribs[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE };
    cb_reader *r = calloc(1, sizeof *r);
    if (!r)
        return NULL;
    r->rec = rec;
    r->direct = direct && best(node);
    snprintf(r->node, sizeof r->node, "%s", node);
    int n;
    if (sscanf(node, "/dev/dri/renderD%d", &n) == 1)
        cb_recorder_card_memory(rec, cb_gpu_memory("/sys/class/drm", n));
    r->drm = open(node, O_RDWR | O_CLOEXEC);
    if (r->drm < 0 || !(r->frame = av_frame_alloc()) || !(r->gbm = gbm_create_device(r->drm)))
        goto fail;
    r->dpy = eglGetPlatformDisplay(EGL_PLATFORM_GBM_KHR, r->gbm, NULL);
    if (!r->dpy || !eglInitialize(r->dpy, NULL, NULL) || !eglBindAPI(EGL_OPENGL_ES_API))
        goto fail;
    r->ctx = eglCreateContext(r->dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, attribs);
    if (!r->ctx || !cb_reader_use(r, true))
        goto fail;
    r->create_image = (void *)eglGetProcAddress("eglCreateImageKHR");
    r->destroy_image = (void *)eglGetProcAddress("eglDestroyImageKHR");
    r->query_modifiers = (void *)eglGetProcAddress("eglQueryDmaBufModifiersEXT");
    r->image_to_texture = (void *)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    if (!r->create_image || !r->destroy_image || !r->image_to_texture ||
        !(r->prog = cb_gl_program(vertex, fragment)))
        goto fail;
    r->u_pos = glGetUniformLocation(r->prog, "pos");
    r->u_src = glGetUniformLocation(r->prog, "src");
    r->u_gain = glGetUniformLocation(r->prog, "gain");
    glGenTextures(1, &r->tex);
    glGenFramebuffers(1, &r->fbo);
    for (int i = 0; i < CB_READER_SLOTS; i++)
        glGenBuffers(1, &r->slot[i].pbo);
    /* NVENC is no part of this, and what NVIDIA has of VAAPI only decodes. */
    r->direct = r->direct && !strstr((const char *)glGetString(GL_VENDOR), "NVIDIA");
    LOGN("reading frames from %s, %s", (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION));
    return r;
fail:
    cb_reader_free(&r);
    return NULL;
}

void cb_reader_free(cb_reader **pr)
{
    cb_reader *r = *pr;
    if (!r)
        return;
    for (int i = 0; i < CB_READER_SLOTS; i++)
        av_frame_free(&r->slot[i].f);
    if (r->dpy)
    {
        if (r->card && cb_reader_use(r, true))
            cb_card_close(&r->card);
        cb_reader_use(r, false);
        if (r->ctx)
            eglDestroyContext(r->dpy, r->ctx); /* and everything in it */
        eglTerminate(r->dpy);
        eglReleaseThread();
    }
    if (r->gbm)
        gbm_device_destroy(r->gbm);
    if (r->drm >= 0)
        close(r->drm);
    av_frame_free(&r->frame);
    free(r);
    *pr = NULL;
}

int cb_reader_modifiers(cb_reader *r, uint32_t fourcc, uint64_t *mods, int max)
{
    EGLint n = 0;
    if (!r->query_modifiers || !r->query_modifiers(r->dpy, (EGLint)fourcc, max, mods, NULL, &n))
        return 0;
    return n;
}

static int resize(cb_reader *r, int w, int h)
{
    while (r->waiting)
        cb_reader_hand_on(r, true);
    if (r->target)
        glDeleteTextures(1, &r->target);
    glGenTextures(1, &r->target);
    glBindTexture(GL_TEXTURE_2D, r->target);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGB10_A2, w, h);
    glBindFramebuffer(GL_FRAMEBUFFER, r->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, r->target, 0);
    for (int i = 0; i < CB_READER_SLOTS; i++)
    {
        glBindBuffer(GL_PIXEL_PACK_BUFFER, r->slot[i].pbo);
        glBufferData(GL_PIXEL_PACK_BUFFER, (GLsizeiptr)cb_nv12_size(w, h), NULL, GL_STREAM_READ);
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE || cb_nv12_resize(&r->nv12, w, h))
        return -1;
    r->w = w;
    r->h = h;
    return 0;
}

static EGLImageKHR import(const cb_reader *r, const cb_dmabuf *b)
{
    static const EGLint names[4][5] = {
#define P(i) { EGL_DMA_BUF_PLANE##i##_FD_EXT, EGL_DMA_BUF_PLANE##i##_OFFSET_EXT, \
               EGL_DMA_BUF_PLANE##i##_PITCH_EXT, EGL_DMA_BUF_PLANE##i##_MODIFIER_LO_EXT, \
               EGL_DMA_BUF_PLANE##i##_MODIFIER_HI_EXT }
        P(0), P(1), P(2), P(3)
#undef P
    };
    EGLint a[7 + 4 * 10], n = 0;
    a[n++] = EGL_WIDTH, a[n++] = (EGLint)b->w;
    a[n++] = EGL_HEIGHT, a[n++] = (EGLint)b->h;
    a[n++] = EGL_LINUX_DRM_FOURCC_EXT, a[n++] = (EGLint)b->fourcc;
    for (uint32_t i = 0; i < b->n_planes && i < 4; i++)
    {
        a[n++] = names[i][0], a[n++] = b->fd[i];
        a[n++] = names[i][1], a[n++] = (EGLint)b->offset[i];
        a[n++] = names[i][2], a[n++] = (EGLint)b->pitch[i];
        if (b->modifier != DRM_FORMAT_MOD_INVALID)
        {
            a[n++] = names[i][3], a[n++] = (EGLint)(b->modifier & 0xffffffff);
            a[n++] = names[i][4], a[n++] = (EGLint)(b->modifier >> 32);
        }
    }
    a[n] = EGL_NONE;
    return r->create_image(r->dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, a);
}

bool cb_reader_can(cb_reader *r, const cb_dmabuf *b)
{
    EGLImageKHR img = import(r, b);
    if (img == EGL_NO_IMAGE_KHR)
        return false;
    r->destroy_image(r->dpy, img);
    return true;
}

int cb_reader_begin(cb_reader *r, int w, int h)
{
    if ((w != r->w || h != r->h) && resize(r, w, h))
        return -1;
    r->drawn = 0;
    glBindFramebuffer(GL_FRAMEBUFFER, r->fbo);
    glViewport(0, 0, w, h);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(r->prog);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA); /* colours come multiplied already */
    return 0;
}

int cb_reader_add(cb_reader *r, const cb_dmabuf *b, const cb_place *l)
{
    EGLImageKHR img = import(r, b);
    if (img == EGL_NO_IMAGE_KHR)
        return -1;
    if (r->drawn)
        glEnable(GL_BLEND);
    else
        glDisable(GL_BLEND);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, r->tex);
    r->image_to_texture(GL_TEXTURE_EXTERNAL_OES, img);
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
    float su = (float)(l->sw / b->w), sv = (float)(l->sh / b->h);
    float u0 = (float)(l->sx / b->w), v0 = (float)(l->sy / b->h);
    const GLfloat src[9] = { xx * su, xy * sv, 0, yx * su, yy * sv, 0, u0 + ox * su, v0 + oy * sv, 1 };
    glUniformMatrix3fv(r->u_src, 1, GL_FALSE, src);
    /* Rows are read from the bottom of GL's picture, so the top goes there. */
    glUniform4f(r->u_pos, 2.f * l->x / r->w - 1, 2.f * l->y / r->h - 1,
                2.f * (l->x + l->dw) / r->w - 1, 2.f * (l->y + l->dh) / r->h - 1);
    glUniform1f(r->u_gain, l->gain);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    r->destroy_image(r->dpy, img);
    r->drawn++;
    return 0;
}

static void go_through_memory(cb_reader *r, const char *why)
{
    LOGN("frames go through memory: %s", why);
    cb_card_close(&r->card);
    r->direct = false;
}

/* Where to draw a frame that stays on the card, if it can. */
static bool card_frame(cb_reader *r, AVFrame **f, GLuint fbo[2])
{
    char err[200];
    if (r->card && !cb_card_fits(r->card, r->w, r->h))
        cb_card_close(&r->card);
    if (!r->direct)
        return false;
    if (!r->card && !(r->card = cb_card_open(r->node, r->w, r->h, err, sizeof err)))
    {
        go_through_memory(r, err);
        return false;
    }
    if (cb_card_frame(r->card, f, fbo) >= 0)
        return true;
    go_through_memory(r, "the graphics card has no room for more of them");
    return false;
}

int cb_reader_end(cb_reader *r, float peak, float white, int64_t ts)
{
    if (r->waiting == CB_READER_SLOTS)
        cb_reader_hand_on(r, true);
    int i = (r->first + r->waiting) % CB_READER_SLOTS;
    glDisable(GL_BLEND);
    GLuint fbo[2];
    if (card_frame(r, &r->slot[i].f, fbo))
        cb_nv12_draw_parts(&r->nv12, r->target, peak, white, fbo);
    else
    {
        cb_nv12_draw(&r->nv12, r->target, peak, white);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, r->slot[i].pbo);
        glReadPixels(0, 0, cb_nv12_stride(r->w) / 4, cb_nv12_rows(r->h), GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    }
    r->slot[i].done = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    glFlush();
    r->slot[i].ts = ts;
    r->waiting++;
    return r->drawn && glGetError() == GL_NO_ERROR ? 0 : -1;
}

int cb_reader_waiting(const cb_reader *r)
{
    return r->waiting;
}

bool cb_reader_hand_on(cb_reader *r, bool wait)
{
    int i = r->first;
    size_t size = cb_nv12_size(r->w, r->h);
    if (!r->waiting || (!wait && glClientWaitSync(r->slot[i].done, 0, 0) == GL_TIMEOUT_EXPIRED))
        return false;
    if (r->slot[i].f) /* else mapping it waits */
        glClientWaitSync(r->slot[i].done, GL_SYNC_FLUSH_COMMANDS_BIT, CB_NS);
    glDeleteSync(r->slot[i].done);
    r->first = (i + 1) % CB_READER_SLOTS;
    r->waiting--;
    if (r->slot[i].f)
    {
        cb_recorder_video(r->rec, r->slot[i].f, r->slot[i].ts);
        av_frame_free(&r->slot[i].f);
        if (r->direct && !cb_recorder_direct(r->rec))
            go_through_memory(r, "the encoder does not read them on the card");
        return true;
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, r->slot[i].pbo);
    uint8_t *px = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, (GLsizeiptr)size, GL_MAP_READ_BIT);
    if (px)
    {
        AVFrame *f = r->frame;
        f->width = r->w;
        f->height = r->h;
        f->format = AV_PIX_FMT_NV12;
        f->colorspace = AVCOL_SPC_BT709;
        f->color_range = AVCOL_RANGE_MPEG;
        f->data[0] = px;
        f->linesize[0] = f->linesize[1] = cb_nv12_stride(r->w);
        f->data[1] = px + (size_t)f->linesize[0] * r->h;
        cb_recorder_video(r->rec, f, r->slot[i].ts);
        f->data[0] = f->data[1] = NULL;
        glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    return true;
}
