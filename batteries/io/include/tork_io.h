/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** IO battery (docs/batteries/io.md): async-first and synchronous file I/O,
** directory management, standard streams, buffered/in-memory streams, binary
** cursors, and a pluggable host async I/O driver for POSIX and WebAssembly.
*/
#ifndef TORK_IO_H
#define TORK_IO_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "tork.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum tork_IOOp {
    TORK_IO_OPEN = 1,
    TORK_IO_READ,
    TORK_IO_READ_ALL,
    TORK_IO_READ_LINE,
    TORK_IO_WRITE,
    TORK_IO_SYNC,
    TORK_IO_CLOSE,
    TORK_IO_READ_FILE,
    TORK_IO_WRITE_FILE,
    TORK_IO_LIST_DIR,
    TORK_IO_MKDIR,
    TORK_IO_REMOVE,
    TORK_IO_MOVE,
    TORK_IO_COPY,
    TORK_IO_STAT
} tork_IOOp;

typedef struct tork_IORequest {
    uint64_t id;
    tork_IOOp op;
    const char *path;
    const char *path2; /* destination path for move/copy, or mode for open */
    const char *data;  /* payload for write / write_file */
    size_t len;        /* byte count for read / write */
    int flags;         /* e.g. withIntermediateDirectories */
    FILE *file;        /* handle FILE* for handle ops (NULL for path ops) */
} tork_IORequest;

typedef struct tork_IODriver {
    void *ud;
    /* Return 1 if accepted asynchronously (host will call tork_io_complete_*),
       0 to fall back to the built-in driver, or -1 to fail immediately. */
    int (*submit)(tk_State *L, const tork_IORequest *req, void *ud);
    /* Optional: drain host completions, waiting up to timeout_ms
       (0 = non-blocking, -1 = wait until a completion arrives). */
    int (*poll)(tk_State *L, int timeout_ms, void *ud);
    /* Optional: cancel an in-flight request id. */
    void (*cancel)(uint64_t id, void *ud);
} tork_IODriver;

/* Registers the module IO, loaded on its first import (docs/batteries/io.md). */
void tork_open_io(tk_State *L);

/* Installs (or clears, when driver == NULL) a custom async I/O driver. */
void tork_io_setdriver(tk_State *L, const tork_IODriver *driver);

/* Drains completed async I/O operations into tk_taskresume / tk_taskfail.
   Returns the number of completions delivered. */
int tork_io_poll(tk_State *L, int timeout_ms);

/* Returns the number of currently in-flight async I/O operations. */
int tork_io_pending(tk_State *L);

/* Host completion callbacks (for custom native or WebAssembly JS drivers). */
int tork_io_complete_ok(tk_State *L, uint64_t req_id);
int tork_io_complete_bytes(tk_State *L, uint64_t req_id, const char *data, size_t len, int is_eof);
int tork_io_complete_handle(tk_State *L, uint64_t req_id, FILE *f, int owned);
int tork_io_complete_strings(tk_State *L, uint64_t req_id, const char *const *items, size_t count);
int tork_io_complete_stat(tk_State *L, uint64_t req_id, double size, double mtime, const char *type);
int tork_io_complete_error(tk_State *L, uint64_t req_id, int errcode, const char *message, const char *path);

/* Cross-battery FileHandle helpers (used by System.Pipe & System.Process). */
void tork_io_pushhandle(tk_State *L, FILE *f, int owned);
int  tork_io_checkfd(tk_State *L, int idx);

#ifdef __cplusplus
}
#endif

#endif
