/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The coroutine library
** (docs/internals/threads.md, docs/library/README.md).
*/
#include "tork_lib.h"
#include "tk_gc.h"
#include "tk_vm.h"

#ifndef TORK_NO_LIB_COROUTINE

enum { CO_RUNNING, CO_SUSPENDED, CO_NORMAL, CO_DEAD };
static const char *const statnames[] = {"running", "suspended", "normal", "dead"};

/* tk_costatus, with both kinds of finished coroutine dead. */
static int costatus(tk_State *L, tk_State *co)
{
    static const unsigned char map[] = {CO_RUNNING, CO_SUSPENDED, CO_NORMAL, CO_DEAD, CO_DEAD};
    return map[tk_costatus(L, co)];
}

static tk_State *checkco(tk_State *L, int arg)
{
    const tk_Value *v = L->stack + L->ci->base + arg - 1;
    if (arg > tk_gettop(L) || v->tag != TKI_TTHREAD)
        tkL_typeerror(L, arg, "thread");
    return (tk_State *)(void *)v->u.obj;
}

static void pushthread(tk_State *L, tk_State *co)
{
    tki_setobj(L->top, co, TKI_TTHREAD);
    L->top++;
}

static void grow(tk_State *co, void *n)
{
    tki_growstack(co, *(int *)n);
}

/* Room for n more values on co. Growing it raises out of memory as an
   error of L, the running thread: co grows under its own protection, so its
   protected regions are unchanged when the growth fails. */
static int room(tk_State *L, tk_State *co, int n)
{
    if (n > TK_MAXCSTACK || (co->top - co->stack) + n > TKI_MAXSTACK)
        return 0;
    if (co->stacklast - co->top <= n) {
        int status = tki_protect(co, grow, &n);
        if (status != TK_OK)
            tki_throw(L, status);
    }
    return 1;
}

/* Moves the top n values of from onto to. */
static void move(tk_State *from, tk_State *to, int n)
{
    int i;
    tki_threadbarrier(to);
    for (i = 0; i < n; i++)
        to->top[i] = from->top[i - n];
    from->top -= n;
    to->top += n;
}

/* auxresume: co stopped at a break (tk_break). */
#define BROKE (-2)

/* A coroutine L resumed broke: the debugger hears of it, and L breaks too,
   so the host's resume returns (docs/embedding/c-api.md). */
static int broke(tk_State *L, tk_State *co)
{
    if (L->g->cb.debuginterrupt)
        tki_callhook(L, L->g->cb.debuginterrupt, co);
    return tk_break(L);
}

/* Resumes co with the top narg values of L. Returns the number of results
   moved onto L, BROKE, or -1 with the error or the message on top. */
static int auxresume(tk_State *L, tk_State *co, int narg)
{
    int status, nres;
    if (co->status != TK_YIELD) {
        int s = costatus(L, co);
        if (s != CO_SUSPENDED) {
            tk_pushfstring(L, "cannot resume %s coroutine", statnames[s]);
            return -1;
        }
    }
    if (narg) {
        if (!room(L, co, narg))
            tkL_error(L, "too many arguments to resume");
        move(L, co, narg);
    } else if (co->top - (co->stack + co->ci->base) > TK_MAXCSTACK) {
        tkL_error(L, "too many arguments to resume");
    }
    status = tk_resume(co, L, narg);
    if (status == TK_BREAK)
        return BROKE;
    if (status == TK_ERRABORT)
        tk_abort(L); /* no script catches it (docs/internals/threads.md) */
    if (status == TK_OK || status == TK_YIELD) {
        nres = tk_gettop(co);
        if (nres + 1 > TK_MINSTACK && !tk_checkstack(L, nres + 1))
            tkL_error(L, "too many results to resume");
        move(co, L, nres);
        return nres;
    }
    tk_checkstack(L, 2);
    move(co, L, 1);
    return -1;
}

static int co_create(tk_State *L)
{
    tk_State *co;
    tkL_checktype(L, 1, TK_TFUNCTION);
    tki_gccheck(L);
    co = tki_newthread(L);
    co->top[0] = L->stack[L->ci->base];
    co->top++;
    return 1;
}

static int co_resume(tk_State *L)
{
    tk_State *co = checkco(L, 1);
    int r = auxresume(L, co, tk_gettop(L) - 1);
    if (r == BROKE)
        return broke(L, co);
    if (r < 0) {
        tk_pushboolean(L, 0);
        tk_insert(L, -2);
        return 2;
    }
    tk_pushboolean(L, 1);
    tk_insert(L, -(r + 1));
    return r + 1;
}

static int auxwrap(tk_State *L)
{
    tki_CClosure *cl = (tki_CClosure *)tki_clv(L->stack + L->ci->func);
    int r = auxresume(L, (tk_State *)(void *)cl->up[0].u.obj, tk_gettop(L));
    if (r == BROKE)
        return broke(L, (tk_State *)(void *)cl->up[0].u.obj);
    if (r < 0) {
        /* A message gets the position of the call. */
        if (tk_type(L, -1) == TK_TSTRING) {
            tkL_where(L, 1);
            tk_insert(L, -2);
            tki_concat(L, 2);
        }
        tk_error(L);
    }
    return r;
}

static int co_wrap(tk_State *L)
{
    co_create(L);
    tk_pushcclosure(L, auxwrap, NULL, 1);
    return 1;
}

static int co_yield(tk_State *L)
{
    return tk_yield(L, tk_gettop(L));
}

static int co_running(tk_State *L)
{
    if (L == &L->g->mainthread)
        tk_pushnil(L); /* the main thread is not a coroutine */
    else
        pushthread(L, L);
    return 1;
}

static int co_status(tk_State *L)
{
    tk_pushstring(L, statnames[costatus(L, checkco(L, 1))]);
    return 1;
}

static int co_isyieldable(tk_State *L)
{
    tk_pushboolean(L, tk_isyieldable(L));
    return 1;
}

static int co_close(tk_State *L)
{
    tk_State *co = checkco(L, 1);
    int s = costatus(L, co);
    if (s != CO_DEAD && s != CO_SUSPENDED)
        tkL_error(L, "cannot close %s coroutine", statnames[s]);
    if (co->status == TK_OK || co->status == TK_YIELD) {
        tk_pushboolean(L, 1);
        tki_resetthread(co);
        return 1;
    }
    tk_pushboolean(L, 0);
    if (co->status == TK_ERRMEM)
        tk_pushstring(L, "not enough memory");
    else if (co->status == TK_ERRERR)
        tk_pushstring(L, "error in error handling");
    else if (co->top > co->stack + co->ci->base)
        move(co, L, 1);
    else
        tk_pushnil(L);
    tki_resetthread(co);
    return 2;
}

static const tkL_Reg colib[] = {
    {"close", co_close},
    {"create", co_create},
    {"isYieldable", co_isyieldable},
    {"resume", co_resume},
    {"running", co_running},
    {"status", co_status},
    {"wrap", co_wrap},
    {"yield", co_yield},
    {NULL, NULL}
};

int tk_opencoroutine(tk_State *L)
{
    tk_createtable(L, 0, 8);
    tkL_register(L, NULL, colib);
    tk_setglobal(L, "Coroutine");
    return 0;
}

#endif
