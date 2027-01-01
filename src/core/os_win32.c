/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/os.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <avrt.h>
#include <errno.h>
#include <malloc.h>
#include <process.h>
#include <psapi.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <winevt.h>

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
 * last are, and there are more of them, see cb_saving_threads. */
static GROUP_AFFINITY last_cores(int threads)
{
    GROUP_AFFINITY part = { 0 };
    DWORD size = 0;
    int large = 0, small = 0, n = cb_saving_threads(threads, 0);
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
            large = x->Processor.EfficiencyClass > large ? x->Processor.EfficiencyClass : large;
        }
        for (DWORD at = 0; at < size;)
        {
            SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *x = (void *)(all + at);
            at += x->Size;
            if (x->Processor.EfficiencyClass < large)
                small += __builtin_popcountll(x->Processor.GroupMask[0].Mask);
        }
        n = cb_saving_threads(threads, small);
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
                                      : last_cores(n);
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
void *cb_pages_new(size_t n)
{
    return VirtualAlloc(NULL, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
}
void cb_pages_free(void *p, size_t n)
{
    VirtualFree(p, 0, MEM_RELEASE);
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

int cb_mkdir_hidden(const char *path)
{
    if (CreateDirectoryA(path, NULL))
        SetFileAttributesA(path, FILE_ATTRIBUTE_HIDDEN);
    else if (!cb_exists(path))
        return last_error();
    return 0;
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

void cb_cache_dir(char *out, size_t n)
{
    cb_state_dir(out, n);
}

void cb_default_clip_dir(char *out, size_t n)
{
    snprintf(out, n, "%s\\Videos\\Clips", env("USERPROFILE", "."));
}

void cb_ipc_path(char *out, size_t n, bool finisher)
{
    char user[128] = "user";
    DWORD len = sizeof user;
    const char *o = getenv("TROPHY_SOCKET");
    GetUserNameA(user, &len);
    snprintf(out, n, "\\\\.\\pipe\\%s%s-%s", o && *o ? o : "trophy-clips", finisher ? "-finish" : "", user);
}

static HANDLE quit_event, save_event, leave_event;

static BOOL WINAPI on_console(DWORD type)
{
    const bool leave = type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT;
    SetEvent(leave ? leave_event : quit_event);
    if (leave)
        Sleep(4000); /* we are ended as soon as this returns */
    return TRUE;
}

/* A program with user32 in it hears nothing on the console of a shutdown, only its windows do. */
static LRESULT CALLBACK on_window(HWND w, UINT m, WPARAM a, LPARAM b)
{
    if (m == WM_ENDSESSION && a)
        on_console(CTRL_SHUTDOWN_EVENT);
    return DefWindowProcA(w, m, a, b);
}

static void *session(void *arg)
{
    WNDCLASSA c = { .lpfnWndProc = on_window, .hInstance = GetModuleHandleA(NULL), .lpszClassName = "TrophyRecorder" };
    MSG m;
    RegisterClassA(&c);
    /* Never shown. One for messages only would not be told either. */
    if (CreateWindowExA(WS_EX_TOOLWINDOW, c.lpszClassName, "Trophy", WS_POPUP, 0, 0, 0, 0, NULL, NULL, c.hInstance, NULL))
        while (GetMessageA(&m, NULL, 0, 0) > 0)
            DispatchMessageA(&m);
    return arg;
}

int cb_events_init(void)
{
    cb_thread t;
    cb_thread_start(&t, session, NULL, "session");
    quit_event = CreateEventA(NULL, FALSE, FALSE, NULL);
    leave_event = CreateEventA(NULL, FALSE, FALSE, NULL);
    save_event = CreateEventA(NULL, FALSE, FALSE, NULL);
    SetConsoleCtrlHandler(on_console, TRUE);
    return quit_event && save_event && leave_event ? 0 : -EIO;
}

void cb_events_save(void)
{
    SetEvent(save_event);
}

int cb_events_wait(intptr_t listen, int timeout_ms)
{
    HANDLE h[] = { leave_event, quit_event, save_event, (HANDLE)listen };
    switch (WaitForMultipleObjects(listen > 0 ? 4 : 3, h, FALSE, (DWORD)timeout_ms))
    {
    case WAIT_OBJECT_0: return CB_EV_QUIT | CB_EV_LEAVE;
    case WAIT_OBJECT_0 + 1: return CB_EV_QUIT;
    case WAIT_OBJECT_0 + 2: return CB_EV_SAVE;
    case WAIT_OBJECT_0 + 3: return CB_EV_CLIENT;
    default: return 0;
    }
}

/* ---- for the diary ---- */

static int gone_wrong(void)
{
    DWORD e = GetLastError();
    return e == ERROR_DISK_FULL || e == ERROR_HANDLE_DISK_FULL ? -ENOSPC : -EIO;
}

intptr_t cb_turn_file(const char *path)
{
    HANDLE h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_HIDDEN, NULL);
    return h != INVALID_HANDLE_VALUE                 ? (intptr_t)h
         : GetLastError() == ERROR_SHARING_VIOLATION ? -2
                                                     : -1;
}

intptr_t cb_big_open(const char *path, bool create)
{
    HANDLE h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, create ? CREATE_NEW : OPEN_EXISTING,
                           FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    return h == INVALID_HANDLE_VALUE ? -1 : (intptr_t)h;
}
int cb_big_write(intptr_t f, const char *data, size_t n)
{
    while (n)
    {
        DWORD k = 0;
        if (!WriteFile((HANDLE)f, data, (DWORD)(n < 1 << 30 ? n : 1 << 30), &k, NULL) || !k)
            return gone_wrong();
        data += k;
        n -= k;
    }
    return 0;
}
int cb_big_settle(intptr_t f)
{
    return FlushFileBuffers((HANDLE)f) ? 0 : gone_wrong();
}
int cb_big_seek(intptr_t f, int64_t to)
{
    return SetFilePointerEx((HANDLE)f, (LARGE_INTEGER){ .QuadPart = to }, NULL, FILE_BEGIN) ? 0 : gone_wrong();
}
int cb_big_write_at(intptr_t f, int64_t at, const char *data, size_t n)
{
    DWORD k = 0;
    OVERLAPPED o = { .Offset = (DWORD)at, .OffsetHigh = (DWORD)(at >> 32) };
    return WriteFile((HANDLE)f, data, (DWORD)n, &k, &o) && k == n ? 0 : gone_wrong();
}
int64_t cb_big_read(intptr_t f, char *data, size_t n)
{
    DWORD k = 0;
    return ReadFile((HANDLE)f, data, (DWORD)(n < 1 << 30 ? n : 1 << 30), &k, NULL) ? (int64_t)k : gone_wrong();
}
void cb_big_close(intptr_t f)
{
    CloseHandle((HANDLE)f);
}

intptr_t cb_append_open(const char *path)
{
    /* With this right alone, Windows adds at the end whoever else writes. */
    HANDLE h = CreateFileA(path, FILE_APPEND_DATA | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    return h == INVALID_HANDLE_VALUE ? -1 : (intptr_t)h;
}
void cb_append(intptr_t f, const char *text, size_t n)
{
    DWORD done;
    WriteFile((HANDLE)f, text, (DWORD)n, &done, NULL);
}
void cb_append_sync(intptr_t f)
{
    /* The right to append is enough for this. */
    FlushFileBuffers((HANDLE)f);
}
void cb_append_close(intptr_t f)
{
    CloseHandle((HANDLE)f);
}

static volatile intptr_t crash_file = -1;
static char crash_who[16];
static volatile intptr_t mark_file = -1;
static volatile int64_t mark_at;
static volatile char mark;

static void leave_mark(void)
{
    const intptr_t f = mark_file;
    mark_file = -1;
    if (f == -1)
        return;
    cb_big_write_at(f, mark_at, (const char *)&mark, 1);
    FlushFileBuffers((HANDLE)f);
}

void cb_crash_mark(intptr_t f, int64_t at, char value)
{
    mark_file = -1;
    mark_at = at;
    mark = value;
    mark_file = f;
}

/* "avcodec-63.dll+0x1234", which can be looked up in the same build. */
static int place(char *out, size_t n, uintptr_t at)
{
    HMODULE m = NULL;
    char path[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)at, &m))
        GetModuleFileNameA(m, path, sizeof path);
    const char *name = strrchr(path, '\\');
    return snprintf(out, n, "%s+0x%llx", name ? name + 1 : path, (unsigned long long)(at - (uintptr_t)m));
}

static void crash_line(const char *what, uintptr_t at)
{
    char when[32], line[400], where[300] = "";
    int ms = cb_stamp(when, sizeof when);
    if (at)
        place(where, sizeof where, at);
    int n = snprintf(line, sizeof line, "%s.%03d %s: error: crashed: %s %s\n", when, ms, crash_who, what, where);
    cb_append(crash_file, line, (size_t)(n < (int)sizeof line ? n : (int)sizeof line - 1));
}

static LONG WINAPI crashed(EXCEPTION_POINTERS *x)
{
    char what[64];
    leave_mark();
    if (crash_file < 0)
        return EXCEPTION_CONTINUE_SEARCH;
    snprintf(what, sizeof what, "error 0x%08lx in", x->ExceptionRecord->ExceptionCode);
    crash_line(what, (uintptr_t)x->ExceptionRecord->ExceptionAddress);
#ifdef __x86_64__
    CONTEXT c = *x->ContextRecord;
    for (int i = 0; i < 30 && c.Rip; i++)
    {
        char line[320] = "    ";
        int n = 4 + place(line + 4, sizeof line - 5, c.Rip);
        line[n++] = '\n';
        cb_append(crash_file, line, (size_t)n);
        DWORD64 base, frame;
        void *data;
        RUNTIME_FUNCTION *f = RtlLookupFunctionEntry(c.Rip, &base, NULL);
        if (f)
        {
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, f, &c, &data, &frame, NULL);
        }
        else if (!i)
        { /* a jump to nowhere: who came from there is on the stack */
            c.Rip = *(DWORD64 *)c.Rsp;
            c.Rsp += 8;
        }
        else
        {
            break;
        }
    }
#endif
    cb_append_sync(crash_file);
    crash_file = -1;
    return EXCEPTION_CONTINUE_SEARCH;
}

static void gave_up(int sig)
{
    leave_mark();
    if (crash_file >= 0)
        crash_line("gave up (abort)", 0);
    crash_file = -1;
}

void cb_crash_log(intptr_t f, const char *who)
{
    static bool done;
    snprintf(crash_who, sizeof crash_who, "%s", who);
    crash_file = f;
    if (done || f < 0)
        return;
    done = true;
    SetUnhandledExceptionFilter(crashed);
    signal(SIGABRT, gave_up);
}

intptr_t cb_watch(int64_t pid)
{
    HANDLE h = pid > 0 ? OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid) : NULL;
    return h ? (intptr_t)h : -1;
}

bool cb_ended_by_force(intptr_t w)
{
    DWORD code;
    if (w == -1 || WaitForSingleObject((HANDLE)w, 300) != WAIT_OBJECT_0 || !GetExitCodeProcess((HANDLE)w, &code))
        return false;
    /* Whoever ends a program chooses its code: 1 for the Task Manager and `taskkill /F`, -1 for PowerShell. A crash has the number
     * of the error, abort() 3, and a recorder that could not go on 4 (`cmd_run`). */
    return code == 1 || code == (DWORD)-1;
}

void cb_watch_close(intptr_t w)
{
    if (w != -1)
        CloseHandle((HANDLE)w);
}

static int64_t at_least_0(int64_t v)
{
    return v > 0 ? v : 0;
}

static double ticks(FILETIME t)
{
    return (double)((uint64_t)t.dwHighDateTime << 32 | t.dwLowDateTime) / 1e7;
}

void cb_load_now(cb_load *l)
{
    MEMORYSTATUSEX m = { .dwLength = sizeof m };
    PROCESS_MEMORY_COUNTERS_EX p = { .cb = sizeof p };
    FILETIME a, b, k, u, idle;
    *l = (cb_load){ 0 };
    if (GlobalMemoryStatusEx(&m))
    {
        l->total = (int64_t)m.ullTotalPhys;
        l->free = (int64_t)m.ullAvailPhys;
        /* These two count the memory itself too. */
        l->swap_total = at_least_0((int64_t)(m.ullTotalPageFile - m.ullTotalPhys));
        l->swap_free = at_least_0((int64_t)m.ullAvailPageFile - l->free);
        l->swap_free = l->swap_free < l->swap_total ? l->swap_free : l->swap_total;
    }
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&p, sizeof p))
    {
        l->mine = (int64_t)p.WorkingSetSize;
        l->mine_swapped = at_least_0((int64_t)p.PrivateUsage - l->mine);
    }
    if (GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u))
        l->cpu_mine = ticks(k) + ticks(u);
    if (GetSystemTimes(&idle, &k, &u))
    {
        l->cpu_all = ticks(k) + ticks(u); /* the kernel's has the idle time in it */
        l->cpu_busy = l->cpu_all - ticks(idle);
    }
}

int64_t cb_disk_free(const char *path)
{
    ULARGE_INTEGER n;
    return GetDiskFreeSpaceExA(path, &n, NULL, NULL) ? (int64_t)n.QuadPart : -1;
}

bool cb_dir_in_memory(const char *path)
{
    return false;
}

void cb_boot_stamp(char *out, size_t n)
{
    time_t at = time(NULL) - (time_t)(GetTickCount64() / 1000);
    struct tm t;
    localtime_s(&t, &at);
    strftime(out, n, "%Y-%m-%d %H:%M:%S", &t);
}

typedef struct
{
    char *out;
    size_t n, len;
} lines;

static void __attribute__((format(gnu_printf, 2, 3))) say(lines *l, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(l->out + l->len, l->n - l->len, fmt, ap);
    va_end(ap);
    if (k > 0)
        l->len = l->len + (size_t)k < l->n ? l->len + (size_t)k : l->n - 1;
}

/* From the machine's part of the registry: a text, or "?". */
static const char *registry(const char *key, const char *name, char *out, DWORD n)
{
    if (RegGetValueA(HKEY_LOCAL_MACHINE, key, name, RRF_RT_REG_SZ, NULL, out, &n))
        strcpy(out, "?");
    return out;
}

static int64_t registry_number(const char *key, const char *name)
{
    union
    {
        DWORD small;
        int64_t large;
    } v = { .large = 0 };
    DWORD n = sizeof v, type = 0;
    if (RegGetValueA(HKEY_LOCAL_MACHINE, key, name, RRF_RT_ANY, &type, &v, &n))
        return -1;
    return n == 4 ? (int64_t)v.small : v.large;
}

bool cb_has_nvidia(void)
{
    for (int i = 0; i < 16; i++)
    {
        char key[128], name[128];
        snprintf(key, sizeof key, "SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}\\%04d", i);
        if (!strncasecmp(registry(key, "DriverDesc", name, sizeof name), "NVIDIA", 6))
            return true;
    }
    return false;
}

static void graphics_cards(lines *l)
{
    for (int i = 0; i < 16; i++)
    {
        char key[128], name[128], version[64], date[64];
        snprintf(key, sizeof key, "SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}\\%04d", i);
        if (!strcmp(registry(key, "DriverDesc", name, sizeof name), "?"))
            continue;
        int64_t memory = registry_number(key, "HardwareInformation.qwMemorySize");
        say(l, "Graphics: %s, driver %s of %s", name, registry(key, "DriverVersion", version, sizeof version),
            registry(key, "DriverDate", date, sizeof date));
        if (memory > 0)
            say(l, ", %.1f GB", (double)memory / 1073741824.);
        say(l, "\n");
    }
    DISPLAY_DEVICEA d = { .cb = sizeof d };
    for (DWORD i = 0; EnumDisplayDevicesA(NULL, i, &d, 0); i++)
    {
        DEVMODEA m = { .dmSize = sizeof m };
        if (!(d.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) || !EnumDisplaySettingsA(d.DeviceName, ENUM_CURRENT_SETTINGS, &m))
            continue;
        say(l, "Monitor: %lux%lu at %lu Hz on %s%s\n", m.dmPelsWidth, m.dmPelsHeight, m.dmDisplayFrequency, d.DeviceString,
            d.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE ? ", the primary one" : "");
    }
}

/* Whole cores, and the L3 caches. */
static void processor_parts(lines *l)
{
    DWORD size = 0;
    int cores = 0, small = 0;
    GetLogicalProcessorInformationEx(RelationAll, NULL, &size);
    char *all = size ? malloc(size) : NULL, caches[256] = "";
    if (all && GetLogicalProcessorInformationEx(RelationAll, (void *)all, &size))
        for (DWORD at = 0; at < size;)
        {
            SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *x = (void *)(all + at);
            at += x->Size;
            size_t k = strlen(caches);
            if (x->Relationship == RelationProcessorCore)
            {
                cores++;
                small += !x->Processor.EfficiencyClass;
            }
            else if (x->Relationship == RelationCache && x->Cache.Level == 3)
                snprintf(caches + k, sizeof caches - k, "%s%lu MB for %d", k ? ", " : "", x->Cache.CacheSize >> 20,
                         __builtin_popcountll(x->Cache.GroupMask.Mask));
        }
    free(all);
    say(l, ", %d cores", cores);
    if (small && small < cores)
        say(l, " (%d of them small)", small);
    say(l, ", %lu threads; L3 cache %s\n", GetActiveProcessorCount(ALL_PROCESSOR_GROUPS), *caches ? caches : "?");
}

void cb_computer(char *out, size_t n)
{
    static const char version[] = "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", bios[] = "HARDWARE\\DESCRIPTION\\System\\BIOS";
    char a[160], b[160], c[160], d[160];
    lines l = { out, n, 0 };
    SYSTEM_INFO s;
    SYSTEM_POWER_STATUS power;
    out[0] = 0;
    GetNativeSystemInfo(&s);
    int64_t patch = registry_number(version, "UBR");
    registry(version, "CurrentBuildNumber", b, sizeof b);
    /* Windows 11 calls itself 10 in there. */
    say(&l, "System: %s%s %s, build %s.%lld, %s\n", registry(version, "ProductName", a, sizeof a), atoi(b) >= 22000 ? " (it is 11)" : "",
        registry(version, "DisplayVersion", c, sizeof c), b, (long long)patch,
        s.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ? "x86_64" : s.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64 ? "arm64, which runs Trophy translated"
                                                                                                                                       : "another architecture");
    say(&l, "Processor: %s", registry("HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString", a, sizeof a));
    processor_parts(&l);
    cb_load m;
    cb_load_now(&m);
    say(&l, "Memory: %.1f GB, %.1f GB free; page file %.1f GB, %.1f GB free\n", (double)m.total / 1e9, (double)m.free / 1e9,
        (double)m.swap_total / 1e9, (double)m.swap_free / 1e9);
    bool battery = GetSystemPowerStatus(&power) && !(power.BatteryFlag & 128) && power.BatteryFlag != 255;
    say(&l, "Mainboard: %s %s (%s), BIOS %s%s\n", registry(bios, "BaseBoardManufacturer", a, sizeof a), registry(bios, "BaseBoardProduct", b, sizeof b),
        registry(bios, "SystemProductName", c, sizeof c), registry(bios, "BIOSVersion", d, sizeof d),
        !battery ? "" : power.ACLineStatus ? "; it has a battery, but is plugged in"
                                           : "; it runs on its battery");
    graphics_cards(&l);
    int64_t hags = registry_number("SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers", "HwSchMode");
    say(&l, "Hardware-accelerated GPU scheduling: %s\n", hags == 2 ? "on" : hags == 1 ? "off"
                                                                                      : "not set");
}

/* What stands between two texts in an event, or empty. */
static void between(const char *xml, const char *from, const char *to, char *out, size_t n)
{
    const char *a = strstr(xml, from), *b = a ? strstr(a + strlen(from), to) : NULL;
    out[0] = 0;
    if (b)
        snprintf(out, n, "%.*s", (int)(b - a - (ptrdiff_t)strlen(from)), a + strlen(from));
}

/* Two weeks of the system's log, which everybody may read. */
void cb_system_trouble(char *out, size_t n)
{
    static const wchar_t what[] =
        L"*[System[((Provider[@Name='Microsoft-Windows-WER-SystemErrorReporting'] and EventID=1001) or "
        L"(Provider[@Name='Microsoft-Windows-Kernel-Power'] and EventID=41) or "
        L"(Provider[@Name='Microsoft-Windows-Resource-Exhaustion-Detector'] and EventID=2004) or "
        L"(Provider[@Name='Display'] and EventID=4101)) and "
        L"TimeCreated[timediff(@SystemTime) <= 1209600000]]]";
    size_t len = 0;
    out[0] = 0;
    EVT_HANDLE q = EvtQuery(NULL, L"System", what, EvtQueryChannelPath | EvtQueryReverseDirection), e;
    wchar_t *wide = malloc(65536 * sizeof *wide);
    char *xml = malloc(65536 * 3);
    DWORD got, used, props;
    for (int i = 0; q && wide && xml && i < 15 && EvtNext(q, 1, &e, 1000, 0, &got) && got; i++)
    {
        char at[40], id[16], code[80];
        bool ok = EvtRender(NULL, e, EvtRenderEventXml, 65536 * sizeof *wide, wide, &used, &props) &&
                  WideCharToMultiByte(CP_UTF8, 0, wide, -1, xml, 65536 * 3, NULL, NULL);
        EvtClose(e);
        if (!ok)
            continue;
        between(xml, "SystemTime='", ".", at, sizeof at);
        const char *number = strstr(xml, "<EventID");
        between(number ? number : "", ">", "<", id, sizeof id);
        SYSTEMTIME utc = { 0 }, t;
        if (sscanf(at, "%hu-%hu-%huT%hu:%hu:%hu", &utc.wYear, &utc.wMonth, &utc.wDay, &utc.wHour, &utc.wMinute, &utc.wSecond) == 6 &&
            SystemTimeToTzSpecificLocalTime(NULL, &utc, &t))
            snprintf(at, sizeof at, "%04u-%02u-%02u %02u:%02u:%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        const char *text = "the graphics driver stopped responding and was started again";
        code[0] = 0;
        if (!strcmp(id, "1001"))
        {
            text = "blue screen, code ";
            between(xml, "<Data Name='param1'>", " ", code, sizeof code);
            if (!*code)
                between(xml, "<Data>", " ", code, sizeof code);
        }
        else if (!strcmp(id, "41"))
        {
            text = "the computer went off without being shut down; blue screen code (0: none) ";
            between(xml, "<Data Name='BugcheckCode'>", "<", code, sizeof code);
        }
        else if (!strcmp(id, "2004"))
        {
            text = "memory ran out; ";
            snprintf(code, sizeof code, "%s", strstr(xml, "trophy-clips") ? "Trophy was among the largest programs" : "Trophy was not among the largest programs");
        }
        int k = snprintf(out + len, n - len, "%s Windows: %s%s\n", at, text, code);
        if (k < 0 || (size_t)k >= n - len)
        {
            out[len] = 0;
            break;
        }
        len += (size_t)k;
    }
    if (q)
        EvtClose(q);
    free(wide);
    free(xml);
}
