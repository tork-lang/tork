/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** IO battery, pluggable async I/O driver (docs/batteries/io.md):
**   - Native POSIX: lazy background worker pool (zero threads until first async
**     I/O call), mutex+condvar completion queue drained by tork_io_poll().
**   - WebAssembly (__EMSCRIPTEN__): single-threaded cooperative deferred queue
**     plus host JS/Promise driver hook via tork_io_setdriver() + tork_io_complete_*.
*/
#ifndef _WIN32
#define _XOPEN_SOURCE 700
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif
#endif

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>
#else
#include <unistd.h>
#ifndef __EMSCRIPTEN__
#include <pthread.h>
#endif
#endif

#include "io_internal.h"

#define IO_WORKERS 2

typedef enum IOCompKind {
    COMP_OK = 0,
    COMP_BYTES,
    COMP_HANDLE,
    COMP_STRINGS,
    COMP_STAT,
    COMP_ERROR
} IOCompKind;

typedef struct IOJob {
    uint64_t id;
    tork_IOOp op;
    char *path;
    char *path2;
    char *data;
    size_t len;
    int flags;
    FILE *file;
    int file_owned;

    /* Result populated by worker or host completion callback. */
    IOCompKind kind;
    char *out_buf;
    size_t out_len;
    int out_eof;
    FILE *out_file;
    int out_owned;
    char **out_names;
    size_t out_count;
    double out_size;
    double out_mtime;
    char out_type[24];
    int errcode;
    char *err_msg;
    char *err_path;

    struct IOJob *next;
} IOJob;

typedef struct IOPending {
    uint64_t id;
    int task_ref;
    IOHandle *handle;
    tork_IOOp op;
    struct IOPending *next;
} IOPending;

typedef struct IOAsyncState {
    uint64_t next_id;
    int pending_count;
    int in_submit;
    int has_driver;
    tork_IODriver driver;
    IOPending *pending;
    IOJob *done_head;
    IOJob *done_tail;
#ifndef __EMSCRIPTEN__
    int threads_started;
    int shutdown;
#ifdef _WIN32
    HANDLE workers[IO_WORKERS];
    CRITICAL_SECTION mu;
    CONDITION_VARIABLE work_cv;
    CONDITION_VARIABLE done_cv;
#else
    pthread_t workers[IO_WORKERS];
    pthread_mutex_t mu;
    pthread_cond_t work_cv;
    pthread_cond_t done_cv;
#endif
    IOJob *work_head;
    IOJob *work_tail;
#endif
} IOAsyncState;

static char *io_strdup_n(const char *s, size_t n)
{
    char *p;
    if (!s) return NULL;
    p = (char *)malloc(n + 1);
    if (!p) return NULL;
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

static char *io_strdup(const char *s)
{
    return s ? io_strdup_n(s, strlen(s)) : NULL;
}

static void job_free(IOJob *j)
{
    size_t i;
    if (!j) return;
    free(j->path);
    free(j->path2);
    free(j->data);
    free(j->out_buf);
    if (j->out_file && j->out_owned)
        fclose(j->out_file);
    if (j->out_names) {
        for (i = 0; i < j->out_count; i++) free(j->out_names[i]);
        free(j->out_names);
    }
    free(j->err_msg);
    free(j->err_path);
    free(j);
}

/* Executes one I/O job using only pure OS calls (never touches tk_State). */
static void execute_job(IOJob *j)
{
    int err = 0;
    switch (j->op) {
    case TORK_IO_OPEN: {
        FILE *f = io_os_open(j->path, j->path2, &err);
        if (!f) {
            j->kind = COMP_ERROR;
            j->errcode = err;
            j->err_path = io_strdup(j->path);
        } else {
            j->kind = COMP_HANDLE;
            j->out_file = f;
            j->out_owned = 1;
        }
        break;
    }
    case TORK_IO_READ: {
        err = io_os_read_chunk(j->file, j->len, &j->out_buf, &j->out_len, &j->out_eof);
        if (err) { j->kind = COMP_ERROR; j->errcode = err; }
        else { j->kind = COMP_BYTES; }
        break;
    }
    case TORK_IO_READ_ALL: {
        err = io_os_read_all(j->file, &j->out_buf, &j->out_len);
        if (err) { j->kind = COMP_ERROR; j->errcode = err; }
        else { j->kind = COMP_BYTES; j->out_eof = 0; }
        break;
    }
    case TORK_IO_READ_LINE: {
        err = io_os_read_line(j->file, &j->out_buf, &j->out_len, &j->out_eof);
        if (err) { j->kind = COMP_ERROR; j->errcode = err; }
        else { j->kind = COMP_BYTES; }
        break;
    }
    case TORK_IO_WRITE: {
        errno = 0;
        if (j->len > 0 && fwrite(j->data, 1, j->len, j->file) != j->len) {
            j->kind = COMP_ERROR;
            j->errcode = errno ? errno : EIO;
        } else {
            j->kind = COMP_OK;
        }
        break;
    }
    case TORK_IO_SYNC: {
        err = io_os_sync(j->file);
        if (err) {
            j->kind = COMP_ERROR;
            j->errcode = err;
        } else {
            j->kind = COMP_OK;
        }
        break;
    }
    case TORK_IO_CLOSE: {
        if (j->file) {
            if (j->file_owned) {
                if (fclose(j->file) != 0) err = errno;
            } else {
                if (fflush(j->file) != 0) err = errno;
            }
        }
        if (err) { j->kind = COMP_ERROR; j->errcode = err; }
        else { j->kind = COMP_OK; }
        break;
    }
    case TORK_IO_READ_FILE: {
        FILE *f = fopen(j->path, "rb");
        if (!f) {
            j->kind = COMP_ERROR;
            j->errcode = errno;
            j->err_path = io_strdup(j->path);
        } else {
            err = io_os_read_all(f, &j->out_buf, &j->out_len);
            fclose(f);
            if (err) {
                j->kind = COMP_ERROR;
                j->errcode = err;
                j->err_path = io_strdup(j->path);
            } else {
                j->kind = COMP_BYTES;
                j->out_eof = 0;
            }
        }
        break;
    }
    case TORK_IO_WRITE_FILE: {
        FILE *f = fopen(j->path, j->flags ? "ab" : "wb");
        if (!f) {
            j->kind = COMP_ERROR;
            j->errcode = errno;
            j->err_path = io_strdup(j->path);
        } else {
            errno = 0;
            if (j->len > 0 && fwrite(j->data, 1, j->len, f) != j->len)
                err = errno ? errno : EIO;
            if (fclose(f) != 0 && err == 0)
                err = errno ? errno : EIO;
            if (err) {
                j->kind = COMP_ERROR;
                j->errcode = err;
                j->err_path = io_strdup(j->path);
            } else {
                j->kind = COMP_OK;
            }
        }
        break;
    }
    case TORK_IO_LIST_DIR: {
        err = io_os_list_dir(j->path, &j->out_names, &j->out_count);
        if (err) {
            j->kind = COMP_ERROR;
            j->errcode = err;
            j->err_path = io_strdup(j->path);
        } else {
            j->kind = COMP_STRINGS;
        }
        break;
    }
    case TORK_IO_MKDIR: {
        char ep[IO_MAXPATH];
        ep[0] = '\0';
        err = io_os_mkdir(j->path, j->flags, ep, sizeof ep);
        if (err) {
            j->kind = COMP_ERROR;
            j->errcode = err;
            j->err_path = io_strdup(ep[0] ? ep : j->path);
        } else {
            j->kind = COMP_OK;
        }
        break;
    }
    case TORK_IO_REMOVE: {
        err = io_os_remove(j->path);
        if (err) {
            j->kind = COMP_ERROR;
            j->errcode = err;
            j->err_path = io_strdup(j->path);
        } else {
            j->kind = COMP_OK;
        }
        break;
    }
    case TORK_IO_MOVE: {
        err = io_os_move(j->path, j->path2);
        if (err) {
            j->kind = COMP_ERROR;
            j->errcode = err;
            j->err_path = io_strdup(j->path);
        } else {
            j->kind = COMP_OK;
        }
        break;
    }
    case TORK_IO_COPY: {
        int on_dst = 0;
        err = io_os_copy(j->path, j->path2, &on_dst);
        if (err) {
            j->kind = COMP_ERROR;
            j->errcode = err;
            j->err_path = io_strdup(on_dst ? j->path2 : j->path);
        } else {
            j->kind = COMP_OK;
        }
        break;
    }
    case TORK_IO_STAT: {
        const char *tp = "other";
        err = io_os_stat(j->path, &j->out_size, &j->out_mtime, &tp);
        if (err) {
            j->kind = COMP_ERROR;
            j->errcode = err;
            j->err_path = io_strdup(j->path);
        } else {
            snprintf(j->out_type, sizeof j->out_type, "%s", tp ? tp : "other");
            j->kind = COMP_STAT;
        }
        break;
    }
    }
}

#ifndef __EMSCRIPTEN__
#ifdef _WIN32
static unsigned __stdcall worker_main(void *arg)
{
    IOAsyncState *st = (IOAsyncState *)arg;
    for (;;) {
        IOJob *j;
        EnterCriticalSection(&st->mu);
        while (!st->work_head && !st->shutdown)
            SleepConditionVariableCS(&st->work_cv, &st->mu, INFINITE);
        if (!st->work_head && st->shutdown) {
            LeaveCriticalSection(&st->mu);
            break;
        }
        j = st->work_head;
        st->work_head = j->next;
        if (!st->work_head) st->work_tail = NULL;
        j->next = NULL;
        LeaveCriticalSection(&st->mu);

        execute_job(j);

        EnterCriticalSection(&st->mu);
        if (st->done_tail) st->done_tail->next = j;
        else st->done_head = j;
        st->done_tail = j;
        WakeConditionVariable(&st->done_cv);
        LeaveCriticalSection(&st->mu);
    }
    return 0;
}

static void ensure_workers(IOAsyncState *st)
{
    int i;
    if (st->threads_started) return;
    st->threads_started = 1;
    for (i = 0; i < IO_WORKERS; i++) {
        uintptr_t th = _beginthreadex(NULL, 0, worker_main, st, 0, NULL);
        st->workers[i] = th ? (HANDLE)th : NULL;
    }
}
#else
static void *worker_main(void *arg)
{
    IOAsyncState *st = (IOAsyncState *)arg;
    for (;;) {
        IOJob *j;
        pthread_mutex_lock(&st->mu);
        while (!st->work_head && !st->shutdown)
            pthread_cond_wait(&st->work_cv, &st->mu);
        if (!st->work_head && st->shutdown) {
            pthread_mutex_unlock(&st->mu);
            break;
        }
        j = st->work_head;
        st->work_head = j->next;
        if (!st->work_head) st->work_tail = NULL;
        j->next = NULL;
        pthread_mutex_unlock(&st->mu);

        execute_job(j);

        pthread_mutex_lock(&st->mu);
        if (st->done_tail) st->done_tail->next = j;
        else st->done_head = j;
        st->done_tail = j;
        pthread_cond_signal(&st->done_cv);
        pthread_mutex_unlock(&st->mu);
    }
    return NULL;
}

static void ensure_workers(IOAsyncState *st)
{
    int i;
    if (st->threads_started) return;
    st->threads_started = 1;
    for (i = 0; i < IO_WORKERS; i++)
        pthread_create(&st->workers[i], NULL, worker_main, st);
}
#endif
#endif

static void async_state_dtor(void *p)
{
    IOAsyncState *st = (IOAsyncState *)p;
    IOJob *j, *jn;
    IOPending *pn, *pnext;
#ifndef __EMSCRIPTEN__
#ifdef _WIN32
    if (st->threads_started) {
        int i;
        EnterCriticalSection(&st->mu);
        st->shutdown = 1;
        WakeAllConditionVariable(&st->work_cv);
        LeaveCriticalSection(&st->mu);
        for (i = 0; i < IO_WORKERS; i++) {
            if (st->workers[i]) {
                WaitForSingleObject(st->workers[i], INFINITE);
                CloseHandle(st->workers[i]);
            }
        }
    }
    for (j = st->work_head; j; j = jn) { jn = j->next; job_free(j); }
    DeleteCriticalSection(&st->mu);
#else
    if (st->threads_started) {
        int i;
        pthread_mutex_lock(&st->mu);
        st->shutdown = 1;
        pthread_cond_broadcast(&st->work_cv);
        pthread_mutex_unlock(&st->mu);
        for (i = 0; i < IO_WORKERS; i++)
            pthread_join(st->workers[i], NULL);
    }
    for (j = st->work_head; j; j = jn) { jn = j->next; job_free(j); }
    pthread_cond_destroy(&st->work_cv);
    pthread_cond_destroy(&st->done_cv);
    pthread_mutex_destroy(&st->mu);
#endif
#endif
    for (j = st->done_head; j; j = jn) { jn = j->next; job_free(j); }
    for (pn = st->pending; pn; pn = pnext) { pnext = pn->next; free(pn); }
}

static IOAsyncState *get_async_state(tk_State *L, int create)
{
    IOAsyncState *st;
    if (tk_getfield(L, TK_REGISTRYINDEX, IO_ASYNC_KEY) == TK_TUSERDATA) {
        st = (IOAsyncState *)tk_touserdata(L, -1);
        tk_pop(L, 1);
        return st;
    }
    tk_pop(L, 1);
    if (!create) return NULL;
    st = (IOAsyncState *)tk_newuserdatadtor(L, sizeof(IOAsyncState), async_state_dtor);
    memset(st, 0, sizeof *st);
#ifndef __EMSCRIPTEN__
#ifdef _WIN32
    InitializeCriticalSection(&st->mu);
    InitializeConditionVariable(&st->work_cv);
    InitializeConditionVariable(&st->done_cv);
#else
    pthread_mutex_init(&st->mu, NULL);
    pthread_cond_init(&st->work_cv, NULL);
    pthread_cond_init(&st->done_cv, NULL);
#endif
#endif
    tk_setfield(L, TK_REGISTRYINDEX, IO_ASYNC_KEY);
    return st;
}

static void pin_handle(tk_State *L, uint64_t id, int hidx)
{
    hidx = tk_absindex(L, hidx);
    if (tk_getfield(L, TK_REGISTRYINDEX, IO_INFLIGHT_KEY) != TK_TTABLE) {
        tk_pop(L, 1);
        tk_createtable(L, 0, 8);
        tk_pushvalue(L, -1);
        tk_setfield(L, TK_REGISTRYINDEX, IO_INFLIGHT_KEY);
    }
    tk_pushvalue(L, hidx);
    tk_rawseti(L, -2, (int64_t)id);
    tk_pop(L, 1);
}

static void unpin_handle(tk_State *L, uint64_t id)
{
    if (tk_getfield(L, TK_REGISTRYINDEX, IO_INFLIGHT_KEY) == TK_TTABLE) {
        tk_pushnil(L);
        tk_rawseti(L, -2, (int64_t)id);
    }
    tk_pop(L, 1);
}

static IOPending *take_pending(IOAsyncState *st, uint64_t id)
{
    IOPending **pp = &st->pending;
    while (*pp) {
        if ((*pp)->id == id) {
            IOPending *found = *pp;
            *pp = found->next;
            st->pending_count--;
            return found;
        }
        pp = &(*pp)->next;
    }
    return NULL;
}

/* Delivers one completed job to its suspended Tork task on the VM thread. */
static int deliver_job(tk_State *L, IOAsyncState *st, IOJob *j)
{
    IOPending *pn = take_pending(st, j->id);
    int resumed = 0;
    if (!pn) {
        job_free(j);
        return 0;
    }
    if (pn->handle) {
        pn->handle->in_flight = 0;
        if (pn->op == TORK_IO_CLOSE) {
            pn->handle->f = NULL;
            free(pn->handle->scratch);
            pn->handle->scratch = NULL;
            pn->handle->cap = 0;
        }
        unpin_handle(L, j->id);
    }

    switch (j->kind) {
    case COMP_OK:
        resumed = tk_taskresume(L, pn->task_ref, 0);
        break;
    case COMP_BYTES:
        if (j->out_eof)
            tk_pushnil(L);
        else
            tk_pushlstring(L, j->out_buf ? j->out_buf : "", j->out_len);
        resumed = tk_taskresume(L, pn->task_ref, 1);
        break;
    case COMP_HANDLE: {
        FILE *f = j->out_file;
        int owned = j->out_owned;
        j->out_file = NULL;
        j->out_owned = 0;
        io_new_handle(L, f, owned);
        resumed = tk_taskresume(L, pn->task_ref, 1);
        /* If task was cancelled, the handle userdata is dropped by tk_taskresume
           and GC's handledtor will close f cleanly. */
        break;
    }
    case COMP_STRINGS: {
        size_t i;
        tk_createtable(L, (int)j->out_count, 0);
        for (i = 0; i < j->out_count; i++) {
            tk_pushstring(L, j->out_names[i]);
            tk_rawseti(L, -2, (int64_t)(i + 1));
        }
        resumed = tk_taskresume(L, pn->task_ref, 1);
        break;
    }
    case COMP_STAT:
        tk_createtable(L, 0, 3);
        tk_pushnumber(L, j->out_size);
        tk_setfield(L, -2, "size");
        tk_pushnumber(L, j->out_mtime);
        tk_setfield(L, -2, "modificationDate");
        tk_pushstring(L, j->out_type[0] ? j->out_type : "other");
        tk_setfield(L, -2, "type");
        resumed = tk_taskresume(L, pn->task_ref, 1);
        break;
    case COMP_ERROR:
        io_push_error(L, j->errcode, j->err_msg, j->err_path);
        resumed = tk_taskfail(L, pn->task_ref);
        break;
    }

    free(pn);
    job_free(j);
    return resumed;
}

static void enqueue_done(IOAsyncState *st, IOJob *j)
{
#ifndef __EMSCRIPTEN__
#ifdef _WIN32
    EnterCriticalSection(&st->mu);
#else
    pthread_mutex_lock(&st->mu);
#endif
#endif
    j->next = NULL;
    if (st->done_tail) st->done_tail->next = j;
    else st->done_head = j;
    st->done_tail = j;
#ifndef __EMSCRIPTEN__
#ifdef _WIN32
    WakeConditionVariable(&st->done_cv);
    LeaveCriticalSection(&st->mu);
#else
    pthread_cond_signal(&st->done_cv);
    pthread_mutex_unlock(&st->mu);
#endif
#endif
}

static int complete_job(tk_State *L, IOJob *j)
{
    IOAsyncState *st = get_async_state(L, 0);
    if (!st) {
        job_free(j);
        return 0;
    }
    if (st->in_submit) {
        enqueue_done(st, j);
        return 1;
    }
    return deliver_job(L, st, j);
}

/* ---- Public host driver & polling API. ---- */

void tork_io_setdriver(tk_State *L, const tork_IODriver *driver)
{
    IOAsyncState *st = get_async_state(L, 1);
    if (driver) {
        st->driver = *driver;
        st->has_driver = 1;
    } else {
        memset(&st->driver, 0, sizeof st->driver);
        st->has_driver = 0;
    }
}

int tork_io_pending(tk_State *L)
{
    IOAsyncState *st = get_async_state(L, 0);
    return st ? st->pending_count : 0;
}

int tork_io_poll(tk_State *L, int timeout_ms)
{
    IOAsyncState *st = get_async_state(L, 0);
    IOJob *batch = NULL, *j, *jn;
    int delivered = 0;
    if (!st) return 0;

    if (st->has_driver && st->driver.poll)
        st->driver.poll(L, timeout_ms, st->driver.ud);

#ifndef __EMSCRIPTEN__
#ifdef _WIN32
    EnterCriticalSection(&st->mu);
    if (!st->done_head && st->pending_count > 0 && st->threads_started && timeout_ms != 0) {
        if (timeout_ms < 0) {
            while (!st->done_head && !st->shutdown)
                SleepConditionVariableCS(&st->done_cv, &st->mu, INFINITE);
        } else {
            SleepConditionVariableCS(&st->done_cv, &st->mu, (DWORD)timeout_ms);
        }
    }
    batch = st->done_head;
    st->done_head = st->done_tail = NULL;
    LeaveCriticalSection(&st->mu);
#else
    pthread_mutex_lock(&st->mu);
    if (!st->done_head && st->pending_count > 0 && st->threads_started && timeout_ms != 0) {
        if (timeout_ms < 0) {
            while (!st->done_head && !st->shutdown)
                pthread_cond_wait(&st->done_cv, &st->mu);
        } else {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_sec += timeout_ms / 1000;
            ts.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_sec += 1;
                ts.tv_nsec -= 1000000000L;
            }
            pthread_cond_timedwait(&st->done_cv, &st->mu, &ts);
        }
    }
    batch = st->done_head;
    st->done_head = st->done_tail = NULL;
    pthread_mutex_unlock(&st->mu);
#endif
#else
    batch = st->done_head;
    st->done_head = st->done_tail = NULL;
    (void)timeout_ms;
#endif

    for (j = batch; j; j = jn) {
        jn = j->next;
        j->next = NULL;
        deliver_job(L, st, j);
        delivered++;
    }
    return delivered;
}

int tork_io_complete_ok(tk_State *L, uint64_t req_id)
{
    IOJob *j = (IOJob *)calloc(1, sizeof *j);
    if (!j) return 0;
    j->id = req_id;
    j->kind = COMP_OK;
    return complete_job(L, j);
}

int tork_io_complete_bytes(tk_State *L, uint64_t req_id, const char *data, size_t len, int is_eof)
{
    IOJob *j = (IOJob *)calloc(1, sizeof *j);
    if (!j) return 0;
    j->id = req_id;
    j->kind = COMP_BYTES;
    j->out_eof = is_eof ? 1 : 0;
    if (!is_eof && data && len > 0) {
        j->out_buf = io_strdup_n(data, len);
        j->out_len = len;
    }
    return complete_job(L, j);
}

int tork_io_complete_handle(tk_State *L, uint64_t req_id, FILE *f, int owned)
{
    IOJob *j = (IOJob *)calloc(1, sizeof *j);
    if (!j) return 0;
    j->id = req_id;
    j->kind = COMP_HANDLE;
    j->out_file = f;
    j->out_owned = owned;
    return complete_job(L, j);
}

int tork_io_complete_strings(tk_State *L, uint64_t req_id, const char *const *items, size_t count)
{
    IOJob *j = (IOJob *)calloc(1, sizeof *j);
    size_t i;
    if (!j) return 0;
    j->id = req_id;
    j->kind = COMP_STRINGS;
    if (count > 0 && items) {
        j->out_names = (char **)calloc(count, sizeof(char *));
        if (!j->out_names) { free(j); return 0; }
        j->out_count = count;
        for (i = 0; i < count; i++)
            j->out_names[i] = io_strdup(items[i] ? items[i] : "");
    }
    return complete_job(L, j);
}

int tork_io_complete_stat(tk_State *L, uint64_t req_id, double size, double mtime, const char *type)
{
    IOJob *j = (IOJob *)calloc(1, sizeof *j);
    if (!j) return 0;
    j->id = req_id;
    j->kind = COMP_STAT;
    j->out_size = size;
    j->out_mtime = mtime;
    snprintf(j->out_type, sizeof j->out_type, "%s", type ? type : "other");
    return complete_job(L, j);
}

int tork_io_complete_error(tk_State *L, uint64_t req_id, int errcode, const char *message, const char *path)
{
    IOJob *j = (IOJob *)calloc(1, sizeof *j);
    if (!j) return 0;
    j->id = req_id;
    j->kind = COMP_ERROR;
    j->errcode = errcode;
    j->err_msg = io_strdup(message);
    j->err_path = io_strdup(path);
    return complete_job(L, j);
}

/* ---- Submission helper shared by every async native entry point. ---- */

static int submit_async(tk_State *L, tork_IOOp op, IOHandle *h, int hidx,
                        const char *path, const char *path2,
                        const char *data, size_t len, int flags)
{
    IOAsyncState *st = get_async_state(L, 1);
    int ref = tk_taskcurrent(L);
    IOPending *pn;
    tork_IORequest req;
    int handled = 0;

    if (ref == TK_NOREF)
        tkL_error(L, "attempt to suspend outside a task");

    pn = (IOPending *)calloc(1, sizeof *pn);
    if (!pn)
        return io_fail(L, ENOMEM, path);

    st->next_id++;
    pn->id = st->next_id;
    pn->task_ref = ref;
    pn->handle = h;
    pn->op = op;
    pn->next = st->pending;
    st->pending = pn;
    st->pending_count++;

    if (h) {
        h->in_flight = 1;
        pin_handle(L, pn->id, hidx);
    }

    memset(&req, 0, sizeof req);
    req.id = pn->id;
    req.op = op;
    req.path = path;
    req.path2 = path2;
    req.data = data;
    req.len = len;
    req.flags = flags;
    req.file = h ? h->f : NULL;

    if (st->has_driver && st->driver.submit) {
        st->in_submit = 1;
        handled = st->driver.submit(L, &req, st->driver.ud);
        st->in_submit = 0;
        if (handled < 0) {
            IOPending *drop = take_pending(st, pn->id);
            if (h) {
                h->in_flight = 0;
                unpin_handle(L, pn->id);
            }
            free(drop);
            return io_fail(L, EIO, path);
        }
    }

    if (handled == 0) {
        IOJob *j = (IOJob *)calloc(1, sizeof *j);
        if (!j) {
            IOPending *drop = take_pending(st, pn->id);
            if (h) {
                h->in_flight = 0;
                unpin_handle(L, pn->id);
            }
            free(drop);
            return io_fail(L, ENOMEM, path);
        }
        j->id = pn->id;
        j->op = op;
        j->path = io_strdup(path);
        j->path2 = io_strdup(path2);
        j->data = (data && len > 0) ? io_strdup_n(data, len) : NULL;
        j->len = len;
        j->flags = flags;
        j->file = h ? h->f : NULL;
        j->file_owned = h ? h->owned : 0;

#ifndef __EMSCRIPTEN__
        ensure_workers(st);
#ifdef _WIN32
        EnterCriticalSection(&st->mu);
        if (st->work_tail) st->work_tail->next = j;
        else st->work_head = j;
        st->work_tail = j;
        WakeConditionVariable(&st->work_cv);
        LeaveCriticalSection(&st->mu);
#else
        pthread_mutex_lock(&st->mu);
        if (st->work_tail) st->work_tail->next = j;
        else st->work_head = j;
        st->work_tail = j;
        pthread_cond_signal(&st->work_cv);
        pthread_mutex_unlock(&st->mu);
#endif
#else
        /* Default single-threaded WASM driver: execute on MEMFS and defer
           resumption to tork_io_poll() so the task yields cooperatively. */
        execute_job(j);
        enqueue_done(st, j);
#endif
    }

    return tk_yield(L, 0);
}

/* ---- Async native entry points. ---- */

int io_async_open(tk_State *L)
{
    const char *path = io_checkpath(L, 2);
    const char *mode = tkL_checkstring(L, 3);
    return submit_async(L, TORK_IO_OPEN, NULL, 0, path, mode, NULL, 0, 0);
}

int io_async_read(tk_State *L)
{
    IOHandle *h = io_checkhandle(L, 1);
    double n = tkL_checknumber(L, 2);
    if (n != n || n < 0 || n >= (double)SIZE_MAX)
        return io_fail(L, EINVAL, NULL);
    return submit_async(L, TORK_IO_READ, h, 1, NULL, NULL, NULL, (size_t)n, 0);
}

int io_async_readall(tk_State *L)
{
    IOHandle *h = io_checkhandle(L, 1);
    return submit_async(L, TORK_IO_READ_ALL, h, 1, NULL, NULL, NULL, 0, 0);
}

int io_async_readline(tk_State *L)
{
    IOHandle *h = io_checkhandle(L, 1);
    return submit_async(L, TORK_IO_READ_LINE, h, 1, NULL, NULL, NULL, 0, 0);
}

int io_async_write(tk_State *L)
{
    IOHandle *h = io_checkhandle(L, 1);
    size_t len = 0;
    const char *s = tkL_checklstring(L, 2, &len);
    return submit_async(L, TORK_IO_WRITE, h, 1, NULL, NULL, s, len, 0);
}

int io_async_sync(tk_State *L)
{
    IOHandle *h = io_checkhandle(L, 1);
    return submit_async(L, TORK_IO_SYNC, h, 1, NULL, NULL, NULL, 0, 0);
}

int io_async_close(tk_State *L)
{
    IOHandle *h = io_checkhandle_raw(L, 1);
    if (h->in_flight)
        return io_fail(L, EBUSY, NULL);
    if (h->f == NULL)
        return 0; /* already closed: no-op */
    return submit_async(L, TORK_IO_CLOSE, h, 1, NULL, NULL, NULL, 0, 0);
}

int io_async_readfile(tk_State *L)
{
    const char *path = io_checkpath(L, 2);
    return submit_async(L, TORK_IO_READ_FILE, NULL, 0, path, NULL, NULL, 0, 0);
}

int io_async_writefile(tk_State *L)
{
    const char *path = io_checkpath(L, 2);
    size_t len = 0;
    const char *s = tkL_optlstring(L, 3, "", &len);
    int append = tk_toboolean(L, 4);
    return submit_async(L, TORK_IO_WRITE_FILE, NULL, 0, path, NULL, s, len, append);
}

int io_async_listdir(tk_State *L)
{
    const char *path = io_checkpath(L, 2);
    return submit_async(L, TORK_IO_LIST_DIR, NULL, 0, path, NULL, NULL, 0, 0);
}

int io_async_mkdir(tk_State *L)
{
    const char *path = io_checkpath(L, 2);
    int parents = tk_toboolean(L, 3);
    return submit_async(L, TORK_IO_MKDIR, NULL, 0, path, NULL, NULL, 0, parents);
}

int io_async_remove(tk_State *L)
{
    const char *path = io_checkpath(L, 2);
    return submit_async(L, TORK_IO_REMOVE, NULL, 0, path, NULL, NULL, 0, 0);
}

int io_async_move(tk_State *L)
{
    const char *from = io_checkpath(L, 2), *to = io_checkpath(L, 3);
    return submit_async(L, TORK_IO_MOVE, NULL, 0, from, to, NULL, 0, 0);
}

int io_async_copy(tk_State *L)
{
    const char *from = io_checkpath(L, 2), *to = io_checkpath(L, 3);
    return submit_async(L, TORK_IO_COPY, NULL, 0, from, to, NULL, 0, 0);
}

int io_async_stat(tk_State *L)
{
    const char *path = io_checkpath(L, 2);
    return submit_async(L, TORK_IO_STAT, NULL, 0, path, NULL, NULL, 0, 0);
}
