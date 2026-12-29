/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The control channel as a Unix domain socket. */
#include "core/ipc.h"
#include "core/os.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

static void set_timeout(int fd, int seconds)
{
    struct timeval tv = { .tv_sec = seconds };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
}

static bool finisher; /* what this program listens as */

static int make_addr(struct sockaddr_un *a, bool to_finisher)
{
    char path[512];
    cb_ipc_path(path, sizeof path, to_finisher);
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX;
    if (strlen(path) >= sizeof a->sun_path)
        return -1;
    strcpy(a->sun_path, path);
    return 0;
}

static int dial(bool to_finisher)
{
    struct sockaddr_un a;
    if (make_addr(&a, to_finisher))
        return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd >= 0 && connect(fd, (struct sockaddr *)&a, sizeof a))
    {
        close(fd);
        fd = -1;
    }
    return fd;
}

static intptr_t listen_as(bool as_finisher, char *err, size_t errn)
{
    struct sockaddr_un a;
    finisher = as_finisher;
    if (make_addr(&a, finisher))
    {
        snprintf(err, errn, "socket path is too long");
        return -1;
    }
    int fd = dial(finisher);
    if (fd >= 0)
    {
        close(fd);
        snprintf(err, errn, "Trophy is already running");
        return -1;
    }
    unlink(a.sun_path); /* left behind by a crash; nobody is listening */
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    mode_t old = umask(0177);
    int bad = fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof a) || listen(fd, 8);
    umask(old);
    if (bad)
    {
        snprintf(err, errn, "%s: %s", a.sun_path, strerror(errno));
        if (fd >= 0)
            close(fd);
        return -1;
    }
    return fd;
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
    struct sockaddr_un a;
    if (fd < 0)
        return;
    close((int)fd);
    if (!make_addr(&a, finisher))
        unlink(a.sun_path);
}

static void send_all(int fd, const char *s, size_t n)
{
    while (n)
    {
        ssize_t k = send(fd, s, n, MSG_NOSIGNAL);
        if (k <= 0)
            return;
        s += k;
        n -= k;
    }
}

/* Reads until EOF, or until a newline if `line` is set. */
static size_t recv_text(int fd, char *buf, size_t n, bool line)
{
    size_t len = 0;
    while (len < n - 1)
    {
        ssize_t k = recv(fd, buf + len, n - 1 - len, 0);
        if (k <= 0)
            break;
        len += k;
        if (line && memchr(buf, '\n', len))
            break;
    }
    buf[len] = 0;
    return len;
}

void cb_ipc_serve(intptr_t lfd, void (*handler)(void *, const char *, char *, size_t), void *ud)
{
    int fd = accept4((int)lfd, NULL, NULL, SOCK_CLOEXEC);
    if (fd < 0)
        return;
    set_timeout(fd, 1); /* a stuck client must not block us */
    char req[256], reply[4096] = "";
    if (recv_text(fd, req, sizeof req, true))
    {
        req[strcspn(req, "\r\n")] = 0;
        handler(ud, req, reply, sizeof reply);
        send_all(fd, reply, strlen(reply));
    }
    close(fd);
}

static int request(bool to_finisher, const char *req, char *reply, size_t n)
{
    char buf[4096];
    int fd = dial(to_finisher);
    if (fd < 0)
        return -1;
    set_timeout(fd, 3);
    snprintf(buf, sizeof buf, "%s\n", req);
    send_all(fd, buf, strlen(buf));
    size_t len = recv_text(fd, buf, sizeof buf, false);
    close(fd);
    return cb_ipc_parse(buf, len, reply, n);
}

int cb_ipc_request(const char *req, char *reply, size_t n)
{
    return request(false, req, reply, n);
}
int cb_ipc_request_finisher(const char *req, char *reply, size_t n)
{
    return request(true, req, reply, n);
}
