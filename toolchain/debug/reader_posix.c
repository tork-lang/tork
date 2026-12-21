/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The Debug Adapter Protocol's reader (docs/toolchain/debug.md), the debugger's
** one platform file: a thread reads every message from standard input into
** a queue, so requests arrive while the program runs on the main thread;
** after each one it calls the wake function, which asks the program for an
** interrupt, under the lock that changes it (so never on a closed state).
** Only the main thread writes.
*/
#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "debug.h"

#define DAP_MAX_BODY (64u * 1024u * 1024u)
#define DAP_MAX_QBYTES (64u * 1024u * 1024u)
#define DAP_MAX_QMSGS 4096

typedef struct Msg {
    struct Msg *next;
    char *body;
    size_t len;
} Msg;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ready = PTHREAD_COND_INITIALIZER;
static pthread_cond_t space = PTHREAD_COND_INITIALIZER;
static Msg *head, *tail;
static size_t qbytes;
static int qcount;
static int ended;
static void (*wake)(void *arg);
static void *wakearg;

/* Standard input through its descriptor, buffered here: never through
   stdin's stream, whose lock this thread would hold while it waits, and
   which exit() takes to flush every stream (glibc), so the program could
   never end while a read is pending. */
static char in[4096];
static size_t inpos, inlen;

/* The next byte, or -1 at the end of input. */
static int nextbyte(void)
{
    if (inpos == inlen) {
        ssize_t n;
        do
            n = read(0, in, sizeof in);
        while (n < 0 && errno == EINTR);
        if (n <= 0)
            return -1;
        inpos = 0;
        inlen = (size_t)n;
    }
    return (unsigned char)in[inpos++];
}

/* A header line without its end, into line; 0 at the end of input. */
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

/* One Content-Length framed body, or NULL at the end of input. */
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

static void *reader(void *arg)
{
    (void)arg;
    for (;;) {
        size_t len = 0;
        char *body;
        Msg *m;
        pthread_mutex_lock(&lock);
        while ((qbytes >= DAP_MAX_QBYTES || qcount >= DAP_MAX_QMSGS) && !ended)
            pthread_cond_wait(&space, &lock);
        pthread_mutex_unlock(&lock);
        body = readbody(&len);
        m = body ? (Msg *)malloc(sizeof *m) : NULL;
        pthread_mutex_lock(&lock);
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
        pthread_cond_signal(&ready);
        if (wake)
            wake(wakearg);
        pthread_mutex_unlock(&lock);
        if (m == NULL)
            return NULL;
    }
}

void dapq_wake(void (*fn)(void *arg), void *arg)
{
    pthread_mutex_lock(&lock);
    wake = fn;
    wakearg = arg;
    pthread_mutex_unlock(&lock);
}

int dapq_start(void)
{
    pthread_t t;
    if (pthread_create(&t, NULL, reader, NULL) != 0)
        return 0;
    pthread_detach(t);
    return 1;
}

char *dapq_pop(int wait, size_t *len)
{
    Msg *m;
    char *body = NULL;
    pthread_mutex_lock(&lock);
    while (wait && head == NULL && !ended)
        pthread_cond_wait(&ready, &lock);
    m = head;
    if (m) {
        head = m->next;
        if (head == NULL)
            tail = NULL;
        body = m->body;
        *len = m->len;
        qbytes -= m->len;
        qcount--;
        pthread_cond_signal(&space);
        free(m);
    }
    pthread_mutex_unlock(&lock);
    return body;
}
