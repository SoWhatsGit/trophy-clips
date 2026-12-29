/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The control channel as a named pipe that only this user can open. */
#include "core/ipc.h"
#include "core/os.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <sddl.h>
#include <stdio.h>
#include <string.h>

#define REPLY 4096

static HANDLE server = INVALID_HANDLE_VALUE;
static OVERLAPPED waiting; /* its event is what cb_ipc_listen returns */

/* The result of an overlapped call, giving up after ms. */
static bool finish(HANDLE h, OVERLAPPED *o, BOOL started, DWORD ms, DWORD *n)
{
    if (!started && GetLastError() != ERROR_IO_PENDING)
        return false;
    if (WaitForSingleObject(o->hEvent, ms) != WAIT_OBJECT_0)
        CancelIoEx(h, o);
    return GetOverlappedResult(h, o, n, TRUE);
}

static void wait_for_client(void)
{
    ResetEvent(waiting.hEvent);
    if (!ConnectNamedPipe(server, &waiting) && GetLastError() == ERROR_PIPE_CONNECTED)
        SetEvent(waiting.hEvent); /* somebody was quick */
}

static intptr_t listen_as(bool finisher, char *err, size_t errn)
{
    char path[512];
    SECURITY_ATTRIBUTES sa = { sizeof sa };
    cb_ipc_path(path, sizeof path, finisher);
    /* By default everyone could connect; allow only the owner. */
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorA("D:P(A;;GA;;;OW)", SDDL_REVISION_1,
                                                              &sa.lpSecurityDescriptor, NULL))
    {
        snprintf(err, errn, "cannot restrict access to %s", path);
        return -1;
    }
    server = CreateNamedPipeA(path,
                              PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                              PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS,
                              1, REPLY, REPLY, 0, &sa);
    DWORD e = GetLastError();
    LocalFree(sa.lpSecurityDescriptor);
    if (server == INVALID_HANDLE_VALUE)
    {
        if (e == ERROR_ACCESS_DENIED || e == ERROR_PIPE_BUSY)
            snprintf(err, errn, "Trophy is already running");
        else
            snprintf(err, errn, "%s: Windows error %lu", path, e);
        return -1;
    }
    waiting.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    wait_for_client();
    return (intptr_t)waiting.hEvent;
}

intptr_t cb_ipc_listen(char *err, size_t errn)
{
    return listen_as(false, err, errn);
}
intptr_t cb_ipc_listen_finisher(char *err, size_t errn)
{
    return listen_as(true, err, errn);
}

void cb_ipc_close(intptr_t fd)
{
    if (server == INVALID_HANDLE_VALUE)
        return;
    CancelIoEx(server, &waiting);
    CloseHandle(server);
    CloseHandle(waiting.hEvent);
    server = INVALID_HANDLE_VALUE;
}

void cb_ipc_serve(intptr_t fd, void (*handler)(void *, const char *, char *, size_t), void *ud)
{
    char req[256], reply[REPLY] = "";
    DWORD n = 0;
    OVERLAPPED o = { .hEvent = CreateEventW(NULL, TRUE, FALSE, NULL) };
    /* A stuck client must not block us. */
    if (finish(server, &o, ReadFile(server, req, sizeof req - 1, NULL, &o), 1000, &n) && n)
    {
        req[n] = 0;
        req[strcspn(req, "\r\n")] = 0;
        handler(ud, req, reply, sizeof reply);
        finish(server, &o, WriteFile(server, reply, (DWORD)strlen(reply), NULL, &o), 1000, &n);
        /* Disconnecting drops what was not read yet, so let the client hang up. */
        finish(server, &o, ReadFile(server, req, 1, NULL, &o), 1000, &n);
    }
    CloseHandle(o.hEvent);
    DisconnectNamedPipe(server);
    wait_for_client();
}

static int request(bool to_finisher, const char *req, char *reply, size_t n)
{
    char path[512], text[REPLY + 1], line[256];
    DWORD got = 0, mode = PIPE_READMODE_MESSAGE;
    int64_t give_up = cb_now_ns() + 3 * CB_NS;
    HANDLE h;
    cb_ipc_path(path, sizeof path, to_finisher);
    for (;;)
    {
        h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                        FILE_FLAG_OVERLAPPED, NULL);
        if (h != INVALID_HANDLE_VALUE)
            break;
        if (GetLastError() != ERROR_PIPE_BUSY)
            return -1;
        if (cb_now_ns() > give_up)
            return cb_ipc_parse(text, 0, reply, n);
        WaitNamedPipeA(path, 500); /* it is answering somebody else */
    }
    OVERLAPPED o = { .hEvent = CreateEventW(NULL, TRUE, FALSE, NULL) };
    int len = snprintf(line, sizeof line, "%s\n", req);
    SetNamedPipeHandleState(h, &mode, NULL, NULL);
    if (len >= (int)sizeof line ||
        !finish(h, &o, TransactNamedPipe(h, line, (DWORD)len, text, REPLY, NULL, &o), 3000, &got))
        got = 0;
    text[got] = 0;
    CloseHandle(o.hEvent);
    CloseHandle(h);
    return cb_ipc_parse(text, got, reply, n);
}

int cb_ipc_request(const char *req, char *reply, size_t n)
{
    return request(false, req, reply, n);
}
int cb_ipc_request_finisher(const char *req, char *reply, size_t n)
{
    return request(true, req, reply, n);
}
