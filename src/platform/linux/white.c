/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/linux/white.h"
#include "color-management-v1-client-protocol.h"
#include "core/os.h"

#include <math.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client.h>

#define OUTPUTS 16
#define MOST 8.0f /* below that nobody could see the screen, and little is left of the picture */

struct cb_white
{
    char monitor[32];
    struct wl_display *dpy;
    struct wl_registry *reg;
    struct wp_color_manager_v1 *manager;
    struct wl_output *outputs[OUTPUTS];
    int n_outputs;
    struct wl_output *ours;
    struct wp_color_management_output_v1 *colours;
    struct wp_image_description_v1 *description;
    double max, reference;
    bool kde;
};

float cb_white_gain_of(double max, double reference)
{
    if (!(max > 0) || !(reference > 0) || reference >= max)
        return 1;
    /* Colours are stored as the 2.2nd root of light. */
    return fminf((float)pow(max / reference, 1 / 2.2), MOST);
}

/* ---- what it says about the colours of our monitor ---- */

static void info_done(void *data, struct wp_image_description_info_v1 *info)
{
    (void)data;
    wp_image_description_info_v1_destroy(info);
}
static void info_icc(void *data, struct wp_image_description_info_v1 *info, int32_t fd, uint32_t size)
{
    (void)data, (void)info, (void)size;
    close(fd);
}
static void info_primaries(void *data, struct wp_image_description_info_v1 *info, int32_t rx, int32_t ry,
                           int32_t gx, int32_t gy, int32_t bx, int32_t by, int32_t wx, int32_t wy)
{
    (void)data, (void)info, (void)rx, (void)ry, (void)gx, (void)gy, (void)bx, (void)by, (void)wx, (void)wy;
}
static void info_number(void *data, struct wp_image_description_info_v1 *info, uint32_t v)
{
    (void)data, (void)info, (void)v;
}
static void info_range(void *data, struct wp_image_description_info_v1 *info, uint32_t min, uint32_t max)
{
    (void)data, (void)info, (void)min, (void)max;
}
static void info_luminances(void *data, struct wp_image_description_info_v1 *info, uint32_t min,
                            uint32_t max, uint32_t reference)
{
    cb_white *w = data;
    (void)info, (void)min;
    if (max != w->max || reference != w->reference)
        LOGD("white is %u of %u cd/m2 on %s", reference, max, w->monitor);
    w->max = max;
    w->reference = reference;
}
static const struct wp_image_description_info_v1_listener info_events = {
    .done = info_done,
    .icc_file = info_icc,
    .primaries = info_primaries,
    .primaries_named = info_number,
    .tf_power = info_number,
    .tf_named = info_number,
    .luminances = info_luminances,
    .target_primaries = info_primaries,
    .target_luminance = info_range,
    .target_max_cll = info_number,
    .target_max_fall = info_number,
};

static void drop_description(cb_white *w)
{
    if (w->description)
        wp_image_description_v1_destroy(w->description);
    w->description = NULL;
}
static void description_failed(void *data, struct wp_image_description_v1 *d, uint32_t cause, const char *why)
{
    (void)d, (void)cause;
    LOGD("the desktop does not tell its colours: %s", why);
    drop_description(data);
}
static void description_ready(void *data, struct wp_image_description_v1 *d, uint32_t identity)
{
    (void)identity;
    wp_image_description_info_v1_add_listener(wp_image_description_v1_get_information(d), &info_events, data);
    drop_description(data);
}
static const struct wp_image_description_v1_listener description_events = {
    .failed = description_failed,
    .ready = description_ready,
};

static void ask(cb_white *w)
{
    drop_description(w);
    w->description = wp_color_management_output_v1_get_image_description(w->colours);
    wp_image_description_v1_add_listener(w->description, &description_events, w);
}
static void colours_changed(void *data, struct wp_color_management_output_v1 *c)
{
    (void)c;
    ask(data);
}
static const struct wp_color_management_output_v1_listener colours_events = { .image_description_changed = colours_changed };

/* ---- which monitor is ours ---- */

static void output_geometry(void *data, struct wl_output *o, int32_t x, int32_t y, int32_t w, int32_t h,
                            int32_t subpixel, const char *make, const char *model, int32_t transform)
{
    (void)data, (void)o, (void)x, (void)y, (void)w, (void)h, (void)subpixel, (void)make, (void)model, (void)transform;
}
static void output_mode(void *data, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t refresh)
{
    (void)data, (void)o, (void)flags, (void)w, (void)h, (void)refresh;
}
static void output_done(void *data, struct wl_output *o)
{
    (void)data, (void)o;
}
static void output_scale(void *data, struct wl_output *o, int32_t factor)
{
    (void)data, (void)o, (void)factor;
}
static void output_name(void *data, struct wl_output *o, const char *name)
{
    cb_white *w = data;
    if (!strcmp(name, w->monitor))
        w->ours = o;
}
static void output_description(void *data, struct wl_output *o, const char *text)
{
    (void)data, (void)o, (void)text;
}
static const struct wl_output_listener output_events = {
    output_geometry, output_mode, output_done, output_scale, output_name, output_description
};

static void manager_number(void *data, struct wp_color_manager_v1 *m, uint32_t v)
{
    (void)data, (void)m, (void)v;
}
static void manager_done(void *data, struct wp_color_manager_v1 *m)
{
    (void)data, (void)m;
}
static const struct wp_color_manager_v1_listener manager_events = {
    .supported_intent = manager_number,
    .supported_feature = manager_number,
    .supported_tf_named = manager_number,
    .supported_primaries_named = manager_number,
    .done = manager_done,
};

static void global(void *data, struct wl_registry *reg, uint32_t name, const char *what, uint32_t version)
{
    cb_white *w = data;
    if (!strcmp(what, wp_color_manager_v1_interface.name))
    {
        w->manager = wl_registry_bind(reg, name, &wp_color_manager_v1_interface, 1);
        wp_color_manager_v1_add_listener(w->manager, &manager_events, w);
    }
    else if (!strcmp(what, wl_output_interface.name) && version >= 4 && w->n_outputs < OUTPUTS)
    {
        struct wl_output *o = wl_registry_bind(reg, name, &wl_output_interface, 4);
        wl_output_add_listener(o, &output_events, w);
        w->outputs[w->n_outputs++] = o;
    }
    else if (!strncmp(what, "kde_output_", 11))
    {
        w->kde = true;
    }
}
static void global_gone(void *data, struct wl_registry *reg, uint32_t name)
{
    (void)data, (void)reg, (void)name;
}
static const struct wl_registry_listener registry_events = { global, global_gone };

/* ---- */

cb_white *cb_white_open(const char *monitor)
{
    cb_white *w = calloc(1, sizeof *w);
    if (!w)
        return NULL;
    snprintf(w->monitor, sizeof w->monitor, "%s", monitor);
    if (!getenv("WAYLAND_DISPLAY") || !(w->dpy = wl_display_connect(NULL)))
        goto none;
    w->reg = wl_display_get_registry(w->dpy);
    wl_registry_add_listener(w->reg, &registry_events, w);
    /* What there is, then the monitors' names. Other desktops may mean something else by
     * these numbers, so only KDE's are used. */
    if (wl_display_roundtrip(w->dpy) < 0 || !w->kde || !w->manager || wl_display_roundtrip(w->dpy) < 0 || !w->ours)
        goto none;
    w->colours = wp_color_manager_v1_get_output(w->manager, w->ours);
    wp_color_management_output_v1_add_listener(w->colours, &colours_events, w);
    ask(w);
    /* The description, then what is in it. */
    if (wl_display_roundtrip(w->dpy) < 0 || wl_display_roundtrip(w->dpy) < 0)
        goto none;
    return w;
none:
    cb_white_free(&w);
    return NULL;
}

void cb_white_free(cb_white **pw)
{
    cb_white *w = *pw;
    if (!w)
        return;
    if (w->dpy)
    {
        drop_description(w);
        if (w->colours)
            wp_color_management_output_v1_destroy(w->colours);
        if (w->manager)
            wp_color_manager_v1_destroy(w->manager);
        for (int i = 0; i < w->n_outputs; i++)
            wl_output_destroy(w->outputs[i]);
        if (w->reg)
            wl_registry_destroy(w->reg);
        wl_display_disconnect(w->dpy);
    }
    free(w);
    *pw = NULL;
}

void cb_white_look(cb_white *w)
{
    if (!w || wl_display_get_error(w->dpy))
        return; /* the desktop is gone; what it said last stays */
    while (wl_display_prepare_read(w->dpy))
        if (wl_display_dispatch_pending(w->dpy) < 0)
            return;
    wl_display_flush(w->dpy);
    struct pollfd p = { .fd = wl_display_get_fd(w->dpy), .events = POLLIN };
    if (poll(&p, 1, 0) > 0)
        wl_display_read_events(w->dpy);
    else
        wl_display_cancel_read(w->dpy);
    wl_display_dispatch_pending(w->dpy);
    wl_display_flush(w->dpy);
}

float cb_white_gain(const cb_white *w)
{
    return w ? cb_white_gain_of(w->max, w->reference) : 1;
}

float cb_white_level(const cb_white *w)
{
    return w ? (float)w->reference : 0;
}
