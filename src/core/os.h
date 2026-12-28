/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Thin OS layer: monotonic time, threads, logging. One .c file per OS. */
#ifndef CB_OS_H
#define CB_OS_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <time.h>

#ifdef _WIN32
/* Same size and layout as SRWLOCK and CONDITION_VARIABLE, so that windows.h
 * does not leak into everything. */
typedef struct
{
    void *p;
} cb_mutex;
typedef struct
{
    void *p;
} cb_cond;
typedef void *cb_thread;
#define strtok_r strtok_s
#define strcasecmp _stricmp
#define strncasecmp _strnicmp
#else
#include <pthread.h>
#include <strings.h>
typedef pthread_mutex_t cb_mutex;
typedef pthread_cond_t cb_cond;
typedef pthread_t cb_thread;
#endif

#define CB_NS 1000000000LL

int64_t cb_now_ns(void); /* the clock every timestamp in the program uses */

void cb_mutex_init(cb_mutex *m);
void cb_mutex_destroy(cb_mutex *m);
void cb_lock(cb_mutex *m);
void cb_unlock(cb_mutex *m);
void cb_cond_init(cb_cond *c);
void cb_cond_destroy(cb_cond *c);
void cb_signal(cb_cond *c);
void cb_wait_until(cb_cond *c, cb_mutex *m, int64_t deadline_ns);
int cb_thread_start(cb_thread *t, void *(*fn)(void *), void *arg, const char *name);
void cb_thread_join(cb_thread t);
/* Set up a process that records: its threads should not disturb a game. */
void cb_process_recorder(void);
/* For the threads that must keep up with the screen and the sound. */
void cb_thread_urgent(void);
/* Yield to everything else: for the calling thread and threads it starts. Low priority
 * alone hardly helps a game, as cores, caches and power are shared. So on processors made
 * of parts with a cache each, it stays on the part with the smallest; on others on an
 * eighth of the cores, unless in a hurry. May be called again. */
void cb_thread_background(bool hurry);
/* How many threads should work there. */
int cb_background_threads(void);
/* Between on and off, new threads get only time that nobody else wants; for libraries
 * that start their own. Windows threads do not inherit anything, so it sees to that. */
void cb_background_workers(bool on);
/* Once more for the threads from then, as x265 goes its own way at first. */
void cb_background_settle(void);
void cb_sleep_ms(int ms);
/* Hand freed memory back to the system after a big job. */
void cb_trim_memory(void);

/* Paths are UTF-8. Negative errno on failure. */
int cb_mkdir_p(const char *path);
bool cb_exists(const char *path);
bool cb_dir_writable(const char *path);
int cb_replace_file(const char *from, const char *to); /* `to` may exist */
int64_t cb_file_size(const char *path);                /* or -1 */
void cb_local_time(struct tm *t);
const char *cb_strcasestr(const char *hay, const char *needle);
/* Directories are returned without a trailing slash. */
void cb_config_dir(char *out, size_t n);
void cb_state_dir(char *out, size_t n);
void cb_default_clip_dir(char *out, size_t n);
void cb_ipc_path(char *out, size_t n);

/* What the recorder's main loop waits for. */
enum
{
    CB_EV_CLIENT = 1,
    CB_EV_QUIT = 2,
    CB_EV_SAVE = 4
};
/* Call after the capture threads exist. */
int cb_events_init(void);
void cb_events_save(void); /* raises CB_EV_SAVE; from any thread */
/* Waits up to timeout_ms; returns a combination of CB_EV_*. */
int cb_events_wait(intptr_t listen, int timeout_ms); /* listen: from cb_ipc_listen */

enum
{
    CB_ERROR,
    CB_WARN,
    CB_INFO,
    CB_DEBUG
};
extern int cb_log_level;
#ifdef _WIN32
void cb_log(int level, const char *fmt, ...) __attribute__((format(gnu_printf, 2, 3)));
#else
void cb_log(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#endif
#define LOGE(...) cb_log(CB_ERROR, __VA_ARGS__)
#define LOGW(...) cb_log(CB_WARN, __VA_ARGS__)
#define LOGI(...) cb_log(CB_INFO, __VA_ARGS__)
#define LOGD(...) cb_log(CB_DEBUG, __VA_ARGS__)

#endif
