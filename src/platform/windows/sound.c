/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/sound.h"

#include <stdio.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>

/* audio.c leaves out our own process. */
bool cb_sound_wav(const uint8_t *wav, size_t n, char *err, size_t errn)
{
    if (PlaySoundA((const char *)wav, NULL, SND_MEMORY | SND_SYNC | SND_NODEFAULT))
        return true;
    snprintf(err, errn, "Windows error %lu", GetLastError());
    return false;
}
