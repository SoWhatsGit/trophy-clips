/* SPDX-License-Identifier: GPL-3.0-or-later */
/* trophy-clips-kms: hands the recorder the buffers the graphics driver is showing.
 *
 * The kernel only gives those out with CAP_SYS_ADMIN, so this is a separate
 * program with that one capability, and does as little as possible: no files
 * but the graphics cards, no options, no environment. It answers on a socket it
 * inherits and ends when that closes. */
#include "platform/linux/kms_proto.h"

#include <drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#ifndef DRM_CLIENT_CAP_PLANE_COLOR_PIPELINE /* libdrm before 2.4.130 */
#define DRM_CLIENT_CAP_PLANE_COLOR_PIPELINE 7
#endif
#define CARDS 8
#define PLANES 64
#define LOOK_AGAIN 60 /* pictures; for which monitor is where */

static int cards[CARDS], n_cards;

/* Asked for with every picture, so the names are looked up only once. */
enum
{
    TYPE,
    SRC_X,
    SRC_Y,
    SRC_W,
    SRC_H,
    CRTC_X,
    CRTC_Y,
    CRTC_W,
    CRTC_H,
    ROTATION,
    ZPOS,
    COLOURS,
    N_PROPS
};
static const char *const prop_names[N_PROPS] = { "type", "SRC_X", "SRC_Y", "SRC_W", "SRC_H", "CRTC_X", "CRTC_Y", "CRTC_W", "CRTC_H", "rotation", "zpos", "COLOR_PIPELINE" };

static struct
{
    int card; /* -1: not known */
    uint32_t crtc;
    char want[32];
    int age;
    cb_kms_reply re; /* the monitor's name and size, and the render node */
    int n_planes;
    struct
    {
        uint32_t id;
        bool named;
        uint32_t prop[N_PROPS]; /* their ids; 0: it has none */
    } planes[PLANES];
} at = { .card = -1 };

static bool get_prop(int fd, uint32_t obj, uint32_t type, const char *name, uint64_t *v)
{
    bool found = false;
    drmModeObjectProperties *o = drmModeObjectGetProperties(fd, obj, type);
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

/* All that is asked of a plane, in one go. What it has not keeps its value. */
static void plane_props(int fd, int n, uint64_t v[N_PROPS])
{
    drmModeObjectProperties *o = drmModeObjectGetProperties(fd, at.planes[n].id, DRM_MODE_OBJECT_PLANE);
    for (uint32_t i = 0; o && i < o->count_props && !at.planes[n].named; i++)
    {
        drmModePropertyRes *p = drmModeGetProperty(fd, o->props[i]);
        for (int k = 0; p && k < N_PROPS; k++)
            if (!strcmp(p->name, prop_names[k]))
                at.planes[n].prop[k] = o->props[i];
        drmModeFreeProperty(p);
    }
    at.planes[n].named |= o != NULL;
    for (uint32_t i = 0; o && i < o->count_props; i++)
        for (int k = 0; k < N_PROPS; k++)
            if (o->props[i] == at.planes[n].prop[k])
                v[k] = o->prop_values[i];
    drmModeFreeObjectProperties(o);
}

/* The CRTC of the wanted monitor, or of the first that is on. */
static uint32_t find_monitor(const char *want, int *card, cb_kms_reply *re)
{
    uint32_t found = 0;
    for (int c = 0; c < n_cards; c++)
    {
        drmModeRes *res = drmModeGetResources(cards[c]);
        for (int i = 0; res && i < res->count_connectors; i++)
        {
            char name[32];
            uint64_t crtc = 0;
            drmModeConnector *k = drmModeGetConnectorCurrent(cards[c], res->connectors[i]);
            if (!k)
                continue;
            const char *type = drmModeGetConnectorTypeName(k->connector_type);
            snprintf(name, sizeof name, "%s-%u", type ? type : "Unknown", k->connector_type_id);
            drmModeFreeConnector(k);
            if (!get_prop(cards[c], res->connectors[i], DRM_MODE_OBJECT_CONNECTOR, "CRTC_ID", &crtc) ||
                !crtc)
                continue;
            re->monitors++;
            if (*want ? strcmp(want, name) != 0 : found != 0)
                continue;
            drmModeCrtc *m = drmModeGetCrtc(cards[c], (uint32_t)crtc);
            if (m && m->mode_valid)
            {
                found = (uint32_t)crtc;
                *card = cards[c];
                re->w = m->mode.hdisplay;
                re->h = m->mode.vdisplay;
                snprintf(re->monitor, sizeof re->monitor, "%s", name);
            }
            drmModeFreeCrtc(m);
        }
        drmModeFreeResources(res);
    }
    return found;
}

/* Turns the driver's handles into file descriptors; 0 or an errno. */
static int export_fb(int fd, const drmModeFB2 *fb, cb_kms_layer *l, int *fds, uint32_t *n_fds)
{
    int e = 0;
    uint32_t first = *n_fds;
    for (int i = 0; i < 4 && fb->handles[i] && !e; i++)
    {
        int same = 0;
        while (fb->handles[same] != fb->handles[i])
            same++;
        if (same < i)
        {
            l->fd[i] = l->fd[same];
        }
        else if (*n_fds == CB_KMS_FDS ||
                 drmPrimeHandleToFD(fd, fb->handles[i], O_CLOEXEC, &fds[*n_fds]))
        {
            e = errno ? errno : EMFILE;
            break;
        }
        else
        {
            l->fd[i] = (*n_fds)++;
        }
        l->pitch[i] = fb->pitches[i];
        l->offset[i] = fb->offsets[i];
        l->n_planes = i + 1;
    }
    for (int i = 0; i < 4; i++)
    { /* asking for the buffer opened these */
        bool again = false;
        for (int k = 0; k < i; k++)
            again |= fb->handles[k] == fb->handles[i];
        if (fb->handles[i] && !again)
            drmCloseBufferHandle(fd, fb->handles[i]);
    }
    if (e)
        while (*n_fds > first)
            close(fds[--*n_fds]);
    return e;
}

/* Finds the monitor, or checks that it is still where it was. */
static bool find(const cb_kms_request *rq, cb_kms_reply *re)
{
    if (at.card >= 0 && at.age++ < LOOK_AGAIN && !strcmp(at.want, rq->monitor))
    {
        drmModeCrtc *m = drmModeGetCrtc(at.card, at.crtc);
        bool same = m && m->mode_valid && m->mode.hdisplay == at.re.w && m->mode.vdisplay == at.re.h;
        drmModeFreeCrtc(m);
        if (same)
        {
            *re = at.re;
            return true;
        }
    }
    int before = at.card;
    at.card = -1;
    if (!(at.crtc = find_monitor(rq->monitor, &at.card, re)))
        return false;
    if (at.card != before)
    {
        drmModePlaneRes *all = drmModeGetPlaneResources(at.card);
        memset(at.planes, 0, sizeof at.planes);
        for (at.n_planes = 0; all && at.n_planes < (int)all->count_planes && at.n_planes < PLANES; at.n_planes++)
            at.planes[at.n_planes].id = all->planes[at.n_planes];
        drmModeFreePlaneResources(all);
    }
    char *node = drmGetRenderDeviceNameFromFd(at.card);
    snprintf(re->render_node, sizeof re->render_node, "%s", node ? node : "");
    drmFree(node);
    snprintf(at.want, sizeof at.want, "%s", rq->monitor);
    at.re = *re;
    at.age = 0;
    return true;
}

static void look(const cb_kms_request *rq, cb_kms_reply *re, int *fds)
{
    if (!find(rq, re))
    {
        re->error = ENODATA;
        return;
    }
    int fd = at.card;
    for (int i = 0; i < at.n_planes && re->n_layers < CB_KMS_LAYERS; i++)
    {
        /* drmModeGetPlane would ask twice, for formats too. */
        struct drm_mode_get_plane p = { .plane_id = at.planes[i].id };
        if (drmIoctl(fd, DRM_IOCTL_MODE_GETPLANE, &p) || p.crtc_id != at.crtc || !p.fb_id)
            continue;
        drmModeFB2 *fb = drmModeGetFB2(fd, p.fb_id);
        if (!fb)
            continue;
        uint64_t v[N_PROPS] = { [TYPE] = DRM_PLANE_TYPE_OVERLAY, [SRC_W] = (uint64_t)fb->width << 16, [SRC_H] = (uint64_t)fb->height << 16, [CRTC_W] = fb->width, [CRTC_H] = fb->height, [ROTATION] = DRM_MODE_ROTATE_0, [ZPOS] = UINT64_MAX };
        plane_props(fd, i, v);
        /* Drivers without zpos stack them in this order. */
        if (v[ZPOS] == UINT64_MAX)
            v[ZPOS] = v[TYPE] == DRM_PLANE_TYPE_PRIMARY ? 0 : v[TYPE] == DRM_PLANE_TYPE_CURSOR ? 255
                                                                                               : 1;
        cb_kms_layer *l = &re->layers[re->n_layers];
        memset(l, 0, sizeof *l);
        l->w = fb->width;
        l->h = fb->height;
        l->fourcc = fb->pixel_format;
        l->modifier = fb->flags & DRM_MODE_FB_MODIFIERS ? fb->modifier : DRM_FORMAT_MOD_INVALID;
        l->sx = v[SRC_X] / 65536.0;
        l->sy = v[SRC_Y] / 65536.0;
        l->sw = v[SRC_W] / 65536.0;
        l->sh = v[SRC_H] / 65536.0;
        l->x = (int32_t)v[CRTC_X];
        l->y = (int32_t)v[CRTC_Y];
        l->dw = (int32_t)v[CRTC_W];
        l->dh = (int32_t)v[CRTC_H];
        l->rotation = (uint32_t)v[ROTATION];
        l->cursor = v[TYPE] == DRM_PLANE_TYPE_CURSOR;
        l->order = (uint32_t)v[ZPOS];
        l->coloured = v[COLOURS] != 0;
        int e = fb->handles[0] ? export_fb(fd, fb, l, fds, &re->n_fds) : EPERM;
        if (!e)
            re->n_layers++;
        else
            re->error = e;
        drmModeFreeFB2(fb);
    }
    if (re->n_layers)
        re->error = 0;
    else if (!re->error)
        re->error = ENODATA;
}

static bool answer(const cb_kms_reply *re, const int *fds)
{
    union
    {
        char buf[CMSG_SPACE(CB_KMS_FDS * sizeof(int))];
        struct cmsghdr align;
    } c = { 0 };
    struct iovec io = { (void *)re, sizeof *re };
    struct msghdr m = { .msg_iov = &io, .msg_iovlen = 1 };
    if (re->n_fds)
    {
        m.msg_control = c.buf;
        m.msg_controllen = CMSG_SPACE(re->n_fds * sizeof(int));
        struct cmsghdr *h = CMSG_FIRSTHDR(&m);
        h->cmsg_level = SOL_SOCKET;
        h->cmsg_type = SCM_RIGHTS;
        h->cmsg_len = CMSG_LEN(re->n_fds * sizeof(int));
        memcpy(CMSG_DATA(h), fds, re->n_fds * sizeof(int));
    }
    return sendmsg(CB_KMS_SOCKET, &m, MSG_NOSIGNAL) == sizeof *re;
}

int main(void)
{
    int type = 0;
    socklen_t len = sizeof type;
    if (getsockopt(CB_KMS_SOCKET, SOL_SOCKET, SO_TYPE, &type, &len) || type != SOCK_SEQPACKET)
    {
        fputs("Trophy starts this program itself\n", stderr);
        return 2;
    }
    for (int i = 0; i < CARDS; i++)
    {
        char path[32];
        snprintf(path, sizeof path, "/dev/dri/card%d", i);
        int fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0)
            continue;
        /* We only look. Holding this would keep a desktop from starting. */
        if (drmIsMaster(fd))
            drmDropMaster(fd);
        if (drmSetClientCap(fd, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1) ||
            drmSetClientCap(fd, DRM_CLIENT_CAP_ATOMIC, 1))
            close(fd);
        else
        {
            /* Not every kernel has this. Without it, no plane tells of colours. */
            drmSetClientCap(fd, DRM_CLIENT_CAP_PLANE_COLOR_PIPELINE, 1);
            cards[n_cards++] = fd;
        }
    }
    cb_kms_request rq;
    while (recv(CB_KMS_SOCKET, &rq, sizeof rq, 0) == sizeof rq)
    {
        cb_kms_reply re = { 0 };
        int fds[CB_KMS_FDS];
        rq.monitor[sizeof rq.monitor - 1] = 0;
        look(&rq, &re, fds);
        bool ok = answer(&re, fds);
        for (uint32_t i = 0; i < re.n_fds; i++)
            close(fds[i]);
        if (!ok)
            break;
    }
    return 0;
}
