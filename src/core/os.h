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
/* That eighth, in threads: of `all`, `small` are on small cores. Those a game needs least, so it takes all of them, up to a
 * quarter of all threads. */
int cb_saving_threads(int all, int small);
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
/* Memory straight from the system, which has it back at once when it is freed. NULL if there is none. */
void *cb_pages_new(size_t n);
void cb_pages_free(void *p, size_t n);

/* Paths are UTF-8. Negative errno on failure. */
int cb_mkdir_p(const char *path);
/* A folder that people do not see; the ones above it exist. Its name begins with a dot, but Windows wants to be told. */
int cb_mkdir_hidden(const char *path);
bool cb_exists(const char *path);
bool cb_dir_writable(const char *path);
int cb_replace_file(const char *from, const char *to); /* `to` may exist */
int64_t cb_file_size(const char *path);                /* or -1 */
void cb_local_time(struct tm *t);
/* The local time as 2026-12-28 13:05:11; returns the milliseconds. */
int cb_stamp(char *out, size_t n);
/* When the computer was started, written the same way. Windows, which mostly only pretends to
 * shut down, may tell of a start before that. */
void cb_boot_stamp(char *out, size_t n);
const char *cb_strcasestr(const char *hay, const char *needle);

/* A file that several programs add to; each cb_append arrives in one piece. -1 on failure. */
intptr_t cb_append_open(const char *path);
void cb_append(intptr_t f, const char *text, size_t n);
void cb_append_sync(intptr_t f); /* onto the drive, which can take long */
void cb_append_close(intptr_t f);
/* Large files that only one of our programs has at a time. -1 if that cannot be opened; else 0 or a negative errno, and for reading
 * the number of bytes. */
intptr_t cb_big_open(const char *path, bool create);
int cb_big_write(intptr_t f, const char *data, size_t n);
int cb_big_settle(intptr_t f); /* onto the drive, and out of the system's memory */
int cb_big_seek(intptr_t f, int64_t to);
int cb_big_write_at(intptr_t f, int64_t at, const char *data, size_t n);
int64_t cb_big_read(intptr_t f, char *data, size_t n);
void cb_big_close(intptr_t f);
/* If this program crashes, say so in that file, and where. */
void cb_crash_log(intptr_t f, const char *who);
/* And writes this byte into that one of our large files. -1: into none. */
void cb_crash_mark(intptr_t f, int64_t at, char value);

/* Keeps an eye on a program that we have just started, to know later how it ended. -1 if that is not possible. */
intptr_t cb_watch(int64_t pid);
/* Whether somebody ended it by force, as with the Task Manager or `kill -9`. False if it goes on, ended by itself, crashed, or if
 * nobody can tell (Linux before 6.15). */
bool cb_ended_by_force(intptr_t w);
void cb_watch_close(intptr_t w);

typedef struct
{
    int64_t total, free;           /* the computer's memory; what programs could still get */
    int64_t swap_total, swap_free; /* on the drive, or compressed */
    int64_t mine, mine_swapped;    /* this program's */
    double cpu_mine;               /* seconds of all its threads so far */
    double cpu_busy, cpu_all;      /* of all processors together, for differences */
} cb_load;
void cb_load_now(cb_load *l);
int64_t cb_disk_free(const char *path);  /* or -1 */
bool cb_dir_in_memory(const char *path); /* as /tmp often is on Linux */
/* Whether Windows has a driver for an NVIDIA card. Elsewhere false. */
bool cb_has_nvidia(void);
/* A line each: system, processor, memory, mainboard, graphics cards, monitors. No serial numbers. */
void cb_computer(char *out, size_t n);
/* What the system itself noted in the last days that may matter: blue screens, graphics drivers that hung, memory
 * that ran out. One line each, or empty. */
void cb_system_trouble(char *out, size_t n);

/* Directories are returned without a trailing slash. */
void cb_config_dir(char *out, size_t n);
void cb_state_dir(char *out, size_t n);
void cb_cache_dir(char *out, size_t n);
void cb_default_clip_dir(char *out, size_t n);
/* A file that only one program at a time can have, and that is free again when that ends: what cb_big_close
 * takes, or -1 if that cannot be, or -2 if another one has it. */
intptr_t cb_turn_file(const char *path);
void cb_ipc_path(char *out, size_t n, bool finisher); /* see ipc.h */

/* What the recorder's main loop waits for. */
enum
{
    CB_EV_CLIENT = 1,
    CB_EV_QUIT = 2,
    CB_EV_SAVE = 4,
    CB_EV_LEAVE = 8,  /* with CB_EV_QUIT: the computer goes off, or somebody ends us; there is no time */
    CB_EV_HANGUP = 16 /* with CB_EV_QUIT: only the terminal is gone */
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
    CB_NOTE, /* only for the diary, see diary.h */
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
#define LOGN(...) cb_log(CB_NOTE, __VA_ARGS__)
#define LOGD(...) cb_log(CB_DEBUG, __VA_ARGS__)

#endif
