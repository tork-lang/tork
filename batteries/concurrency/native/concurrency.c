/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/* Concurrency battery, on stdlib Task (docs/batteries/concurrency.md). */
#include "tork_lib.h"
#include "tork_concurrency.h"

#if !defined(TORK_NO_TASK) && !defined(TORK_NO_LIB_BASE) && !defined(TORK_NO_LIB_TABLE)
void tork_concurrency_run(tk_State *L);

/* Called from Tork as N.f(...): argument 1 is the native table. A task
   parks with current(), which gives a reference to it, then suspend(); the
   reference goes to exactly one wake or wakeError. */

static int current(tk_State *L)
{
    int ref = tk_taskcurrent(L);
    if (ref == TK_NOREF)
        tkL_error(L, "attempt to suspend outside a task");
    tk_pushinteger(L, ref);
    return 1;
}

/* suspend(): returns the values wake passes. */
static int suspend(tk_State *L)
{
    return tk_yield(L, 0);
}

/* wake(ref, ...): resumes the task with the values; true when it was still
   waiting (not cancelled meanwhile). */
static int wake(tk_State *L)
{
    int ref = (int)tkL_checkinteger64(L, 2), n = tk_gettop(L) - 2;
    tk_pushboolean(L, tk_taskresume(L, ref, n));
    return 1;
}

/* wakeError(ref, err): raises err in the task; as wake. */
static int wakeerror(tk_State *L)
{
    int ref = (int)tkL_checkinteger64(L, 2);
    tk_settop(L, 3);
    tk_pushboolean(L, tk_taskfail(L, ref));
    return 1;
}

static const tkL_Reg native[] = {
    {"current", current},
    {"suspend", suspend},
    {"wake", wake},
    {"wakeError", wakeerror},
    {NULL, NULL},
};

static int load(tk_State *L)
{
    int ready;
    tk_State *main = tk_mainthread(L);
    if (main != L) tkL_checkstack(main, 2, "stack overflow");
    tk_pushthread(main); tk_getfenv(main, -1); tk_remove(main, -2);
    if (main != L) tk_xmove(main, L, 1);
    tk_rawgetfield(L, -1, "pcall"); ready = tk_isfunction(L, -1); tk_pop(L, 1);
    tk_rawgetfield(L, -1, "select"); ready = ready && tk_isfunction(L, -1); tk_pop(L, 1);
    tk_rawgetfield(L, -1, "Task"); ready = ready && tk_istable(L, -1); tk_pop(L, 2);
    ready = (tk_gettablemethods(L) == TK_TTABLE) && ready; tk_pop(L, 1);
    if (!ready) tkL_error(L, "Concurrency requires open Base, table and Task libraries");
    tk_createtable(L, 0, 8);
    tk_createtable(L, 0, 4);
    tkL_register(L, NULL, native);
    tork_concurrency_run(L);
    tk_pop(L, 1);
    return 1;
}
#else
static int load(tk_State *L)
{
    tkL_error(L, "Concurrency requires enabled Base, table and Task libraries");
    return 0;
}
#endif

void tork_open_concurrency(tk_State *L)
{
    tkL_registermodule(L, "Concurrency", load);
}
