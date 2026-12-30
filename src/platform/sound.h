/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Tells how saving a clip went, for people who are in a game and do not see the window. */
#ifndef CB_SOUND_H
#define CB_SOUND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum
{
    CB_SOUND_SAVED,  /* the clip has been taken; compressing it goes on */
    CB_SOUND_LEANER, /* likewise, but it was recorded with less quality, see cb_recorder_leaner */
    CB_SOUND_FAILED,
    CB_SOUNDS
} cb_sound;

/* Returns at once; after the one before, if that still plays. From one thread. */
void cb_sound_play(cb_sound s);
/* Waits for the last one. */
void cb_sound_stop(void);

/* For the platforms: plays a WAV file from memory, 48 kHz, 16 bit, stereo, to its end. False if that did not work,
 * with a few words for the diary. It must not get into a track other than the mix, nor into the list of
 * programs that play sound. */
bool cb_sound_wav(const uint8_t *wav, size_t n, char *err, size_t errn);
#define CB_WAV_HEADER 44 /* bytes, in ours */

#endif
