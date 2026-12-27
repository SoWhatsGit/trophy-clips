/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A named, saved list of applications that share one audio track: typically
 * every game someone plays, of which one runs at a time. Kept in its own file,
 * one name per line, so it can change while recording. */
#ifndef CB_POOL_H
#define CB_POOL_H

#include <stdbool.h>
#include <stddef.h>

#define CB_POOL_MAX 512
#define CB_APP_NAME 128

typedef struct {
    char name[32];
    char (*apps)[CB_APP_NAME];
    int n;
} cb_pool;

/* Letters, digits, - and _: it becomes a file name. */
bool cb_pool_name_ok(const char *name);
/* Replaces p, which must be zeroed or loaded. A pool without a file is empty. */
int cb_pool_load(cb_pool *p, const char *name, char *err, size_t errn);
int cb_pool_save(const cb_pool *p, char *err, size_t errn);
void cb_pool_free(cb_pool *p);
/* Names are compared whole, ignoring case. */
bool cb_pool_has(const cb_pool *p, const char *app);
/* 1 if the pool changed, 0 if there was nothing to do, -1 with err. */
int cb_pool_add(cb_pool *p, const char *app, char *err, size_t errn);
int cb_pool_remove(cb_pool *p, const char *app);

/* The name that best identifies an application, for putting it in a pool. */
const char *cb_app_identity(const char *app_name, const char *binary, const char *node_name);

#endif
