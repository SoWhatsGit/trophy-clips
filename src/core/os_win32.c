/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/os.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <avrt.h>
#include <errno.h>
#include <malloc.h>
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The manifest makes UTF-8 the code page, so the A functions take UTF-8. */

int64_t cb_now_ns(void)
{
    static LARGE_INTEGER freq;
    LARGE_INTEGER t;
    if (!freq.QuadPart)
        QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t);
    /* in two steps, as ticks * 1e9 overflows */
    return t.QuadPart / freq.QuadPart * CB_NS + t.QuadPart % freq.QuadPart * CB_NS / freq.QuadPart;
}

_Static_assert(sizeof(cb_mutex) == sizeof(SRWLOCK), "cb_mutex");
_Static_assert(sizeof(cb_cond) == sizeof(CONDITION_VARIABLE), "cb_cond");

void cb_mutex_init(cb_mutex *m)
{
    InitializeSRWLock((SRWLOCK *)m);
}
void cb_mutex_destroy(cb_mutex *m)
{
}
void cb_lock(cb_mutex *m)
{
    AcquireSRWLockExclusive((SRWLOCK *)m);
}
void cb_unlock(cb_mutex *m)
{
    ReleaseSRWLockExclusive((SRWLOCK *)m);
}
void cb_cond_init(cb_cond *c)
{
    InitializeConditionVariable((CONDITION_VARIABLE *)c);
}
void cb_cond_destroy(cb_cond *c)
{
}
void cb_signal(cb_cond *c)
{
    WakeConditionVariable((CONDITION_VARIABLE *)c);
}

void cb_wait_until(cb_cond *c, cb_mutex *m, int64_t deadline)
{
    int64_t left = deadline - cb_now_ns();
    if (left <= 0)
        return;
    int64_t ms = left / 1000000 + 1;
    SleepConditionVariableSRW((CONDITION_VARIABLE *)c, (SRWLOCK *)m,
                              ms > 60000 ? 60000 : (DWORD)ms, 0);
}

typedef struct
{
    void *(*fn)(void *);
    void *arg;
} start;

static unsigned __stdcall run(void *p)
{
    start s = *(start *)p;
    free(p);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL); /* see new_thread */
    s.fn(s.arg);
    return 0;
}

int cb_thread_start(cb_thread *t, void *(*fn)(void *), void *arg, const char *name)
{
    start *s = malloc(sizeof *s);
    if (!s)
        return -ENOMEM;
    *s = (start){ fn, arg };
    *t = (HANDLE)_beginthreadex(NULL, 0, run, s, 0, NULL);
    if (!*t)
    {
        free(s);
        return -EAGAIN;
    }
    return 0;
}

void cb_thread_join(cb_thread t)
{
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
}

/* Windows threads do not inherit priorities, and encoders start their own. So
 * the process as a whole steps back, and the few urgent threads step up. */
void cb_process_recorder(void)
{
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    /* Windows 11 slows down programs without a visible window. */
    PROCESS_POWER_THROTTLING_STATE p = {
        .Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION,
        .ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED,
    };
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &p, sizeof p);
}

void cb_thread_urgent(void)
{
    DWORD task = 0;
    if (!AvSetMmThreadCharacteristicsA("Capture", &task))
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
}

/* The processors that share the smallest of several L3 caches; the last of equals. */
static GROUP_AFFINITY spare, mine; /* mine: where the background thread works */
static int background_threads;

static void find_spare_part(void)
{
    static bool looked;
    DWORD size = 0;
    int parts = 0;
    DWORD best = 0;
    GROUP_AFFINITY part = { 0 };
    if (looked)
        return;
    looked = true;
    GetLogicalProcessorInformationEx(RelationCache, NULL, &size);
    char *all = size ? malloc(size) : NULL;
    if (all && GetLogicalProcessorInformationEx(RelationCache, (void *)all, &size))
        for (DWORD at = 0; at < size;)
        {
            SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *x = (void *)(all + at);
            at += x->Size;
            if (x->Cache.Level != 3)
                continue;
            if (!parts++ || x->Cache.CacheSize <= best)
            {
                best = x->Cache.CacheSize;
                part = x->Cache.GroupMask;
            }
        }
    free(all);
    if (parts > 1 && __builtin_popcountll(part.Mask) >= 4)
        spare = part;
}

/* The last cores, whole ones, until there are n threads. Where some cores are small, the
 * last are. */
static GROUP_AFFINITY last_cores(int n)
{
    GROUP_AFFINITY part = { 0 };
    DWORD size = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, NULL, &size);
    char *all = size ? malloc(size) : NULL;
    if (all && GetLogicalProcessorInformationEx(RelationProcessorCore, (void *)all, &size))
    {
        /* They come in order: keep only as many of the latest as are needed. */
        GROUP_AFFINITY core[64];
        int cores = 0;
        for (DWORD at = 0; at < size;)
        {
            SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *x = (void *)(all + at);
            at += x->Size;
            core[cores++ % 64] = x->Processor.GroupMask[0];
        }
        for (int i = cores - 1; i >= 0 && i > cores - 64 && __builtin_popcountll(part.Mask) < n; i--)
        {
            if (part.Mask && core[i % 64].Group != part.Group)
                break;
            part.Group = core[i % 64].Group;
            part.Mask |= core[i % 64].Mask;
        }
    }
    free(all);
    return part;
}

static void step_back(HANDLE thread)
{
    SetThreadPriority(thread, THREAD_PRIORITY_LOWEST);
    /* Not a CPU set: the system may ignore those while it saves power there. */
    if (mine.Mask)
        SetThreadGroupAffinity(thread, &mine, NULL);
}

void cb_thread_background(bool hurry)
{
    static GROUP_AFFINITY all;
    int n = (int)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS), many = n / 4 < 2 ? 2 : n / 4 > 8 ? 8
                                                                                                 : n / 4;
    if (!all.Mask)
        GetThreadGroupAffinity(GetCurrentThread(), &all);
    find_spare_part();
    mine = spare.Mask ? spare : hurry ? all
                                      : last_cores(n > 4 && n < 16 ? 2 : n < 16 ? 1
                                                                                : n / 8);
    int there = __builtin_popcountll(mine.Mask);
    background_threads = !spare.Mask && !hurry && there ? there : there && there < many ? there
                                                                                        : many;
    step_back(GetCurrentThread());
}

int cb_background_threads(void)
{
    return background_threads;
}

static volatile LONG background_workers, n_workers;
static volatile DWORD worker[256];

void cb_background_workers(bool on)
{
    if (on)
        InterlockedExchange(&n_workers, 0);
    InterlockedExchange(&background_workers, on);
}

void cb_background_settle(void)
{
    LONG n = n_workers < 256 ? n_workers : 256;
    for (LONG i = 0; i < n; i++)
    {
        HANDLE t = OpenThread(THREAD_SET_INFORMATION | THREAD_QUERY_INFORMATION, FALSE, worker[i]);
        if (!t)
            continue;
        if (GetProcessIdOfThread(t) == GetCurrentProcessId()) /* numbers are used again */
            step_back(t);
        CloseHandle(t);
    }
}

/* Windows calls this in every thread that starts, before anything else. */
static void NTAPI new_thread(void *module, DWORD why, void *reserved)
{
    if (why != DLL_THREAD_ATTACH || !background_workers)
        return;
    LONG i = InterlockedIncrement(&n_workers) - 1;
    if (i < 256)
        worker[i] = GetCurrentThreadId();
    step_back(GetCurrentThread());
}
__attribute__((section(".CRT$XLE"), used)) static const PIMAGE_TLS_CALLBACK new_thread_entry = new_thread;
/* Without this the program gets no list of such functions. */
extern const IMAGE_TLS_DIRECTORY _tls_used;
__attribute__((used)) static const IMAGE_TLS_DIRECTORY *const thread_list = &_tls_used;

void cb_sleep_ms(int ms)
{
    Sleep((DWORD)ms);
}
void cb_trim_memory(void)
{
    _heapmin();
}

static int last_error(void)
{
    switch (GetLastError())
    {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_DRIVE: return -ENOENT;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION: return -EACCES;
    case ERROR_DISK_FULL: return -ENOSPC;
    default: return -EIO;
    }
}

bool cb_exists(const char *path)
{
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}

int cb_mkdir_p(const char *path)
{
    char buf[1024];
    if (snprintf(buf, sizeof buf, "%s", path) >= (int)sizeof buf)
        return -ENAMETOOLONG;
    for (char *p = buf + 1;; p++)
    {
        if (*p && *p != '/' && *p != '\\')
            continue;
        char c = *p;
        *p = 0;
        /* "C:" and "\\\\server" are no directories one could create */
        if (!CreateDirectoryA(buf, NULL) && !c && !cb_exists(buf))
            return last_error();
        if (!c)
            return 0;
        *p = c;
    }
}

bool cb_dir_writable(const char *path)
{
    /* Attributes and permissions do not tell reliably; trying does. */
    char probe[1100];
    snprintf(probe, sizeof probe, "%s/.trophy-clips-%lu", path, GetCurrentProcessId());
    HANDLE h = CreateFileA(probe, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    CloseHandle(h);
    return true;
}

int cb_replace_file(const char *from, const char *to)
{
    return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING) ? 0 : last_error();
}

int64_t cb_file_size(const char *path)
{
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &d))
        return -1;
    return (int64_t)d.nFileSizeHigh << 32 | d.nFileSizeLow;
}

static const char *env(const char *name, const char *fallback)
{
    const char *v = getenv(name);
    return v && *v ? v : fallback;
}

/* TROPHY_HOME moves everything, for tests and portable use. */
void cb_config_dir(char *out, size_t n)
{
    const char *h = getenv("TROPHY_HOME");
    if (h && *h)
        snprintf(out, n, "%s", h);
    else
        snprintf(out, n, "%s/trophy-clips", env("APPDATA", "."));
}

void cb_state_dir(char *out, size_t n)
{
    const char *h = getenv("TROPHY_HOME");
    if (h && *h)
        snprintf(out, n, "%s", h);
    else
        snprintf(out, n, "%s/trophy-clips", env("LOCALAPPDATA", "."));
}

void cb_default_clip_dir(char *out, size_t n)
{
    snprintf(out, n, "%s\\Videos\\Clips", env("USERPROFILE", "."));
}

void cb_ipc_path(char *out, size_t n)
{
    char user[128] = "user";
    DWORD len = sizeof user;
    const char *o = getenv("TROPHY_SOCKET");
    GetUserNameA(user, &len);
    snprintf(out, n, "\\\\.\\pipe\\%s-%s", o && *o ? o : "trophy-clips", user);
}

static HANDLE quit_event, save_event;

static BOOL WINAPI on_console(DWORD type)
{
    SetEvent(quit_event);
    if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT)
        Sleep(4000); /* we are ended as soon as this returns */
    return TRUE;
}

int cb_events_init(void)
{
    quit_event = CreateEventA(NULL, TRUE, FALSE, NULL);
    save_event = CreateEventA(NULL, FALSE, FALSE, NULL);
    SetConsoleCtrlHandler(on_console, TRUE);
    return quit_event && save_event ? 0 : -EIO;
}

void cb_events_save(void)
{
    SetEvent(save_event);
}

int cb_events_wait(intptr_t listen, int timeout_ms)
{
    HANDLE h[] = { quit_event, save_event, (HANDLE)listen };
    switch (WaitForMultipleObjects(listen > 0 ? 3 : 2, h, FALSE, (DWORD)timeout_ms))
    {
    case WAIT_OBJECT_0: return CB_EV_QUIT;
    case WAIT_OBJECT_0 + 1: return CB_EV_SAVE;
    case WAIT_OBJECT_0 + 2: return CB_EV_CLIENT;
    default: return 0;
    }
}
