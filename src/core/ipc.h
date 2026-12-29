/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Local control channel: a Unix socket, or a named pipe on Windows. One request
 * line per connection; the reply is "ok ..." or "err ..." and may span several
 * lines. */
#ifndef CB_IPC_H
#define CB_IPC_H

#include <stddef.h>
#include <stdint.h>

/* Returns what cb_events_wait takes, or -1 with a message in err. */
intptr_t cb_ipc_listen(char *err, size_t errn);
/* The other channel, for a program that finishes clips and does not record: another one may record
 * meanwhile. One program listens on one channel at a time. */
intptr_t cb_ipc_listen_finisher(char *err, size_t errn);
void cb_ipc_close(intptr_t fd);
/* Accepts one connection and answers it with handler's reply. */
void cb_ipc_serve(intptr_t fd, void (*handler)(void *ud, const char *req, char *reply, size_t n),
                  void *ud);
/* 0 if the recorder answered ok, 1 if it answered err, -1 if none is running.
 * reply receives the text after ok/err. */
int cb_ipc_request(const char *req, char *reply, size_t n);
int cb_ipc_request_finisher(const char *req, char *reply, size_t n);

/* For the implementations: turns what the recorder sent into the above. */
int cb_ipc_parse(char *text, size_t len, char *reply, size_t n);

#endif
