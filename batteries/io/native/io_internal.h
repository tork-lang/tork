/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/* Internal declarations shared between tork_io.c and io_async.c. */
#ifndef TORK_IO_INTERNAL_H
#define TORK_IO_INTERNAL_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "tork.h"
#include "tork_lib.h"
#include "tork_io.h"

#define IO_HANDLE_MT "IO.FileHandle"
#define IO_MAKEERROR "IO.makeError"
#define IO_ASYNC_KEY "IO.asyncState"
#define IO_INFLIGHT_KEY "IO.inflightHandles"
#define IO_MAXPATH 4096

typedef struct IOHandle {
    FILE *f;
    int owned;     /* closed when collected; standard streams are not */
    int in_flight; /* 1 while an async handle op is active on this handle */
    char *scratch; /* reusable line buffer for sync readLine */
    size_t cap;
} IOHandle;

void tork_io_run(tk_State *L);

/* Error & path helpers (tork_io.c) */
void io_push_error(tk_State *L, int code, const char *message, const char *path);
int  io_fail(tk_State *L, int code, const char *path);
const char *io_checkcstr(tk_State *L, int i);
const char *io_checkpath(tk_State *L, int i);
IOHandle *io_checkhandle(tk_State *L, int idx);
IOHandle *io_checkhandle_raw(tk_State *L, int idx);
void io_ensure_handle_mt(tk_State *L);
IOHandle *io_new_handle(tk_State *L, FILE *f, int owned);

/* Pure OS primitives shared by sync and async worker code (no tk_State access). */
FILE *io_os_open(const char *path, const char *mode, int *out_err);
int io_os_mkdir(const char *path, int parents, char *err_path, size_t err_cap);
int io_os_remove(const char *path);
int io_os_move(const char *from, const char *to);
int io_os_sync(FILE *f);
int io_os_copy(const char *from, const char *to, int *err_on_dst);
int io_os_stat(const char *path, double *out_size, double *out_mtime, const char **out_type);
int io_os_read_all(FILE *f, char **out_buf, size_t *out_len);
int io_os_read_chunk(FILE *f, size_t want, char **out_buf, size_t *out_len, int *out_eof);
int io_os_read_line(FILE *f, char **out_buf, size_t *out_len, int *out_eof);
int io_os_list_dir(const char *path, char ***out_names, size_t *out_count);

/* Async native functions registered on FileHandle / FileManager / module (io_async.c). */
int io_async_open(tk_State *L);
int io_async_read(tk_State *L);
int io_async_readall(tk_State *L);
int io_async_readline(tk_State *L);
int io_async_write(tk_State *L);
int io_async_sync(tk_State *L);
int io_async_close(tk_State *L);
int io_async_readfile(tk_State *L);
int io_async_writefile(tk_State *L);
int io_async_listdir(tk_State *L);
int io_async_mkdir(tk_State *L);
int io_async_remove(tk_State *L);
int io_async_move(tk_State *L);
int io_async_copy(tk_State *L);
int io_async_stat(tk_State *L);

#endif
