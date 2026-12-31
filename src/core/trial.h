/* SPDX-License-Identifier: GPL-3.0-or-later */
/* NVIDIA cards on Windows: frames can reach NVENC through CUDA, the usual way, or through Direct3D 11, which is new and an
 * experiment that people turn on (`nvidia = d3d11`). They stay on the card then, or go through memory where that is not
 * possible. A file remembers whether that works here, and what games manage either way, a line for each minute, for the
 * log that people share. */
#ifndef CB_TRIAL_H
#define CB_TRIAL_H

#include <stdbool.h>
#include <stddef.h>

/* These numbers are in the file. */
typedef enum
{
    CB_WAY_CUDA,
    CB_WAY_D3D11,       /* up to 0.2.1 always, through memory */
    CB_WAY_D3D11_DIRECT /* frames never leave the card */
} cb_trial_way;

void cb_trial_path(char *out, size_t n);
/* Notes that a recorder starts. fresh: the new way. One of the three below follows then: */
void cb_trial_start(const char *path, bool fresh);
void cb_trial_works(const char *path);
void cb_trial_broken(const char *path, const char *why);
void cb_trial_stopped(const char *path); /* as somebody wanted, before it was known to work */
/* Why the new way is not to be used here; or false. Three starts with nothing after them count too. */
bool cb_trial_is_broken(const char *path, char *why, size_t n);
/* Somebody wants to try once more. */
void cb_trial_again(const char *path);
/* A minute with the same game in front. fps: frames it showed a second; worst: in the
 * worst second; hz: the screen's, more of them cannot be seen here. */
void cb_trial_minute(const char *path, cb_trial_way way, const char *game, int w, int h, int hz, double fps, double worst);
/* What came of it, in words for a person. Empty unless the new way was ever used. */
void cb_trial_report(const char *path, char *out, size_t n);

#endif
