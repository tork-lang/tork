/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The task scheduler
** (docs/library/task.md, docs/language/concurrency.md): a ready queue, a timer heap and one record per task,
** over coroutines. The host owns time and drives it with tk_taskstep.
**
** The state hangs off the global state (g->tasks), a table whose array part
** holds the C counters (a userdata), the queue and the heap (tables used as
** arrays), the record metatable, the error handler, the running task and
** CancellationError. A task record is a frozen table of NSLOT array slots.
** A task waits for one task at a time: Task.await(a, b) waits for a, then
** b, so waiters form a list through the records and no suspension
** allocates.
*/
#include <stdio.h>

#include "tork_lib.h"
#include "tk_gc.h"
#include "tk_table.h"
#include "tk_vm.h"
#include "tklib_builtins.h"

#ifndef TORK_NO_TASK

static const char task_namespace_key = 0;

/* Record slots. */
enum {
    R_THREAD,  /* the coroutine */
    R_STATE,   /* packed: the ST_* status, the cancel flag, the values for the next resume */
    R_WAITERS, /* first task waiting for this one */
    R_NEXT,    /* next task waiting for the same one */
    R_WAKE,    /* sleeping: when it is due */
    R_START,   /* sleeping: when it started */
    R_AUX,     /* sleeping: heap position; waiting: the task waited for */
    NSLOT
};

enum { ST_QUEUED, ST_RUNNING, ST_WAITING, ST_SLEEPING, ST_HOST, ST_DONE, ST_FAILED, ST_CANCELLED };

/* State slots. */
enum { S_SCHED, S_QUEUE, S_HEAP, S_META, S_HANDLER, S_CURRENT, S_CANCELTYPE, S_CANCELERR, NSTATE };

typedef struct Sched {
    uint32_t qhead, qn; /* ring buffer: first slot and count; the capacity is the queue's asize */
    uint32_t hn;        /* timers on the heap */
    uint32_t nlive;     /* tasks not finished */
    double now;         /* the time of the last step */
} Sched;

#define QMIN 16

static void setup(tk_State *L, tki_Table *S);
static int defaulthandler(tk_State *L);

static tki_Table *state(tk_State *L)
{
    return L->g->tasks.tag == TKI_TTABLE ? tki_tabv(&L->g->tasks) : NULL;
}

static Sched *sched(tki_Table *S)
{
    return (Sched *)tki_uddata(tki_udv(&S->array[S_SCHED]));
}

#define slot(t, i) (&(t)->array[i])
#define rec(v) ((v)->tag == TKI_TTABLE ? tki_tabv(v) : NULL)
#define thread(R) ((tk_State *)(void *)(R)->array[R_THREAD].u.obj)
/* R_STATE: status in bits 0-2, cancel() was called in bit 3, and from
   bit 4 the values waiting on the thread's stack for the next resume, plus
   one (0 for an error to raise there). */
#define packed(R) ((uint32_t)(R)->array[R_STATE].u.num)
#define status(R) ((int)(packed(R) & 7))
#define cancelled(R) ((packed(R) & 8) != 0)
#define nargs(R) ((int)(packed(R) >> 4) - 1)

static void setrecord(tki_Table *R, int st, int cancel, int n)
{
    tki_setnum(&R->array[R_STATE], (double)((uint32_t)st | (cancel ? 8u : 0u) | ((uint32_t)(n + 1) << 4)));
}

#define setstatus(R, st) setrecord(R, st, cancelled(R), nargs(R))
#define num(R, i) ((R)->array[i].u.num)

static void setslot(tk_State *L, tki_Table *t, int i, const tk_Value *v)
{
    t->array[i] = *v;
    tki_barriert(L->g, t, v);
}

static void setrec(tk_State *L, tki_Table *t, int i, tki_Table *R)
{
    tk_Value v;
    if (R)
        tki_settab(&v, R);
    else
        tki_setnil(&v);
    setslot(L, t, i, &v);
}

static void setnum(tki_Table *R, int i, double n)
{
    tki_setnum(&R->array[i], n);
}

/* Is the value at idx a task record made by this scheduler? */
static tki_Table *totask(tk_State *L, int idx)
{
    tki_Table *S = state(L), *R;
    const tk_Value *v;
    if (S == NULL || tk_type(L, idx) != TK_TTABLE)
        return NULL;
    v = L->stack + L->ci->base + tk_absindex(L, idx) - 1;
    R = tki_tabv(v);
    if (R->meta == NULL || R->meta != rec(slot(S, S_META)) ||
        R->asize != 0 || R->acount != NSLOT || R->array == NULL ||
        R->array[R_THREAD].tag != TKI_TTHREAD)
        return NULL;
    return R;
}

static tki_Table *checktask(tk_State *L, int arg)
{
    tki_Table *R = totask(L, arg);
    if (R == NULL)
        tkL_typeerror(L, arg, "task");
    return R;
}

/* ---- Moving values between threads. ---- */

static void grow(tk_State *co, void *n)
{
    tki_growstack(co, *(int *)n);
}

/* Room for n more values on co; out of memory is an error of L. co grows
   under its own protection, so its protected regions are unchanged when
   the growth fails. */
static void room(tk_State *L, tk_State *co, int n)
{
    if (co->stacklast - co->top <= n) {
        int status = tki_protect(co, grow, &n);
        if (status != TK_OK)
            tki_throw(L, status);
    }
}

/* Pushes copies of the n values at from (on L's stack) onto to, another
   thread. */
static void copyto(tk_State *L, tk_State *to, const tk_Value *from, int n)
{
    int i;
    room(L, to, n);
    tki_threadbarrier(to);
    for (i = 0; i < n; i++)
        to->top[i] = from[i];
    to->top += n;
}

/* ---- Queue and heap. ---- */

static void enqueue(tk_State *L, tki_Table *S, tki_Table *R, int nargs)
{
    Sched *s = sched(S);
    tki_Table *Q = rec(slot(S, S_QUEUE));
    uint32_t cap = Q->asize, i;
    tk_Value v;
    if (s->qn == cap) {
        uint32_t ncap = cap ? cap * 2 : QMIN;
        tki_resize(L, Q, ncap, 0);
        /* The wrapped part moves after the old end. */
        for (i = 0; i < s->qhead && s->qn; i++) {
            Q->array[cap + i] = Q->array[i];
            tki_setnil(&Q->array[i]);
        }
        cap = ncap;
        if (s->qn == 0)
            s->qhead = 0;
    }
    setrecord(R, ST_QUEUED, cancelled(R), nargs);
    tki_settab(&v, R);
    i = s->qhead + s->qn;
    setslot(L, Q, (int)(i >= cap ? i - cap : i), &v);
    s->qn++;
}

static tki_Table *dequeue(tki_Table *S)
{
    Sched *s = sched(S);
    tki_Table *Q = rec(slot(S, S_QUEUE));
    tki_Table *R = rec(&Q->array[s->qhead]);
    tki_setnil(&Q->array[s->qhead]);
    s->qhead = s->qhead + 1 == Q->asize ? 0 : s->qhead + 1;
    s->qn--;
    return R;
}

#define wake(H, i) num(tki_tabv(&(H)->array[i]), R_WAKE)

static void heapset(tk_State *L, tki_Table *H, uint32_t i, tki_Table *R)
{
    setrec(L, H, (int)i, R);
    setnum(R, R_AUX, i);
}

static void siftup(tk_State *L, tki_Table *H, uint32_t i)
{
    tki_Table *R = tki_tabv(&H->array[i]);
    double w = num(R, R_WAKE);
    while (i > 0) {
        uint32_t p = (i - 1) / 2;
        if (wake(H, p) <= w)
            break;
        heapset(L, H, i, tki_tabv(&H->array[p]));
        i = p;
    }
    heapset(L, H, i, R);
}

static void siftdown(tk_State *L, tki_Table *H, uint32_t i, uint32_t n)
{
    tki_Table *R = tki_tabv(&H->array[i]);
    double w = num(R, R_WAKE);
    for (;;) {
        uint32_t c = 2 * i + 1;
        if (c >= n)
            break;
        if (c + 1 < n && wake(H, c + 1) < wake(H, c))
            c++;
        if (w <= wake(H, c))
            break;
        heapset(L, H, i, tki_tabv(&H->array[c]));
        i = c;
    }
    heapset(L, H, i, R);
}

static void heappush(tk_State *L, tki_Table *S, tki_Table *R, double when)
{
    Sched *s = sched(S);
    tki_Table *H = rec(slot(S, S_HEAP));
    if (s->hn == H->asize)
        tki_resize(L, H, H->asize ? H->asize * 2 : QMIN, 0);
    setnum(R, R_WAKE, when);
    setstatus(R, ST_SLEEPING);
    heapset(L, H, s->hn, R);
    siftup(L, H, s->hn++);
}

/* Takes the timer at position i off the heap. */
static void heapremove(tk_State *L, tki_Table *S, uint32_t i)
{
    Sched *s = sched(S);
    tki_Table *H = rec(slot(S, S_HEAP));
    uint32_t last;
    if (i >= s->hn)
        return;
    last = --s->hn;
    if (i != last) {
        tki_Table *M = tki_tabv(&H->array[last]);
        heapset(L, H, i, M);
        siftdown(L, H, i, s->hn);
        siftup(L, H, (uint32_t)num(M, R_AUX));
    }
    tki_setnil(&H->array[last]);
}

/* ---- Running tasks. ---- */

static tki_Table *current(tk_State *L, tki_Table *S)
{
    tki_Table *R = rec(slot(S, S_CURRENT));
    return R && thread(R) == L ? R : NULL;
}

/* The running task, for a function that suspends it. */
static tki_Table *mustcurrent(tk_State *L)
{
    tki_Table *S = state(L), *R = S ? current(L, S) : NULL;
    if (R == NULL)
        tkL_error(L, "attempt to suspend outside a task");
    return R;
}

/* Puts a cancelled task that is not running back on the queue, where it is
   closed (docs/library/task.md). */
static void wakecancelled(tk_State *L, tki_Table *S, tki_Table *R)
{
    switch (status(R)) {
    case ST_SLEEPING:
        heapremove(L, S, (uint32_t)num(R, R_AUX));
        break;
    case ST_WAITING: {
        tki_Table *T = rec(slot(R, R_AUX)), *p;
        if (rec(slot(T, R_WAITERS)) == R) {
            setslot(L, T, R_WAITERS, slot(R, R_NEXT));
        } else {
            for (p = rec(slot(T, R_WAITERS)); p && rec(slot(p, R_NEXT)) != R; p = rec(slot(p, R_NEXT)))
                ;
            if (p)
                setslot(L, p, R_NEXT, slot(R, R_NEXT));
        }
        tki_setnil(slot(R, R_NEXT));
        tki_setnil(slot(R, R_AUX));
        break;
    }
    case ST_HOST:
        break;
    default:
        return; /* queued, running or finished */
    }
    enqueue(L, S, R, 0);
}

static void reporterror(tk_State *L, tki_Table *S, tki_Table *R)
{
    tk_State *T = thread(R);
    tki_checkstack(L, 3);
    if (tki_isnil(slot(S, S_HANDLER)))
        tk_pushcfunction(L, defaulthandler, "taskerror");
    else
        *L->top++ = *slot(S, S_HANDLER);
    if (T->top > T->stack)
        *L->top++ = T->top[-1];
    else
        tki_setnil(L->top++);
    tki_settab(L->top++, R);
    if (tk_pcall(L, 2, 0, TK_NOHANDLER) != TK_OK)
        tk_pop(L, 1);
}

/* A task finished: its waiters go back on the queue. A failure nobody
   waits for goes to the error handler. */
static void finish(tk_State *L, tki_Table *S, tki_Table *R, int st)
{
    tki_Table *W = rec(slot(R, R_WAITERS));
    setstatus(R, st);
    sched(S)->nlive--;
    if (W == NULL && st == ST_FAILED) {
        reporterror(L, S, R);
        return;
    }
    /* Each waiter is on the queue before its link is cleared, so the rest
       stay reachable while the queue grows. */
    while (W) {
        tki_Table *next = rec(slot(W, R_NEXT));
        enqueue(L, S, W, 0);
        tki_setnil(slot(W, R_NEXT));
        tki_setnil(slot(W, R_AUX));
        W = next;
    }
    tki_setnil(slot(R, R_WAITERS));
}

/* Resumes a queued task until it suspends or ends; R is on L's stack. */
static void run(tk_State *L, tki_Table *S, tki_Table *R)
{
    tk_State *T = thread(R);
    int n = nargs(R), st;
    tk_Value prev;
    if (cancelled(R)) {
        tki_resetthread(T);
        finish(L, S, R, ST_CANCELLED);
        return;
    }
    prev = *slot(S, S_CURRENT);
    setrec(L, S, S_CURRENT, R);
    setstatus(R, ST_RUNNING);
    st = n < 0 ? tki_resumeerror(T, L) : tk_resume(T, L, n);
    setslot(L, S, S_CURRENT, &prev);
    if (st == TK_YIELD || st == TK_BREAK) {
        T->top = T->stack + T->ci->base; /* what it yielded is not used */
        if (status(R) == ST_RUNNING)
            setstatus(R, ST_HOST); /* a host operation, or a bare yield */
        if (cancelled(R))
            wakecancelled(L, S, R);
    } else if (st == TK_ERRABORT) {
        /* Stopped by the host: it ends cancelled (docs/library/task.md). */
        tki_resetthread(T);
        finish(L, S, R, ST_CANCELLED);
    } else {
        finish(L, S, R, st == TK_OK ? ST_DONE : ST_FAILED);
    }
}

/* A new task running f (at L's index fidx) with the nargs values after it;
   pushes and returns its opaque frozen record. */
static tki_Table *newtask(tk_State *L, int fidx, int nargs)
{
    tki_Table *S = state(L), *R;
    tk_State *T;
    tk_Value v;
    int i;
    if (tki_isnil(slot(S, S_SCHED)))
        setup(L, S);
    tki_gccheck(L);
    T = tki_newthread(L);
    copyto(L, T, L->stack + L->ci->base + fidx - 1, nargs + 1);
    tki_checkstack(L, 1);
    R = tki_newtable(L, NSLOT, 0);
    tki_settab(L->top, R);
    L->top++;
    for (i = 0; i < NSLOT; i++)
        tki_setnil(&R->array[i]);
    /* Hide the internal slots from all script/API table accesses (asize = 0,
       acount = NSLOT); GC and tki_freetable still trace and free array[0..NSLOT-1]. */
    R->acount = NSLOT;
    R->asize = 0;
    /* A table made late in a cycle is black: stores take the barrier. */
    tki_setobj(&v, T, TKI_TTHREAD);
    setslot(L, R, R_THREAD, &v);
    setrecord(R, ST_QUEUED, 0, nargs);
    R->meta = rec(slot(S, S_META));
    tki_barrierobj(L->g, &R->h, &R->meta->h);
    R->flags |= TKI_TF_READONLY;
    tk_remove(L, -2); /* the coroutine, now held by R */
    sched(S)->nlive++;
    return R;
}

static tki_Table *taskfunc(tk_State *L)
{
    tkL_checktype(L, 1, TK_TFUNCTION);
    return newtask(L, 1, tk_gettop(L) - 1);
}

/* ---- The library. ---- */

static int task_spawn(tk_State *L)
{
    tki_Table *R = taskfunc(L);
    run(L, state(L), R);
    return 1;
}

static int task_defer(tk_State *L)
{
    tki_Table *R = taskfunc(L);
    enqueue(L, state(L), R, nargs(R));
    return 1;
}

static int task_delay(tk_State *L)
{
    double d = tkL_checknumber(L, 1);
    tki_Table *S = state(L), *R;
    tkL_argcheck(L, d == d, 1, "delay must not be NaN");
    tkL_checktype(L, 2, TK_TFUNCTION);
    R = newtask(L, 2, tk_gettop(L) - 2);
    heappush(L, S, R, sched(S)->now + d);
    return 1;
}

static int sleepk(tk_State *L, int status)
{
    tki_Table *S = state(L), *R = current(L, S);
    (void)status;
    tk_pushnumber(L, R ? sched(S)->now - num(R, R_START) : 0);
    return 1;
}

TKI_NOINLINE TKI_COLD static void checkyield(tk_State *L)
{
    if (!tk_isyieldable(L))
        tkL_error(L, "attempt to yield across metamethod/C-call boundary");
}

static int task_sleep(tk_State *L)
{
    double d = tkL_optnumber(L, 1, 0);
    tki_Table *R = mustcurrent(L), *S = state(L);
    tkL_argcheck(L, d == d, 1, "delay must not be NaN");
    checkyield(L);
    setnum(R, R_START, sched(S)->now);
    setrecord(R, status(R), cancelled(R), 0);
    heappush(L, S, R, sched(S)->now + d);
    return tk_yield(L, 0);
}

static int task_yield(tk_State *L)
{
    tki_Table *R = mustcurrent(L);
    checkyield(L);
    enqueue(L, state(L), R, 0);
    return tk_yield(L, 0);
}

static int task_cancel(tk_State *L)
{
    tki_Table *R = checktask(L, 1);
    int st = status(R);
    if (st >= ST_DONE)
        return 0;
    setrecord(R, st, 1, nargs(R));
    if (st != ST_RUNNING)
        wakecancelled(L, state(L), R);
    return 0;
}

static int task_iscancelled(tk_State *L)
{
    tki_Table *S = state(L), *R = S ? current(L, S) : NULL;
    tk_pushboolean(L, R && cancelled(R));
    return 1;
}

/* Waits for each task in turn, then returns all their results, or raises
   the first failure in argument order (docs/language/concurrency.md). */
static int awaitk(tk_State *L, int status)
{
    int n = tk_gettop(L), i, total = 0;
    (void)status;
    for (i = 1; i <= n; i++) {
        tki_Table *R = checktask(L, i);
        if (status(R) < ST_DONE) {
            tki_Table *W = mustcurrent(L);
            if (W == R)
                tkL_error(L, "a task cannot await itself");
            checkyield(L);
            setslot(L, W, R_NEXT, slot(R, R_WAITERS));
            setrec(L, R, R_WAITERS, W);
            setrec(L, W, R_AUX, R);
            setstatus(W, ST_WAITING);
            return tk_yield(L, 0);
        }
    }
    for (i = 1; i <= n; i++) {
        tki_Table *R = checktask(L, i);
        tk_State *T = thread(R);
        ptrdiff_t k;
        if (status(R) == ST_FAILED) {
            tki_checkstack(L, 1);
            if (T->top > T->stack)
                *L->top++ = T->top[-1];
            else
                tki_setnil(L->top++);
            tk_error(L);
        }
        if (status(R) == ST_CANCELLED) {
            tki_checkstack(L, 1);
            *L->top++ = *slot(state(L), S_CANCELERR);
            tk_error(L);
        }
        k = T->top - (T->stack + T->ci->base);
        if (k < 0 || k > (ptrdiff_t)(TK_MAXCSTACK - total))
            tkL_error(L, "too many results to await");
        total += (int)k;
    }
    if (!tk_checkstack(L, total))
        tkL_error(L, "too many results to await");
    for (i = 1; i <= n; i++) {
        tk_State *T = thread(checktask(L, i));
        int k = (int)(T->top - (T->stack + T->ci->base));
        if (k > 0) {
            memcpy(L->top, T->stack + T->ci->base, (size_t)k * sizeof(tk_Value));
            L->top += k;
        }
    }
    return total;
}

static int task_await(tk_State *L)
{
    return awaitk(L, TK_OK);
}

static int canceltostring(tk_State *L)
{
    tk_pushstring(L, "CancellationError");
    return 1;
}

/* CancellationError(): a new frozen instance. */
static int cancelnew(tk_State *L)
{
    tk_newtable(L);
    tk_pushvalue(L, 1);
    tk_setmetatable(L, -2);
    tk_freeze(L, -1);
    return 1;
}

static int defaulthandler(tk_State *L)
{
    const char *msg = tkL_tolstring(L, 1, NULL);
    fprintf(stderr, "task error: %s\n", msg);
    fflush(stderr);
    return 0;
}

static int task_call(tk_State *L)
{
    tk_remove(L, 1);
    return task_defer(L);
}

static const tkL_Reg tasklib[] = {
    {"delay", task_delay},
    {"isCancelled", task_iscancelled},
    {"spawn", task_spawn},
    {"yield", task_yield},
    {NULL, NULL}
};

/* The scheduler's parts, made with the first task, so opening the library
   costs a state little (R1). */
static void setup(tk_State *L, tki_Table *S)
{
    Sched *s;
    tki_checkstack(L, 4);
    tki_settab(L->top, S);
    L->top++;
    s = (Sched *)tk_newuserdata(L, sizeof(Sched));
    memset(s, 0, sizeof *s);
    tk_rawseti(L, -2, S_SCHED + 1);
    tk_createtable(L, QMIN, 0);
    tk_rawseti(L, -2, S_QUEUE + 1);
    tk_createtable(L, QMIN, 0);
    tk_rawseti(L, -2, S_HEAP + 1);
    /* The record metatable: t.cancel(); protected, so only newtask makes
       records (docs/library/task.md). */
    tk_createtable(L, 0, 2);
    tk_pushstring(L, "task");
    tk_setfield(L, -2, "__metatable");
    tk_createtable(L, 0, 1);
    tk_pushcfunction(L, task_cancel, "cancel");
    tk_setfield(L, -2, "cancel");
    tk_freeze(L, -1);
    tk_setfield(L, -2, "__index");
    tk_freeze(L, -1);
    tk_rawseti(L, -2, S_META + 1);
    /* The error a cancelled task's waiters get. */
    tk_rawgeti(L, -1, S_CANCELTYPE + 1);
    tk_call(L, 0, 1);
    tk_rawseti(L, -2, S_CANCELERR + 1);
    tk_pop(L, 1);
}

int tk_opentask(tk_State *L)
{
    tki_Table *S;
    int i;
    if (tk_rawgetp(L, TK_REGISTRYINDEX, (void *)&task_namespace_key) == TK_TTABLE) {
        tk_pop(L, 1);
        return 0;
    }
    tk_pop(L, 1);
    tk_pushboolean(L, 0); tk_rawsetp(L, TK_REGISTRYINDEX, (void *)&task_namespace_key);
    tk_createtable(L, NSTATE, 0);
    S = tki_tabv(L->top - 1);
    for (i = 0; i < NSTATE; i++)
        tki_setnil(&S->array[i]);
    tki_settab(&L->g->tasks, S);
    /* CancellationError, a type table (docs/language/concurrency.md). */
    tk_createtable(L, 0, 2);
    tk_pushvalue(L, -1);
    tk_setfield(L, -2, "__index");
    tk_pushcfunction(L, canceltostring, "__tostring");
    tk_setfield(L, -2, "__tostring");
    tk_createtable(L, 0, 1);
    tk_pushcfunction(L, cancelnew, "CancellationError");
    tk_setfield(L, -2, "__call");
    tk_setmetatable(L, -2);
    tk_pushvalue(L, -1);
    tk_rawseti(L, -3, S_CANCELTYPE + 1);
    tk_pushvalue(L, -1);
    tk_setglobal(L, "CancellationError");
    /* The callable namespace; scheduling itself is unchanged. */
    tk_createtable(L, 0, 6);
    tkL_register(L, NULL, tasklib);
    tk_pushcclosurek(L, task_await, "await", 0, awaitk);
    tk_setfield(L, -2, "await");
    tk_pushcclosurek(L, task_sleep, "sleep", 0, sleepk);
    tk_setfield(L, -2, "sleep");
    tk_remove(L, -2); /* CancellationError remains only the global type. */
    tk_createtable(L, 0, 1);
    tk_pushcfunction(L, task_call, "Task");
    tk_setfield(L, -2, "__call");
    tk_setmetatable(L, -2);
    tk_pushvalue(L, -1);
    tk_setglobal(L, "Task");
    tk_rawsetp(L, TK_REGISTRYINDEX, (void *)&task_namespace_key);
    tk_pop(L, 1); /* the state table */
    return 0;
}

/* ---- Host API (docs/library/task.md, docs/embedding/c-api.md). ---- */

int tk_taskstep(tk_State *L, double now, double budget)
{
    tki_Table *S = state(L), *H;
    Sched *s;
    uint32_t n;
    double t0;
    if (S == NULL || tki_isnil(slot(S, S_SCHED)))
        return 0;
    s = sched(S);
    H = rec(slot(S, S_HEAP));
    if (now > s->now)
        s->now = now;
    tki_checkstack(L, 1);
    while (s->hn && wake(H, 0) <= s->now) {
        tki_Table *R = tki_tabv(&H->array[0]);
        tki_settab(L->top, R); /* reachable while the queue grows */
        L->top++;
        heapremove(L, S, 0);
        enqueue(L, S, R, nargs(R));
        L->top--;
    }
    t0 = budget > 0 ? tk_clock(L) : 0;
    /* The tasks ready now; those queued meanwhile wait for the next step
       (docs/library/task.md). */
    for (n = s->qn; n > 0 && s->qn > 0; n--) {
        tki_Table *R;
        tki_checkstack(L, 1);
        R = dequeue(S);
        tki_settab(L->top, R);
        L->top++;
        run(L, S, R);
        tk_pop(L, 1);
        if (budget > 0 && tk_clock(L) - t0 >= budget)
            break;
    }
    return (int)s->nlive;
}

double tk_tasknext(tk_State *L)
{
    tki_Table *S = state(L);
    Sched *s;
    double d;
    if (S == NULL || tki_isnil(slot(S, S_SCHED)))
        return -1;
    s = sched(S);
    if (s->qn)
        return 0;
    if (s->hn == 0)
        return -1;
    d = wake(rec(slot(S, S_HEAP)), 0) - s->now;
    return d > 0 ? d : 0;
}

int tk_taskcurrent(tk_State *L)
{
    tki_Table *S = state(L), *R = S ? current(L, S) : NULL;
    int ref;
    if (R == NULL)
        return TK_NOREF;
    tki_checkstack(L, 1);
    tki_settab(L->top++, R);
    ref = tk_ref(L, -1);
    tk_pop(L, 1);
    return ref;
}

/* The record of a reference from tk_taskcurrent, pushed, and the
   reference released; NULL when it is not one. */
static tki_Table *takeref(tk_State *L, int ref)
{
    tki_Table *R;
    tk_getref(L, ref);
    tk_unref(L, ref);
    R = totask(L, -1);
    return R;
}

/* 1 when the task was waiting for the host and is queued; 0 when it is
   not (cancelled meanwhile), and the values are dropped. */
static int wakehost(tk_State *L, int ref, int n, int err)
{
    tki_Table *R = takeref(L, ref);
    tki_Table *S = state(L);
    int woken = R && status(R) == ST_HOST;
    if (woken) {
        copyto(L, thread(R), L->top - 1 - n, n);
        enqueue(L, S, R, err ? -1 : n);
    }
    tk_pop(L, n + 1);
    return woken;
}

int tk_taskresume(tk_State *L, int task, int nresults)
{
    return wakehost(L, task, nresults, 0);
}

int tk_taskfail(tk_State *L, int task)
{
    return wakehost(L, task, 1, 1);
}

void tk_settaskerror(tk_State *L, tk_CFunction handler)
{
    tki_Table *S = state(L);
    if (S == NULL)
        return;
    if (handler == NULL) {
        tki_setnil(slot(S, S_HANDLER));
        return;
    }
    tk_pushcfunction(L, handler, "taskerror");
    setslot(L, S, S_HANDLER, L->top - 1);
    tk_pop(L, 1);
}

#endif
