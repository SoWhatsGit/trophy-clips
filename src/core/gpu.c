/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/gpu.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static size_t get(const char *drm, int node, const char *name, char *buf, size_t n)
{
    char path[512];
    snprintf(path, sizeof path, "%s/renderD%d/device/%s", drm, node, name);
    FILE *f = fopen(path, "rb");
    size_t got = f ? fread(buf, 1, n - 1, f) : 0;
    if (f)
        fclose(f);
    buf[got] = 0;
    return got;
}

long long cb_gpu_memory(const char *drm, int node)
{
    char s[64];
    long long n = 0;
    return get(drm, node, "mem_info_vram_total", s, sizeof s) && sscanf(s, "%lld", &n) == 1 ? n : 0;
}

int cb_gpu_order(const char *drm, int nodes[CB_MAX_GPUS])
{
    struct
    {
        bool card;
        unsigned long long vram;
    } gpu[CB_MAX_GPUS], g;
    int n = 0;
    for (int node = 128; node < 192 && n < CB_MAX_GPUS; node++)
    {
        char s[1024];
        unsigned vendor = 0, bus = 0;
        if (!get(drm, node, "vendor", s, sizeof s) || sscanf(s, "%x", &vendor) != 1)
            continue;
        g.vram = (unsigned long long)cb_gpu_memory(drm, node);

        if (vendor == 0x1002)
        {
            /* The third byte is the format of the table: 1 for cards, 2 and up
             * for processors. Without it, those have little memory of their own. */
            g.card = get(drm, node, "gpu_metrics", s, sizeof s) > 3 ? s[2] == 1
                                                                    : g.vram >= 3ULL << 30;
        }
        else
        {
            /* Intel's built-in GPU sits on the first bus, and cards never do. */
            get(drm, node, "uevent", s, sizeof s);
            const char *slot = strstr(s, "PCI_SLOT_NAME=");
            g.card = slot && sscanf(slot, "PCI_SLOT_NAME=%*x:%x:", &bus) == 1 && bus;
        }

        int i = n++;
        for (; i > 0 && (g.card != gpu[i - 1].card ? g.card : g.vram > gpu[i - 1].vram); i--)
        {
            gpu[i] = gpu[i - 1];
            nodes[i] = nodes[i - 1];
        }
        gpu[i] = g;
        nodes[i] = node;
    }
    return n;
}
