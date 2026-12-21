/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/* Battery ownership and embedded-bytecode loading, also without the compiler
   and with disabled prerequisites. Built by tests/libtork/dist.py. */
#include <stdio.h>
#include <stdlib.h>
#include "tork_lib.h"
#include "tork_math.h"
#include "tork_concurrency.h"
#include "tork_foundation.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
static int mathmodule(tk_State *L) { CHECK(tkL_findmodule(L, "Math")); return 1; }
static int concurrencymodule(tk_State *L) { CHECK(tkL_findmodule(L, "Concurrency")); return 1; }
static int foundationmodule(tk_State *L) { CHECK(tkL_findmodule(L, "Foundation")); return 1; }

int main(void)
{
    tk_State *L = tkL_newstate();
    int status;
    CHECK(L); tk_openlibs(L);
    CHECK(tk_getglobal(L, "Math") == TK_TNIL); tk_pop(L, 1);
    CHECK(tk_getglobal(L, "Concurrency") == TK_TNIL); tk_pop(L, 1);
    CHECK(!tkL_findmodule(L, "Math") && !tkL_findmodule(L, "Concurrency"));
    tork_open_math(L); tork_open_concurrency(L); tork_open_foundation(L);
    tkL_openrequire(L); tk_sandbox(L);
    tk_pushcfunction(L, mathmodule, "Math.import");
    status = tk_pcall(L, 0, 1, 0);
#ifdef TORK_NO_LIB_MATH
    CHECK(status == TK_ERRRUN); tk_pop(L, 1);
#else
    {
        const void *module;
        CHECK(status == TK_OK); module = tk_topointer(L, -1);
        tk_getfield(L, -1, "Matrix"); tk_call(L, 0, 1);
        CHECK(tk_userdatatag(L, -1) == TORK_MATH_UTAG + 2); tk_pop(L, 1);
        tk_getfield(L, -1, "Easing"); tk_getfield(L, -1, "inQuad");
        tk_pushvalue(L, -2); tk_pushnumber(L, 0.5); tk_call(L, 2, 1);
        CHECK(tk_tonumber(L, -1) == 0.25); tk_pop(L, 2);
        tork_open_math(L); CHECK(tkL_findmodule(L, "Math"));
        CHECK(tk_topointer(L, -1) == module); tk_pop(L, 2);
    }
#endif
    tk_pushcfunction(L, foundationmodule, "Foundation.import");
    status = tk_pcall(L, 0, 1, 0);
#ifdef TORK_NO_LIB_MATH
    CHECK(status == TK_ERRRUN);
#else
    CHECK(status == TK_OK);
#endif
    tk_pop(L, 1);
    tk_pushcfunction(L, concurrencymodule, "Concurrency.import");
    status = tk_pcall(L, 0, 1, 0);
#if defined(TORK_NO_TASK) || defined(TORK_NO_LIB_BASE) || defined(TORK_NO_LIB_TABLE)
    CHECK(status == TK_ERRRUN);
#else
    CHECK(status == TK_OK);
    tk_getfield(L, -1, "Channel"); tk_pushnumber(L, 1); tk_call(L, 1, 1);
    tk_getfield(L, -1, "trySend"); tk_pushvalue(L, -2); tk_pushnumber(L, 9); tk_call(L, 2, 1);
    CHECK(tk_toboolean(L, -1)); tk_pop(L, 1);
    tk_getfield(L, -1, "tryReceive"); tk_pushvalue(L, -2); tk_call(L, 1, 1);
    CHECK(tk_tonumber(L, -1) == 9); tk_pop(L, 2);
#endif
    tk_pop(L, 1);
    CHECK(tk_getglobal(L, "Math") == TK_TNIL); tk_pop(L, 1);
    CHECK(tk_getglobal(L, "Concurrency") == TK_TNIL); tk_pop(L, 1);
    tk_close(L);
    puts("battery modules passed");
    return 0;
}
