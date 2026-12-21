/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** tk_openlibs (docs/library/README.md) and the sandbox (docs/embedding/sandbox.md). Libraries are added as
** docs/library/README.md builds them.
*/
#include "tork_lib.h"
#include "tk_gc.h"
#include "tk_table.h"
#include "tk_vm.h"

void tk_openlibs(tk_State *L)
{
#ifndef TORK_NO_LIB_BASE
    tk_openbase(L);
#endif
#ifndef TORK_NO_LIB_COROUTINE
    tk_opencoroutine(L);
#endif
#ifndef TORK_NO_LIB_STRING
    tk_openstring(L);
#endif
#ifndef TORK_NO_LIB_TABLE
    tk_opentable(L);
#endif
#ifndef TORK_NO_LIB_BIT32
    tk_openbit32(L);
#endif
#ifndef TORK_NO_LIB_INTEGER
    tk_openinteger(L);
#endif
#ifndef TORK_NO_LIB_VECTOR
    tk_openvector(L);
#endif
#ifndef TORK_NO_LIB_BUFFER
    tk_openbuffer(L);
#endif
#ifndef TORK_NO_LIB_UTF8
    tk_openutf8(L);
#endif
#ifndef TORK_NO_LIB_OS
    tk_openos(L);
#endif
#ifndef TORK_NO_LIB_DEBUG
    tk_opendebug(L);
#endif
#ifndef TORK_NO_TASK
    tk_opentask(L);
#endif
    tki_gctenure(L);
}

/* Freezes the globals, every library table in them with its metatable,
   the string metatable and the table methods, and marks the globals a safe environment (docs/internals/tables.md). */
TKI_COLD void tk_sandbox(tk_State *L)
{
    tk_pushnil(L);
    while (tk_next(L, TK_GLOBALSINDEX)) {
        if (tk_istable(L, -1)) {
            tk_freeze(L, -1);
            /* Its metatable too, such as CancellationError's __call. */
            if (tk_getmetatable(L, -1)) {
                tk_freeze(L, -1);
                tk_pop(L, 1);
            }
        }
        tk_pop(L, 1);
    }
    {
        int t;
        for (t = 0; t <= TKI_TTHREAD; t++) {
            tki_Table *mt = L->g->typemt[t];
            if (mt != NULL) {
                const tk_Value *idx;
                mt->flags |= TKI_TF_READONLY;
                idx = tki_tgetstr(mt, L->g->tmname[TKI_TM_INDEX]);
                if (idx->tag == TKI_TTABLE)
                    tki_tabv(idx)->flags |= TKI_TF_READONLY;
            }
        }
    }
    if (tk_gettablemethods(L) == TK_TTABLE)
        tk_freeze(L, -1);
    tk_pop(L, 1);
    tk_pushvalue(L, TK_GLOBALSINDEX);
    tk_freeze(L, -1);
    tk_pop(L, 1);
    L->gt->flags |= TKI_TF_SAFEENV;
}

/* Gives T its own environment: writable, reading through to the frozen
   globals, and safe, so builtin caching stays on (docs/embedding/sandbox.md). */
void tk_sandboxthread(tk_State *T)
{
    tk_createtable(T, 0, 0);
    tk_createtable(T, 0, 1);
    tk_pushvalue(T, TK_GLOBALSINDEX);
    tk_setfield(T, -2, "__index");
    tk_freeze(T, -1);
    tk_setmetatable(T, -2);
    tk_replace(T, TK_GLOBALSINDEX);
    T->gt->flags |= TKI_TF_SAFEENV;
}
