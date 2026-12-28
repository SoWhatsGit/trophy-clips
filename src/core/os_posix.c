/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/os.h"

#include <errno.h>
#include <fcntl.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

int64_t cb_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * CB_NS + ts.tv_nsec;
}

void cb_mutex_init(cb_mutex *m)
{
    pthread_mutex_init(m, NULL);
}
void cb_mutex_destroy(cb_mutex *m)
{
    pthread_mutex_destroy(m);
}
void cb_lock(cb_mutex *m)
{
    pthread_mutex_lock(m);
}
void cb_unlock(cb_mutex *m)
{
    pthread_mutex_unlock(m);
}
void cb_cond_destroy(cb_cond *c)
{
    pthread_cond_destroy(c);
}
void cb_signal(cb_cond *c)
{
    pthread_cond_signal(c);
}

void cb_cond_init(cb_cond *c)
{
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_cond_init(c, &a);
    pthread_condattr_destroy(&a);
}

void cb_wait_until(cb_cond *c, cb_mutex *m, int64_t ns)
{
    struct timespec ts = { .tv_sec = ns / CB_NS, .tv_nsec = ns % CB_NS };
    pthread_cond_timedwait(c, m, &ts);
}

int cb_thread_start(cb_thread *t, void *(*fn)(void *), void *arg, const char *name)
{
    int r = pthread_create(t, NULL, fn, arg);
    if (r)
        return -r;
    pthread_setname_np(*t, name);
    return 0;
}

void cb_thread_join(cb_thread t)
{
    pthread_join(t, NULL);
}

void cb_process_recorder(void)
{
    signal(SIGPIPE, SIG_IGN);
}
void cb_thread_urgent(void)
{
} /* the background ones step aside instead */

void cb_sleep_ms(int ms)
{
    struct timespec ts = { ms / 1000, ms % 1000 * 1000000L };
    nanosleep(&ts, NULL);
}

bool cb_exists(const char *path)
{
    return !access(path, F_OK);
}
bool cb_dir_writable(const char *path)
{
    return !access(path, W_OK);
}
int cb_replace_file(const char *from, const char *to)
{
    return rename(from, to) ? -errno : 0;
}

int64_t cb_file_size(const char *path)
{
    struct stat st;
    return stat(path, &st) ? -1 : st.st_size;
}

static int events[2] = { -1, -1 }; /* a pipe: one byte for each event */

static void raise_event(char what)
{
    int e = errno;
    /* If it is full, plenty of the same is waiting already. */
    if (write(events[1], &what, 1) < 0)
    {
    }
    errno = e;
}

static void on_signal(int sig)
{
    raise_event(sig == SIGUSR1 ? 's' : 'q');
}

/* A handler, not signalfd: that needs the signals blocked in every thread, and the
 * libraries have started some by now. In any of those, the signal ended us.
 * Not earlier, so that Ctrl+C works normally while the desktop's screen picker is
 * open. */
int cb_events_init(void)
{
    static const int signals[] = { SIGINT, SIGTERM, SIGHUP, SIGUSR1 /* save */ };
    struct sigaction sa = { .sa_handler = on_signal, .sa_flags = SA_RESTART }, old;
    if (events[0] < 0 && pipe2(events, O_CLOEXEC | O_NONBLOCK))
        return -errno;
    sigfillset(&sa.sa_mask);
    for (int i = 0; i < 4; i++)
        if (!sigaction(signals[i], NULL, &old) && old.sa_handler != SIG_IGN) /* as nohup does */
            sigaction(signals[i], &sa, NULL);
    return 0;
}

void cb_events_save(void)
{
    raise_event('s');
}

int cb_events_wait(intptr_t listen_socket, int timeout_ms)
{
    struct pollfd p[] = { { (int)listen_socket, POLLIN, 0 }, { events[0], POLLIN, 0 } };
    char what;
    int ev = 0;
    if (poll(p, 2, timeout_ms) <= 0)
        return 0;
    if (p[0].revents)
        ev |= CB_EV_CLIENT;
    if (p[1].revents && read(events[0], &what, 1) == 1)
        ev |= what == 's' ? CB_EV_SAVE : CB_EV_QUIT;
    return ev;
}

/* Adds those of a list such as 0-3,8 that are allowed. */
static void add_list(const char *list, const cpu_set_t *allowed, cpu_set_t *to)
{
    for (char *p = (char *)list; *p && *p != '\n';)
    {
        long a = strtol(p, &p, 10), b = a;
        if (*p == '-')
            b = strtol(p + 1, &p, 10);
        for (; a <= b && a < CPU_SETSIZE; a++)
            if (CPU_ISSET((int)a, allowed))
                CPU_SET((int)a, to);
        if (*p != ',')
            break;
        p++;
    }
}

/* The last cores, whole ones, until there are n threads. Where some cores are small, the
 * last are. */
static void last_cores(const cpu_set_t *allowed, int n, cpu_set_t *part)
{
    CPU_ZERO(part);
    for (int cpu = CPU_SETSIZE - 1; cpu >= 0 && CPU_COUNT(part) < n; cpu--)
    {
        char path[96], list[256] = "";
        if (!CPU_ISSET(cpu, allowed) || CPU_ISSET(cpu, part))
            continue;
        CPU_SET(cpu, part);
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", cpu);
        FILE *f = fopen(path, "r");
        if (f && fgets(list, sizeof list, f))
            add_list(list, allowed, part);
        if (f)
            fclose(f);
    }
}

/* How much Linux likes to put work on a processor, or 0 if it does not say. */
static long rank(int cpu)
{
    char path[96];
    long n = 0;
    snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/amd_pstate_prefcore_ranking", cpu);
    FILE *f = fopen(path, "r");
    if (f && fscanf(f, "%ld", &n) != 1)
        n = 0;
    if (f)
        fclose(f);
    return n;
}

/* Of several parts that have an L3 cache each, the one where games are not: Linux fills the
 * other first. That can be either on processors with 3D V-Cache, and change while they run.
 * If Linux does not say, the one with the smallest cache; the last of equals. */
static bool spare_part(const cpu_set_t *allowed, cpu_set_t *part)
{
    long best = 0, best_rank = 0;
    int parts = 0;
    for (int cpu = 0; cpu < CPU_SETSIZE; cpu++)
    {
        char path[96], list[256] = "";
        long kb = 0;
        if (!CPU_ISSET(cpu, allowed))
            continue;
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cache/index3/size", cpu);
        FILE *f = fopen(path, "r");
        if (!f || fscanf(f, "%ld", &kb) != 1)
            kb = 0;
        if (f)
            fclose(f);
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cache/index3/shared_cpu_list", cpu);
        if (!kb || !(f = fopen(path, "r")))
            return false;
        if (!fgets(list, sizeof list, f))
            list[0] = 0;
        fclose(f);
        if (strtol(list, NULL, 10) != cpu) /* seen with the first of its part */
            continue;
        cpu_set_t these;
        CPU_ZERO(&these);
        add_list(list, allowed, &these);
        long liked = 0;
        for (int i = cpu; i < CPU_SETSIZE; i++)
            if (CPU_ISSET(i, &these) && rank(i) > liked)
                liked = rank(i);
        if (!parts++ || (liked && best_rank && liked != best_rank ? liked < best_rank : kb <= best))
        {
            best_rank = liked;
            best = kb;
            *part = these;
        }
    }
    return parts > 1 && CPU_COUNT(part) >= 4;
}

static int background_threads; /* 0: nothing is in the background */

void cb_thread_background(bool hurry)
{
    cpu_set_t all, part;
    if (!sched_getaffinity(getpid(), sizeof all, &all)) /* the main thread's, never changed */
    {
        int n = CPU_COUNT(&all), many = n / 4 < 2 ? 2 : n / 4 > 8 ? 8
                                                                  : n / 4;
        if (spare_part(&all, &part))
            background_threads = many < CPU_COUNT(&part) ? many : CPU_COUNT(&part);
        else if (hurry)
        {
            part = all;
            background_threads = many;
        }
        else
        {
            last_cores(&all, n > 4 && n < 16 ? 2 : n < 16 ? 1
                                                          : n / 8,
                       &part);
            background_threads = CPU_COUNT(&part);
        }
        if (CPU_COUNT(&part))
            sched_setaffinity(0, sizeof part, &part);
    }
    /* On Linux both apply to the thread, not the whole process. */
    struct sched_param sp = { 0 };
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 19);
    sched_setscheduler(0, SCHED_BATCH, &sp);
}

int cb_background_threads(void)
{
    return background_threads;
}

/* Threads inherit it. The calling one must not stay that way: it takes locks that the
 * recorder needs too. */
void cb_background_workers(bool on)
{
    struct sched_param sp = { 0 };
    if (background_threads)
        sched_setscheduler(0, on ? SCHED_IDLE : SCHED_BATCH, &sp);
}
void cb_background_settle(void)
{
}

void cb_trim_memory(void)
{
#ifdef __GLIBC__
    malloc_trim(0);
#endif
}

int cb_mkdir_p(const char *path)
{
    char buf[1024];
    if (snprintf(buf, sizeof buf, "%s", path) >= (int)sizeof buf)
        return -ENAMETOOLONG;
    for (char *p = buf + 1; *p; p++)
    {
        if (*p != '/')
            continue;
        *p = 0;
        if (mkdir(buf, 0755) && errno != EEXIST)
            return -errno;
        *p = '/';
    }
    return mkdir(buf, 0755) && errno != EEXIST ? -errno : 0;
}

static const char *home(void)
{
    const char *h = getenv("HOME");
    return h && *h ? h : "/tmp";
}

static void xdg(char *out, size_t n, const char *var, const char *fallback)
{
    const char *v = getenv(var);
    if (v && *v == '/')
        snprintf(out, n, "%s/trophy-clips", v);
    else
        snprintf(out, n, "%s/%s/trophy-clips", home(), fallback);
}

void cb_config_dir(char *out, size_t n)
{
    xdg(out, n, "XDG_CONFIG_HOME", ".config");
}
void cb_state_dir(char *out, size_t n)
{
    xdg(out, n, "XDG_STATE_HOME", ".local/state");
}
void cb_default_clip_dir(char *out, size_t n)
{
    snprintf(out, n, "%s/Videos/Clips", home());
}

void cb_ipc_path(char *out, size_t n)
{
    const char *o = getenv("TROPHY_SOCKET"), *r = getenv("XDG_RUNTIME_DIR");
    if (o && *o)
        snprintf(out, n, "%s", o);
    else if (r && *r)
        snprintf(out, n, "%s/trophy-clips.sock", r);
    else
        snprintf(out, n, "%s/.trophy-clips.sock", home());
}
