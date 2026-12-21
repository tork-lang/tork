/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Testing battery, registration (docs/batteries/README.md) and the host's
** allocation counter. Everything else is Tork code (testing.tork).
*/
#include "tork.h"
#include "tork_lib.h"
#include "tork_testing.h"

#define COUNTER "Testing.allocated"

void tork_testing_run(tk_State *L);

static const tork_AllocCounter *counter(tk_State *L)
{
    const tork_AllocCounter *c;
    tk_getfield(L, TK_REGISTRYINDEX, COUNTER);
    c = (const tork_AllocCounter *)tk_tolightuserdata(L, -1, NULL);
    tk_pop(L, 1);
    return c;
}

/* countstart(): true when the host counts allocations. */
static int countstart(tk_State *L)
{
    const tork_AllocCounter *c = counter(L);
    if (c)
        c->start(L);
    tk_pushboolean(L, c != NULL);
    return 1;
}

/* countstop(): the bytes allocated since countstart. */
static int countstop(tk_State *L)
{
    const tork_AllocCounter *c = counter(L);
    if (c)
        tk_pushnumber(L, c->stop(L));
    else
        tk_pushnil(L);
    return 1;
}

void tork_testing_setcounter(tk_State *L, const tork_AllocCounter *c)
{
    tk_pushlightuserdata(L, (void *)(uintptr_t)c, 0);
    tk_setfield(L, TK_REGISTRYINDEX, COUNTER);
}

static int load(tk_State *L)
{
    if (!tkL_findmodule(L, "Math")) tkL_error(L, "Testing requires Math");
    tk_createtable(L, 0, 16); /* the module */
    tk_createtable(L, 0, 3);  /* the native functions */
    tk_pushvalue(L, -3); tk_setfield(L, -2, "Math");
    tk_pushcfunction(L, countstart, "countstart");
    tk_setfield(L, -2, "countstart");
    tk_pushcfunction(L, countstop, "countstop");
    tk_setfield(L, -2, "countstop");
    tork_testing_run(L);
    tk_pop(L, 1);
    return 1;
}

void tork_open_testing(tk_State *L)
{
    tkL_registermodule(L, "Testing", load);
}
