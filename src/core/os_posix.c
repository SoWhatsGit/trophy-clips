/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/os.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#ifdef __GLIBC__
#include <execinfo.h>
#include <gnu/libc-version.h>
#include <malloc.h>
#endif
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/vfs.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <sys/wait.h>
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
    raise_event(sig == SIGUSR1 ? 's' : sig == SIGTERM ? 't'
                                   : sig == SIGHUP    ? 'h'
                                                      : 'q');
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
        ev |= what == 's' ? CB_EV_SAVE : what == 't' ? CB_EV_QUIT | CB_EV_LEAVE
                                   : what == 'h'     ? CB_EV_QUIT | CB_EV_HANGUP
                                                     : CB_EV_QUIT;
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

/* Intel's, in threads. */
static int small_cores(const cpu_set_t *allowed)
{
    char list[256] = "";
    cpu_set_t these;
    CPU_ZERO(&these);
    FILE *f = fopen("/sys/devices/cpu_atom/cpus", "r");
    if (f && fgets(list, sizeof list, f))
        add_list(list, allowed, &these);
    if (f)
        fclose(f);
    return CPU_COUNT(&these);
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
            last_cores(&all, cb_saving_threads(n, small_cores(&all)), &part);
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

void *cb_pages_new(size_t n)
{
    void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}
void cb_pages_free(void *p, size_t n)
{
    munmap(p, n);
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

int cb_mkdir_hidden(const char *path)
{
    return mkdir(path, 0700) && errno != EEXIST ? -errno : 0;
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
void cb_cache_dir(char *out, size_t n)
{
    xdg(out, n, "XDG_CACHE_HOME", ".cache");
}
void cb_default_clip_dir(char *out, size_t n)
{
    snprintf(out, n, "%s/Videos/Clips", home());
}

void cb_ipc_path(char *out, size_t n, bool finisher)
{
    const char *o = getenv("TROPHY_SOCKET"), *r = getenv("XDG_RUNTIME_DIR"), *more = finisher ? "-finish" : "";
    if (o && *o)
        snprintf(out, n, "%s%s", o, more);
    else if (r && *r)
        snprintf(out, n, "%s/trophy-clips.sock%s", r, more);
    else
        snprintf(out, n, "%s/.trophy-clips.sock%s", home(), more);
}

/* ---- for the diary ---- */

intptr_t cb_turn_file(const char *path)
{
    int f = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (f < 0 || !flock(f, LOCK_EX | LOCK_NB))
        return f;
    int busy = errno == EWOULDBLOCK;
    close(f);
    return busy ? -2 : -1;
}

intptr_t cb_big_open(const char *path, bool create)
{
    int f = open(path, O_RDWR | O_CLOEXEC | (create ? O_CREAT | O_EXCL : 0), 0600);
    if (f >= 0 && flock(f, LOCK_EX | LOCK_NB))
    {
        if (create) /* some drives know no locks */
            unlink(path);
        close(f);
        return -1;
    }
    return f;
}
int cb_big_write(intptr_t f, const char *data, size_t n)
{
    while (n)
    {
        ssize_t k = write((int)f, data, n);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            return k < 0 ? -errno : -EIO;
        data += k;
        n -= (size_t)k;
    }
    return 0;
}
int cb_big_settle(intptr_t f)
{
    if (fdatasync((int)f))
        return -errno;
    posix_fadvise((int)f, 0, 0, POSIX_FADV_DONTNEED);
    return 0;
}
int cb_big_seek(intptr_t f, int64_t to)
{
    return lseek((int)f, to, SEEK_SET) < 0 ? -errno : 0;
}
int cb_big_write_at(intptr_t f, int64_t at, const char *data, size_t n)
{
    return pwrite((int)f, data, n, at) == (ssize_t)n ? 0 : -EIO;
}
int64_t cb_big_read(intptr_t f, char *data, size_t n)
{
    ssize_t k;
    while ((k = read((int)f, data, n)) < 0 && errno == EINTR)
        ;
    return k < 0 ? -errno : k;
}
void cb_big_close(intptr_t f)
{
    close((int)f);
}

intptr_t cb_append_open(const char *path)
{
    return open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
}
void cb_append(intptr_t f, const char *text, size_t n)
{
    ssize_t r = write((int)f, text, n);
    (void)r;
}
void cb_append_sync(intptr_t f)
{
    fdatasync((int)f);
}
void cb_append_close(intptr_t f)
{
    close((int)f);
}

#if !defined __SANITIZE_ADDRESS__ /* which reports crashes itself, and better */
static volatile int crash_file = -1;
static char crash_who[16];
static volatile int mark_file = -1;
static volatile int64_t mark_at;
static volatile char mark;

/* Not everything in here is allowed in a signal handler, but there is nothing left to
 * lose: the alarm ends a program that hangs in it. */
static void crashed(int sig, siginfo_t *info, void *context)
{
    int f = crash_file;
    crash_file = -1;
    alarm(5);
    if (mark_file >= 0)
    {
        cb_big_write_at(mark_file, mark_at, (const char *)&mark, 1);
        fdatasync(mark_file);
    }
    if (f >= 0)
    {
        char when[32], line[200], name[17] = "";
        int ms = cb_stamp(when, sizeof when);
        pthread_getname_np(pthread_self(), name, sizeof name);
        int n = snprintf(line, sizeof line, "%s.%03d %s: error: crashed: signal %d (%s) at %p, in the thread %s\n",
                         when, ms, crash_who, sig, sig == SIGSEGV ? "bad memory" : sig == SIGABRT ? "gave up"
                                                                                                  : "other",
                         sig == SIGABRT ? NULL : info->si_addr, name);
        cb_append(f, line, (size_t)n);
#ifdef __GLIBC__
        void *at[40];
        backtrace_symbols_fd(at, backtrace(at, 40), f);
#endif
        fdatasync(f);
    }
    /* Going back does it again, this time without us, and the system can keep what it
     * needs. A signal that somebody sent does not come again by itself. */
    if (info->si_code <= 0 && sig != SIGABRT)
        raise(sig);
}
#endif

void cb_crash_log(intptr_t f, const char *who)
{
#if !defined __SANITIZE_ADDRESS__
    static bool done;
    snprintf(crash_who, sizeof crash_who, "%s", who);
    crash_file = (int)f;
    if (done || f < 0)
        return;
    done = true;
#ifdef __GLIBC__
    void *at[4];
    backtrace(at, 4); /* loads a library the first time */
#endif
    struct sigaction a = { .sa_sigaction = crashed, .sa_flags = SA_SIGINFO | SA_RESETHAND | SA_NODEFER };
    static const int all[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };
    for (size_t i = 0; i < sizeof all / sizeof *all; i++)
        sigaction(all[i], &a, NULL);
#else
    (void)f;
    (void)who;
#endif
}

void cb_crash_mark(intptr_t f, int64_t at, char value)
{
#if !defined __SANITIZE_ADDRESS__
    mark_file = -1;
    mark_at = at;
    mark = value;
    mark_file = (int)f;
#else
    (void)f;
    (void)at;
    (void)value;
#endif
}

static int64_t number_in(const char *path, const char *key);
static int64_t oom_before; /* how many programs the system had ended for want of memory */

intptr_t cb_watch(int64_t pid)
{
    oom_before = number_in("/proc/vmstat", "oom_kill");
#if defined __linux__ && defined SYS_pidfd_open
    return pid > 0 ? syscall(SYS_pidfd_open, (pid_t)pid, 0) : -1;
#else
    return -1;
#endif
}

bool cb_ended_by_force(intptr_t w)
{
#ifdef __linux__
    /* `struct pidfd_info` as it was at first, for older headers */
    struct
    {
        uint64_t mask, cgroup;
        uint32_t pid, tgid, ppid, ids[8];
        int32_t status;
    } info;
    _Static_assert(sizeof info == 64, "what the kernel expects");
    const uint64_t EXIT = 1 << 3;
    struct pollfd p = { .fd = (int)w, .events = POLLIN };
    if (w < 0 || poll(&p, 1, 300) < 1) /* its socket is closed a moment before it is gone */
        return false;
    for (int i = 0; i < 20; i++, cb_sleep_ms(10))
    { /* known when its parent has looked, which is the system by now */
        memset(&info, 0, sizeof info);
        info.mask = EXIT;
        if (ioctl((int)w, _IOWR(0xFF, 11, info), &info))
        {
            if (errno == ESRCH) /* gone, but not looked at yet */
                continue;
            return false;
        }
        if (info.mask & EXIT)
            return WIFSIGNALED(info.status) && WTERMSIG(info.status) == SIGKILL &&
                   number_in("/proc/vmstat", "oom_kill") == oom_before;
    }
#endif
    return false;
}

void cb_watch_close(intptr_t w)
{
    if (w >= 0)
        close((int)w);
}

/* The number behind `key` in a file like /proc/meminfo, or 0. */
static int64_t number_in(const char *path, const char *key)
{
    char line[256];
    long long v = 0;
    size_t n = strlen(key);
    FILE *f = fopen(path, "re");
    while (f && fgets(line, sizeof line, f))
        if (!strncmp(line, key, n) && sscanf(line + n, "%*[ :\t]%lld", &v) == 1)
            break;
    if (f)
        fclose(f);
    return v;
}

void cb_load_now(cb_load *l)
{
    static const char mem[] = "/proc/meminfo", me[] = "/proc/self/status";
    *l = (cb_load){
        .total = number_in(mem, "MemTotal") * 1024,
        .free = number_in(mem, "MemAvailable") * 1024,
        .swap_total = number_in(mem, "SwapTotal") * 1024,
        .swap_free = number_in(mem, "SwapFree") * 1024,
        .mine = number_in(me, "VmRSS") * 1024,
        .mine_swapped = number_in(me, "VmSwap") * 1024,
    };
    struct rusage u;
    if (!getrusage(RUSAGE_SELF, &u))
        l->cpu_mine = (double)(u.ru_utime.tv_sec + u.ru_stime.tv_sec) + (double)(u.ru_utime.tv_usec + u.ru_stime.tv_usec) / 1e6;
    long long t[8] = { 0 };
    FILE *f = fopen("/proc/stat", "re");
    if (f && fscanf(f, "cpu %lld %lld %lld %lld %lld %lld %lld %lld", t, t + 1, t + 2, t + 3, t + 4, t + 5, t + 6, t + 7) >= 4)
    {
        for (int i = 0; i < 8; i++)
            l->cpu_all += (double)t[i];
        l->cpu_busy = l->cpu_all - (double)(t[3] + t[4]); /* idle, and idle because of a drive */
    }
    if (f)
        fclose(f);
}

int64_t cb_disk_free(const char *path)
{
    struct statvfs s;
    return statvfs(path, &s) ? -1 : (int64_t)s.f_bavail * (int64_t)s.f_frsize;
}

bool cb_has_nvidia(void)
{
    return false;
}

bool cb_dir_in_memory(const char *path)
{
    struct statfs s;
    return !statfs(path, &s) && (s.f_type == 0x01021994 || (unsigned long)s.f_type == 0x858458f6); /* tmpfs, ramfs */
}

void cb_boot_stamp(char *out, size_t n)
{
    time_t at = (time_t)number_in("/proc/stat", "btime");
    struct tm t;
    localtime_r(&at, &t);
    strftime(out, n, "%Y-%m-%d %H:%M:%S", &t);
}

/* What stands behind the first `key` in a file, up to the end of the line. */
static void text_in(const char *path, const char *key, char *out, size_t n)
{
    char line[512];
    FILE *f = fopen(path, "re");
    out[0] = 0;
    while (f && !*out && fgets(line, sizeof line, f))
    {
        char *at = strstr(line, key);
        if (!at)
            continue;
        at += strlen(key);
        at += strspn(at, " :\t");
        at[strcspn(at, "\n")] = 0;
        snprintf(out, n, "%s", at);
    }
    if (f)
        fclose(f);
}

/* The first line of a file, or empty. */
static void line_of(const char *path, char *out, size_t n)
{
    FILE *f = fopen(path, "re");
    if (!f || !fgets(out, (int)n, f))
        out[0] = 0;
    if (f)
        fclose(f);
    out[strcspn(out, "\n")] = 0;
}

typedef struct
{
    char *out;
    size_t n, len;
} lines;

static void __attribute__((format(printf, 2, 3))) say(lines *l, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(l->out + l->len, l->n - l->len, fmt, ap);
    va_end(ap);
    if (k > 0)
        l->len = l->len + (size_t)k < l->n ? l->len + (size_t)k : l->n - 1;
}

/* What the list that lspci uses calls a card. */
static void pci_name(unsigned vendor, unsigned device, char *out, size_t n)
{
    static const char *const lists[] = { "/usr/share/hwdata/pci.ids", "/usr/share/misc/pci.ids", "/usr/share/pci.ids" };
    char line[256], key[12];
    FILE *f = NULL;
    out[0] = 0;
    for (size_t i = 0; !f && i < sizeof lists / sizeof *lists; i++)
        f = fopen(lists[i], "re");
    bool there = false;
    while (f && fgets(line, sizeof line, f))
    {
        snprintf(key, sizeof key, there ? "\t%04x" : "%04x", there ? device : vendor);
        if (there && line[0] != '\t' && line[0] != '#')
            break;
        if (strncmp(line, key, strlen(key)))
            continue;
        if (there)
        {
            snprintf(out, n, "%s", line + strlen(key) + strspn(line + strlen(key), " "));
            out[strcspn(out, "\n")] = 0;
            break;
        }
        there = true;
    }
    if (f)
        fclose(f);
}

static void graphics_cards(lines *l)
{
    for (int i = 0; i < 16; i++)
    {
        char path[96], text[128], name[160], driver[64] = "?", target[256];
        unsigned vendor, device;
        snprintf(path, sizeof path, "/sys/class/drm/card%d/device/vendor", i);
        line_of(path, text, sizeof text);
        if (sscanf(text, "%x", &vendor) != 1)
            continue;
        snprintf(path, sizeof path, "/sys/class/drm/card%d/device/device", i);
        line_of(path, text, sizeof text);
        if (sscanf(text, "%x", &device) != 1)
            continue;
        pci_name(vendor, device, name, sizeof name);
        snprintf(path, sizeof path, "/sys/class/drm/card%d/device/driver", i);
        ssize_t k = readlink(path, target, sizeof target - 1);
        if (k > 0)
        {
            target[k] = 0;
            snprintf(driver, sizeof driver, "%.60s", strrchr(target, '/') ? strrchr(target, '/') + 1 : target);
        }
        snprintf(path, sizeof path, "/sys/class/drm/card%d/device/mem_info_vram_total", i);
        line_of(path, text, sizeof text);
        say(l, "Graphics: %s %s [%04x:%04x], kernel driver %s",
            vendor == 0x10de ? "NVIDIA" : vendor == 0x1002 ? "AMD"
                                      : vendor == 0x8086   ? "Intel"
                                                           : "maker unknown",
            name, vendor, device, driver);
        if (*text)
            say(l, ", %.1f GB", strtod(text, NULL) / 1073741824.);
        if (vendor == 0x10de)
        {
            text_in("/proc/driver/nvidia/version", "Kernel Module", text, sizeof text);
            say(l, ", version %.40s", *text ? text : "unknown");
        }
        say(l, "\n");
        /* its monitors */
        snprintf(path, sizeof path, "/sys/class/drm/card%d", i);
        DIR *d = opendir(path);
        for (struct dirent *e; d && (e = readdir(d));)
        {
            char at[400], mode[32];
            if (strncmp(e->d_name, "card", 4))
                continue;
            snprintf(at, sizeof at, "%s/%s/status", path, e->d_name);
            line_of(at, text, sizeof text);
            if (strcmp(text, "connected"))
                continue;
            snprintf(at, sizeof at, "%s/%s/modes", path, e->d_name);
            line_of(at, mode, sizeof mode);
            const char *plug = strchr(e->d_name, '-');
            say(l, "Monitor: %s on card %d, up to %s\n", plug ? plug + 1 : e->d_name, i, *mode ? mode : "?");
        }
        if (d)
            closedir(d);
    }
}

static const char *env(const char *name)
{
    const char *v = getenv(name);
    return v && *v ? v : "?";
}

void cb_computer(char *out, size_t n)
{
    char a[160], b[160], c[160], path[96];
    lines l = { out, n, 0 };
    struct utsname u = { 0 };
    out[0] = 0;
    uname(&u);
    text_in("/etc/os-release", "PRETTY_NAME=", a, sizeof a);
    a[strcspn(a, "\"") ? strcspn(a, "\"") : strlen(a)] = 0;
    say(&l, "System: %s, %s %s, %s\n", *a == '"' ? strtok(a, "\"") : a, u.sysname, u.release, u.machine);
    say(&l, "Desktop: %s %s, %s", env("XDG_CURRENT_DESKTOP"), getenv("KDE_SESSION_VERSION") ? getenv("KDE_SESSION_VERSION") : "",
        env("XDG_SESSION_TYPE"));
#ifdef __GLIBC__
    say(&l, "; glibc %s", gnu_get_libc_version());
#endif
    say(&l, "\n");

    text_in("/proc/cpuinfo", "model name", a, sizeof a);
    text_in("/proc/cpuinfo", "cpu cores", b, sizeof b);
    say(&l, "Processor: %s, %s cores, %ld threads", *a ? a : u.machine, *b ? b : "?", sysconf(_SC_NPROCESSORS_ONLN));
    char seen[512] = "";
    for (int cpu = 0; cpu < 1024; cpu++)
    { /* its L3 caches; two of them may differ */
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cache/index3/shared_cpu_list", cpu);
        line_of(path, a, sizeof a);
        if (!*a)
            break;
        if (strtol(a, NULL, 10) != cpu)
            continue;
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cache/index3/size", cpu);
        line_of(path, b, sizeof b);
        size_t k = strlen(seen);
        snprintf(seen + k, sizeof seen - k, "%s%ld MB for %.60s", k ? ", " : "", strtol(b, NULL, 10) >> 10, a);
    }
    line_of("/sys/devices/system/cpu/cpu0/cpufreq/scaling_driver", a, sizeof a);
    line_of("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor", b, sizeof b);
    say(&l, "%s%s%s%s%s%s\n", *seen ? "; L3 cache " : "", seen, *a ? "; " : "", a, *b ? " " : "", b);

    cb_load m;
    cb_load_now(&m);
    say(&l, "Memory: %.1f GB, %.1f GB free; swap %.1f GB, %.1f GB free\n", (double)m.total / 1e9, (double)m.free / 1e9,
        (double)m.swap_total / 1e9, (double)m.swap_free / 1e9);
    line_of("/sys/class/dmi/id/board_vendor", a, sizeof a);
    line_of("/sys/class/dmi/id/board_name", b, sizeof b);
    line_of("/sys/class/dmi/id/bios_version", c, sizeof c);
    if (*a || *b)
        say(&l, "Mainboard: %s %s, BIOS %s%s\n", a, b, c, cb_exists("/sys/class/power_supply/BAT0") || cb_exists("/sys/class/power_supply/BAT1") ? "; it has a battery" : "");
    graphics_cards(&l);
}

void cb_system_trouble(char *out, size_t n)
{
    int64_t killed = number_in("/proc/vmstat", "oom_kill");
    out[0] = 0;
    if (killed)
        snprintf(out, n, "Linux ended %lld program(s) since the computer was started, as memory ran out\n", (long long)killed);
}
