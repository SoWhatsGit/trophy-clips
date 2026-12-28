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

#define CARDS 8

static int cards[CARDS], n_cards;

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

static uint64_t prop(int fd, uint32_t plane, const char *name, uint64_t fallback)
{
    uint64_t v = fallback;
    get_prop(fd, plane, DRM_MODE_OBJECT_PLANE, name, &v);
    return v;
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

static void look(const cb_kms_request *rq, cb_kms_reply *re, int *fds)
{
    int fd = -1;
    uint32_t crtc = find_monitor(rq->monitor, &fd, re);
    if (!crtc)
    {
        re->error = ENODATA;
        return;
    }
    char *node = drmGetRenderDeviceNameFromFd(fd);
    snprintf(re->render_node, sizeof re->render_node, "%s", node ? node : "");
    drmFree(node);

    drmModePlaneRes *all = drmModeGetPlaneResources(fd);
    for (uint32_t i = 0; all && i < all->count_planes && re->n_layers < CB_KMS_LAYERS; i++)
    {
        drmModePlane *p = drmModeGetPlane(fd, all->planes[i]);
        drmModeFB2 *fb = p && p->crtc_id == crtc && p->fb_id ? drmModeGetFB2(fd, p->fb_id) : NULL;
        if (fb)
        {
            uint32_t id = p->plane_id;
            uint64_t type = prop(fd, id, "type", DRM_PLANE_TYPE_OVERLAY);
            cb_kms_layer *l = &re->layers[re->n_layers];
            memset(l, 0, sizeof *l);
            l->w = fb->width;
            l->h = fb->height;
            l->fourcc = fb->pixel_format;
            l->modifier = fb->flags & DRM_MODE_FB_MODIFIERS ? fb->modifier : DRM_FORMAT_MOD_INVALID;
            l->sx = prop(fd, id, "SRC_X", 0) / 65536.0;
            l->sy = prop(fd, id, "SRC_Y", 0) / 65536.0;
            l->sw = prop(fd, id, "SRC_W", (uint64_t)fb->width << 16) / 65536.0;
            l->sh = prop(fd, id, "SRC_H", (uint64_t)fb->height << 16) / 65536.0;
            l->x = (int32_t)prop(fd, id, "CRTC_X", 0);
            l->y = (int32_t)prop(fd, id, "CRTC_Y", 0);
            l->dw = (int32_t)prop(fd, id, "CRTC_W", fb->width);
            l->dh = (int32_t)prop(fd, id, "CRTC_H", fb->height);
            l->rotation = (uint32_t)prop(fd, id, "rotation", DRM_MODE_ROTATE_0);
            l->cursor = type == DRM_PLANE_TYPE_CURSOR;
            /* Drivers without zpos stack them in this order. */
            l->order = (uint32_t)prop(fd, id, "zpos",
                                      type == DRM_PLANE_TYPE_PRIMARY ? 0 : l->cursor ? 255
                                                                                     : 1);
            int e = fb->handles[0] ? export_fb(fd, fb, l, fds, &re->n_fds) : EPERM;
            if (!e)
                re->n_layers++;
            else
                re->error = e;
        }
        drmModeFreeFB2(fb);
        drmModeFreePlane(p);
    }
    drmModeFreePlaneResources(all);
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
            cards[n_cards++] = fd;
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
