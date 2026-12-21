/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The Debug Adapter Protocol's reader (Win32): a thread reads every message
** from standard input into a queue, mirroring reader_posix.c behind debug.h.
*/
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "debug.h"

#define DAP_MAX_BODY (64u * 1024u * 1024u)
#define DAP_MAX_QBYTES (64u * 1024u * 1024u)
#define DAP_MAX_QMSGS 4096

typedef struct Msg {
    struct Msg *next;
    char *body;
    size_t len;
} Msg;

static INIT_ONCE sync_once = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION lock;
static CONDITION_VARIABLE ready;
static CONDITION_VARIABLE space;
static Msg *head, *tail;
static size_t qbytes;
static int qcount;
static int ended;
static void (*wake)(void *arg);
static void *wakearg;

static char in[4096];
static size_t inpos, inlen;

static BOOL CALLBACK init_sync(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    (void)once;
    (void)param;
    (void)ctx;
    InitializeCriticalSection(&lock);
    InitializeConditionVariable(&ready);
    InitializeConditionVariable(&space);
    return TRUE;
}

static void ensure_sync(void)
{
    InitOnceExecuteOnce(&sync_once, init_sync, NULL, NULL);
}

static int nextbyte(void)
{
    if (inpos == inlen) {
        int n = _read(0, in, (unsigned)sizeof in);
        if (n <= 0)
            return -1;
        inpos = 0;
        inlen = (size_t)n;
    }
    return (unsigned char)in[inpos++];
}

static int readline(char *line, size_t cap)
{
    size_t n = 0;
    int c;
    while ((c = nextbyte()) != '\n') {
        if (c < 0)
            return 0;
        if (c != '\r' && n + 1 < cap)
            line[n++] = (char)c;
    }
    line[n] = 0;
    return 1;
}

static int parsecontentlen(const char *s, size_t *out)
{
    unsigned long long v;
    char *end = NULL;
    while (*s == ' ' || *s == '\t')
        s++;
    if (!isdigit((unsigned char)*s))
        return 0;
    errno = 0;
    v = strtoull(s, &end, 10);
    if (errno != 0 || end == s || v > DAP_MAX_BODY)
        return 0;
    while (*end == ' ' || *end == '\t')
        end++;
    if (*end != '\0')
        return 0;
    *out = (size_t)v;
    return 1;
}

static char *readbody(size_t *len)
{
    char line[256];
    int haslen = 0;
    size_t n = 0, i;
    char *body;
    for (;;) {
        if (!readline(line, sizeof line))
            return NULL;
        if (strncmp(line, "Content-Length:", 15) == 0) {
            if (!parsecontentlen(line + 15, &n))
                return NULL;
            haslen = 1;
        } else if (line[0] == 0 && haslen) {
            break;
        }
    }
    body = (char *)malloc(n + 1);
    if (body == NULL)
        return NULL;
    for (i = 0; i < n; i++) {
        int c = nextbyte();
        if (c < 0) {
            free(body);
            return NULL;
        }
        body[i] = (char)c;
    }
    body[n] = 0;
    *len = n;
    return body;
}

static unsigned __stdcall reader(void *arg)
{
    (void)arg;
    for (;;) {
        size_t len = 0;
        char *body;
        Msg *m;
        EnterCriticalSection(&lock);
        while ((qbytes >= DAP_MAX_QBYTES || qcount >= DAP_MAX_QMSGS) && !ended)
            SleepConditionVariableCS(&space, &lock, INFINITE);
        LeaveCriticalSection(&lock);
        body = readbody(&len);
        m = body ? (Msg *)malloc(sizeof *m) : NULL;
        EnterCriticalSection(&lock);
        if (m == NULL) {
            free(body);
            ended = 1;
        } else {
            m->next = NULL;
            m->body = body;
            m->len = len;
            if (tail)
                tail->next = m;
            else
                head = m;
            tail = m;
            qbytes += len;
            qcount++;
        }
        WakeConditionVariable(&ready);
        if (wake)
            wake(wakearg);
        LeaveCriticalSection(&lock);
        if (m == NULL)
            return 0;
    }
}

void dapq_wake(void (*fn)(void *arg), void *arg)
{
    ensure_sync();
    EnterCriticalSection(&lock);
    wake = fn;
    wakearg = arg;
    LeaveCriticalSection(&lock);
}

int dapq_start(void)
{
    uintptr_t th;
    ensure_sync();
    _setmode(0, _O_BINARY);
    th = _beginthreadex(NULL, 0, reader, NULL, 0, NULL);
    if (th == 0)
        return 0;
    CloseHandle((HANDLE)th);
    return 1;
}

char *dapq_pop(int wait, size_t *len)
{
    Msg *m;
    char *body = NULL;
    ensure_sync();
    EnterCriticalSection(&lock);
    while (wait && head == NULL && !ended)
        SleepConditionVariableCS(&ready, &lock, INFINITE);
    m = head;
    if (m) {
        head = m->next;
        if (head == NULL)
            tail = NULL;
        body = m->body;
        *len = m->len;
        qbytes -= m->len;
        qcount--;
        WakeConditionVariable(&space);
        free(m);
    }
    LeaveCriticalSection(&lock);
    return body;
}
