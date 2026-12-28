/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Finds out whether games run faster if pictures reach NVENC without CUDA, on the computers
 * of people who only play: each start of the recorder uses one of the two ways, and what
 * games manage meanwhile goes into a file, a line for each minute. */
#ifndef CB_TRIAL_H
#define CB_TRIAL_H

#include <stdbool.h>
#include <stddef.h>

void cb_trial_path(char *out, size_t n);
/* Whether it is the new way's turn: that with less time in games so far, but never one that
 * does not work here. Notes the start; `cb_trial_works` has to follow. */
bool cb_trial_turn(const char *path);
void cb_trial_works(const char *path);
void cb_trial_broken(const char *path, const char *why);
/* A minute with the same game in front. fps: pictures it showed a second; worst: in the
 * worst second; hz: the screen's, more of them cannot be seen here. */
void cb_trial_minute(const char *path, bool fresh, const char *game, int w, int h, int hz, double fps, double worst);
/* What came of it, in words for a person. Empty without a file. */
void cb_trial_report(const char *path, char *out, size_t n);

#endif
