/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/linux/card.h"
#include "core/os.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2ext.h>
#include <drm_fourcc.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_drm.h>
#include <stdio.h>
#include <stdlib.h>

#define MOST 140 /* surfaces: the longest queue of the recorder (120), and what the encoder and the reader hold */

typedef struct
{
    uintptr_t id; /* the VASurfaceID */
    EGLImageKHR img[2];
    GLuint tex[2], fbo[2];
} surface;

struct cb_card
{
    AVBufferRef *frames; /* keeps every surface it ever made; there are only many after the encoder stood still */
    int w, h;
    EGLDisplay dpy;
    surface s[MOST];
    int n;
    PFNEGLCREATEIMAGEKHRPROC create_image;
    PFNEGLDESTROYIMAGEKHRPROC destroy_image;
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC image_to_texture;
};

static void surface_free(cb_card *c, surface *s)
{
    glDeleteFramebuffers(2, s->fbo);
    glDeleteTextures(2, s->tex);
    for (int i = 0; i < 2; i++)
        if (s->img[i] != EGL_NO_IMAGE_KHR)
            c->destroy_image(c->dpy, s->img[i]);
}

/* Makes both parts of a surface something to draw on. */
static int surface_open(cb_card *c, surface *s, const AVFrame *f)
{
    static const uint32_t formats[2] = { DRM_FORMAT_R8, DRM_FORMAT_GR88 };
    *s = (surface){ .id = (uintptr_t)f->data[3] };
    AVFrame *map = av_frame_alloc();
    if (!map)
        return AVERROR(ENOMEM);
    map->format = AV_PIX_FMT_DRM_PRIME;
    int r = av_hwframe_map(map, f, AV_HWFRAME_MAP_WRITE);
    const AVDRMFrameDescriptor *d = r < 0 ? NULL : (const AVDRMFrameDescriptor *)map->data[0];
    if (d && (d->nb_layers != 2 || d->layers[0].format != formats[0] || d->layers[1].format != formats[1] || d->layers[0].nb_planes != 1 || d->layers[1].nb_planes != 1))
        r = AVERROR(ENOSYS);
    while (glGetError() != GL_NO_ERROR)
        ;
    glGenTextures(2, s->tex);
    glGenFramebuffers(2, s->fbo);
    for (int i = 0; r >= 0 && i < 2; i++)
    {
        const AVDRMPlaneDescriptor *p = &d->layers[i].planes[0];
        const AVDRMObjectDescriptor *o = &d->objects[p->object_index];
        const uint64_t mod = o->format_modifier;
        const EGLint a[] = {
            EGL_WIDTH, c->w >> i, EGL_HEIGHT, c->h >> i,
            EGL_LINUX_DRM_FOURCC_EXT, (EGLint)formats[i],
            EGL_DMA_BUF_PLANE0_FD_EXT, o->fd,
            EGL_DMA_BUF_PLANE0_OFFSET_EXT, (EGLint)p->offset,
            EGL_DMA_BUF_PLANE0_PITCH_EXT, (EGLint)p->pitch,
            mod == DRM_FORMAT_MOD_INVALID ? EGL_NONE : EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, (EGLint)(mod & 0xffffffff),
            EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, (EGLint)(mod >> 32),
            EGL_NONE
        };
        s->img[i] = c->create_image(c->dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, a);
        if (s->img[i] == EGL_NO_IMAGE_KHR)
        {
            r = AVERROR(ENOSYS);
            break;
        }
        glBindTexture(GL_TEXTURE_2D, s->tex[i]);
        c->image_to_texture(GL_TEXTURE_2D, s->img[i]);
        glBindFramebuffer(GL_FRAMEBUFFER, s->fbo[i]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, s->tex[i], 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE || glGetError() != GL_NO_ERROR)
            r = AVERROR(ENOSYS);
    }
    av_frame_free(&map); /* the images hold on to the memory themselves; this would keep the frame in use */
    if (r < 0)
        surface_free(c, s);
    return r;
}

int cb_card_frame(cb_card *c, AVFrame **out, GLuint fbo[2])
{
    AVFrame *f = *out = av_frame_alloc();
    int r = f ? av_hwframe_get_buffer(c->frames, f, 0) : AVERROR(ENOMEM);
    surface *s = NULL;
    for (int i = 0; r >= 0 && i < c->n && !s; i++)
        if (c->s[i].id == (uintptr_t)f->data[3])
            s = &c->s[i];
    if (r >= 0 && !s)
    {
        if (c->n == MOST)
            r = AVERROR(ENOSPC);
        else if ((r = surface_open(c, &c->s[c->n], f)) >= 0)
            s = &c->s[c->n++];
    }
    if (r < 0)
    {
        av_frame_free(out);
        return r;
    }
    f->colorspace = AVCOL_SPC_BT709;
    f->color_range = AVCOL_RANGE_MPEG;
    fbo[0] = s->fbo[0];
    fbo[1] = s->fbo[1];
    return 0;
}

cb_card *cb_card_open(const char *node, int w, int h, char *err, size_t errn)
{
    if (w < 16 || h < 16 || w & 1 || h & 1)
    {
        snprintf(err, errn, "%dx%d is an odd size", w, h);
        return NULL;
    }
    cb_card *c = calloc(1, sizeof *c);
    AVBufferRef *dev = NULL;
    AVFrame *f = NULL;
    GLuint fbo[2];
    if (!c)
        return NULL;
    c->w = w;
    c->h = h;
    c->dpy = eglGetCurrentDisplay();
    c->create_image = (void *)eglGetProcAddress("eglCreateImageKHR");
    c->destroy_image = (void *)eglGetProcAddress("eglDestroyImageKHR");
    c->image_to_texture = (void *)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    int r = c->create_image && c->destroy_image && c->image_to_texture ? 0 : AVERROR(ENOSYS);
    if (r >= 0)
        r = av_hwdevice_ctx_create(&dev, AV_HWDEVICE_TYPE_VAAPI, node, NULL, 0);
    if (r >= 0 && !(c->frames = av_hwframe_ctx_alloc(dev)))
        r = AVERROR(ENOMEM);
    av_buffer_unref(&dev);
    if (r >= 0)
    {
        AVHWFramesContext *x = (AVHWFramesContext *)c->frames->data;
        x->format = AV_PIX_FMT_VAAPI;
        x->sw_format = AV_PIX_FMT_NV12;
        x->width = w;
        x->height = h;
        r = av_hwframe_ctx_init(c->frames);
    }
    if (r >= 0)
        r = cb_card_frame(c, &f, fbo);
    av_frame_free(&f);
    if (r >= 0)
        return c;
    snprintf(err, errn, "%s has no surfaces to draw on: %s", node, av_err2str(r));
    cb_card_close(&c);
    return NULL;
}

void cb_card_close(cb_card **pc)
{
    cb_card *c = *pc;
    if (!c)
        return;
    for (int i = 0; i < c->n; i++)
        surface_free(c, &c->s[i]);
    av_buffer_unref(&c->frames);
    free(c);
    *pc = NULL;
}

bool cb_card_fits(const cb_card *c, int w, int h)
{
    return c->w == w && c->h == h;
}
