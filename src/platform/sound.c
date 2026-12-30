/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/sound.h"
#include "core/os.h"
#include "sounds.h" /* made by CMake, of data/sounds */

#define WAITING 4 /* more of them in a row would tell nobody anything */

static struct
{
    cb_mutex lock;
    cb_cond wake;
    cb_thread thread;
    bool started, stop;
    cb_sound next[WAITING];
    int n;
} p;

static void *play_thread(void *arg)
{
    static const struct
    {
        const uint8_t *wav;
        size_t n;
    } sounds[CB_SOUNDS] = { { saved_wav, sizeof saved_wav }, { leaner_wav, sizeof leaner_wav }, { failed_wav, sizeof failed_wav } };
    char err[200];
    cb_lock(&p.lock);
    for (;;)
    {
        if (!p.n)
        {
            if (p.stop)
                break;
            cb_wait_until(&p.wake, &p.lock, cb_now_ns() + 60 * CB_NS);
            continue;
        }
        cb_sound s = p.next[0];
        for (int i = 1; i < p.n; i++)
            p.next[i - 1] = p.next[i];
        p.n--;
        cb_unlock(&p.lock);
        const bool played = cb_sound_wav(sounds[s].wav, sounds[s].n, err, sizeof err);
        LOGN("the sound for a clip that %s %s%s", s == CB_SOUND_SAVED ? "was saved" : s == CB_SOUND_LEANER ? "was saved with less quality"
                                                                                                           : "failed",
             played ? "was played" : "could not be played: ",
             played ? "" : err);
        cb_lock(&p.lock);
    }
    cb_unlock(&p.lock);
    return arg;
}

void cb_sound_play(cb_sound s)
{
    if (!p.started)
    {
        cb_mutex_init(&p.lock);
        cb_cond_init(&p.wake);
        p.stop = false;
        if (cb_thread_start(&p.thread, play_thread, NULL, "sound"))
            return;
        p.started = true;
    }
    cb_lock(&p.lock);
    if (p.n < WAITING)
        p.next[p.n++] = s;
    cb_signal(&p.wake);
    cb_unlock(&p.lock);
}

void cb_sound_stop(void)
{
    if (!p.started)
        return;
    cb_lock(&p.lock);
    p.stop = true;
    cb_signal(&p.wake);
    cb_unlock(&p.lock);
    cb_thread_join(p.thread);
    cb_mutex_destroy(&p.lock);
    cb_cond_destroy(&p.wake);
    p.started = false;
}
