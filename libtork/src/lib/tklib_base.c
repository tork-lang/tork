/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Base library
** (docs/library/README.md).
*/
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>

#include "tork_lib.h"
#include "tk_gc.h"
#include "tk_string.h"
#include "tk_table.h"
#include "tk_vm.h"
#include "tklib_builtins.h"

#ifndef TORK_NO_LIB_BASE

TKI_COLD static int b_print(tk_State *L)
{
    int n = tk_gettop(L), i;
    for (i = 1; i <= n; i++) {
        size_t len;
        const char *s = tkL_tolstring(L, i, &len);
        if (i > 1)
            fputc('\t', stdout);
        fwrite(s, 1, len, stdout);
        tk_pop(L, 1);
    }
    fputc('\n', stdout);
    return 0;
}

TKI_COLD static int b_error(tk_State *L)
{
    int level = tkL_optint(L, 2, 1);
    tk_settop(L, 1);
    if (tk_type(L, 1) == TK_TSTRING && level > 0) {
        tkL_where(L, level);
        tk_insert(L, 1);
        tki_concat(L, 2);
    }
    tk_error(L);
    return 0;
}

TKI_COLD static int b_assert(tk_State *L)
{
    tkL_checkany(L, 1);
    if (!tk_toboolean(L, 1))
        tkL_error(L, "%s", tkL_optstring(L, 2, "assertion failed!"));
    return tk_gettop(L);
}

/* pcall and xpcall can be crossed by a yield (docs/internals/threads.md): the
   continuation finishes them after the resume, with the results from the
   function's slot on, or with the error on top. */
static int pcallcont(tk_State *L, int status)
{
    if (status == TK_OK) {
        tkL_checkstack(L, 1, "stack overflow");
        tk_pushboolean(L, 1);
        tk_insert(L, 1);
        return tk_gettop(L);
    }
    tk_pushboolean(L, 0);
    tk_insert(L, -2);
    return 2;
}

static int b_pcall(tk_State *L)
{
    int status;
    tkL_checkany(L, 1);
    status = tki_pcallk(L, tk_gettop(L) - 1, TK_MULTRET, TK_NOHANDLER);
    if (status == TK_YIELD)
        return -1;
    return pcallcont(L, status);
}

static int xpcallcont(tk_State *L, int status)
{
    if (status == TK_OK) {
        tk_pushboolean(L, 1);
        tk_replace(L, 1);
        return tk_gettop(L);
    }
    tk_pushboolean(L, 0);
    tk_insert(L, -2);
    return 2;
}

static int b_xpcall(tk_State *L)
{
    int status;
    tkL_checktype(L, 2, TK_TFUNCTION);
    /* f, handler, args -> handler, f, args */
    tk_pushvalue(L, 1);
    tk_pushvalue(L, 2);
    tk_replace(L, 1);
    tk_replace(L, 2);
    status = tki_pcallk(L, tk_gettop(L) - 2, TK_MULTRET, 1);
    if (status == TK_YIELD)
        return -1;
    return xpcallcont(L, status);
}

/* The name strings are made once per state and kept fixed, so a call
   interns nothing (docs/internals/instructions.md). */
static int b_type(tk_State *L)
{
    tki_Global *g = L->g;
    tki_String *s;
    int t;
    tkL_checkany(L, 1);
    t = tk_type(L, 1);
    s = g->typenames[t];
    if (s == NULL) {
        s = tki_newstr(L, tk_typename(L, t));
        tki_fix(&s->h);
        g->typenames[t] = s;
    }
    tki_setstr(L->top, s);
    L->top++;
    return 1;
}

static int b_typeof(tk_State *L)
{
    tkL_checkany(L, 1);
    tk_pushstring(L, tkL_typename(L, 1));
    return 1;
}

/* String(x) (docs/library/README.md#type-values): the text of any value; a
   buffer gives its bytes. The type value's table comes first. */
static int t_string(tk_State *L)
{
    size_t n;
    void *p;
    tk_remove(L, 1);
    tkL_checkany(L, 1);
    if ((p = tk_tobuffer(L, 1, &n)) != NULL) {
        tk_pushlstring(L, (const char *)p, n);
        return 1;
    }
    tkL_tolstring(L, 1, NULL);
    return 1;
}

/* Double(x), Double(s, radix: b): an Int converted, a number unchanged, a
   string parsed, nil otherwise. */
static int t_double(tk_State *L)
{
    int base;
    tk_remove(L, 1);
    if (tk_type(L, 1) == TK_TINTEGER) {
        tk_pushnumber(L, (double)tk_tointeger(L, 1));
        return 1;
    }
    base = tkL_optint(L, 2, 10);
    if (base == 10) {
        int ok;
        double d = tk_tonumberx(L, 1, &ok);
        if (ok) {
            tk_pushnumber(L, d);
            return 1;
        }
        tkL_checkany(L, 1);
    } else {
        size_t len;
        const char *s = tkL_checklstring(L, 1, &len), *p = s;
        char *end;
        unsigned long long n;
        int neg = 0;
        tkL_argcheck(L, 2 <= base && base <= 36, 2, "radix out of range");
        while ((size_t)(p - s) < len && isspace((unsigned char)*p))
            p++;
        if ((size_t)(p - s) < len && (*p == '-' || *p == '+')) {
            neg = *p == '-';
            p++;
        }
        if ((size_t)(p - s) < len && !isspace((unsigned char)*p)) {
            n = strtoull(p, &end, base);
            if (end != p) {
                while ((size_t)(end - s) < len && isspace((unsigned char)*end))
                    end++;
                if ((size_t)(end - s) == len) {
                    tk_pushnumber(L, neg ? -(double)n : (double)n);
                    return 1;
                }
            }
        }
    }
    tk_pushnil(L);
    return 1;
}

/* select(i, ...): the arguments from position i on; negative positions
   count from the end. */
static int b_select(tk_State *L)
{
    int n = tk_gettop(L), i;
    if (tk_type(L, 1) == TK_TSTRING && *tk_tostring(L, 1) == '#') {
        tk_pushnumber(L, n - 1);
        return 1;
    }
    i = tkL_checkint(L, 1);
    if (i < 0)
        i = n + i;
    else if (i > n)
        i = n;
    tkL_argcheck(L, i >= 1, 1, "index out of range");
    return n - i;
}

static int b_getmetatable(tk_State *L)
{
    tkL_checkany(L, 1);
    if (!tk_getmetatable(L, 1)) {
        tk_pushnil(L);
        return 1;
    }
    tk_pushstring(L, "__metatable");
    tk_rawget(L, -2);
    if (tk_isnil(L, -1))
        tk_pop(L, 1);
    return 1;
}

static int b_setmetatable(tk_State *L)
{
    int t = tk_type(L, 2);
    tkL_checktype(L, 1, TK_TTABLE);
    if (t != TK_TNIL && t != TK_TTABLE)
        tkL_typeerror(L, 2, "nil or table");
    if (tk_getmetatable(L, 1)) {
        tk_pushstring(L, "__metatable");
        tk_rawget(L, -2);
        if (!tk_isnil(L, -1))
            tkL_error(L, "cannot change a protected metatable");
    }
    tk_settop(L, 2);
    tk_setmetatable(L, 1);
    return 1;
}

static int b_rawget(tk_State *L)
{
    tkL_checktype(L, 1, TK_TTABLE);
    tkL_checkany(L, 2);
    tk_settop(L, 2);
    tk_rawget(L, 1);
    if (tki_valisstruct(L->top - 1))
        tki_settab(L->top - 1, tki_copystruct(L, tki_tabv(L->top - 1)));
    return 1;
}

static int b_rawset(tk_State *L)
{
    tkL_checktype(L, 1, TK_TTABLE);
    tkL_checkany(L, 2);
    tkL_checkany(L, 3);
    tk_settop(L, 3);
    tk_rawset(L, 1);
    return 1;
}

static int b_rawequal(tk_State *L)
{
    tkL_checkany(L, 1);
    tkL_checkany(L, 2);
    tk_pushboolean(L, tk_rawequal(L, 1, 2));
    return 1;
}

static int b_rawlen(tk_State *L)
{
    int t = tk_type(L, 1);
    tkL_argcheck(L, t == TK_TTABLE || t == TK_TSTRING, 1, "table or string expected");
    tk_pushnumber(L, (double)tk_objlen(L, 1));
    return 1;
}

static int b_next(tk_State *L)
{
    tkL_checktype(L, 1, TK_TTABLE);
    tk_settop(L, 2);
    if (tk_next(L, 1))
        return 2;
    tk_pushnil(L);
    return 1;
}

static int b_pairs(tk_State *L)
{
    tkL_checktype(L, 1, TK_TTABLE);
    tk_pushvalue(L, tk_upvalueindex(1));
    tk_pushvalue(L, 1);
    tk_pushnil(L);
    return 3;
}

static const tkL_Reg baselib[] = {
    {"assert", b_assert},
    {"error", b_error},
    {"getMetatable", b_getmetatable},
    {"print", b_print},
    {"rawCount", b_rawlen},
    {"rawEqual", b_rawequal},
    {"rawGet", b_rawget},
    {"rawSet", b_rawset},
    {"select", b_select},
    {"setMetatable", b_setmetatable},
    {"type", b_type},
    {"typeName", b_typeof},
    {NULL, NULL}
};

int tk_openbase(tk_State *L)
{
    tk_pushvalue(L, TK_GLOBALSINDEX);
    tkL_register(L, NULL, baselib);
    tk_pushvalue(L, -1);
    tk_setfield(L, -2, "_G");
    tk_pushstring(L, "Tork " TORK_VERSION);
    tk_setfield(L, -2, "_VERSION");
    tk_pushcfunction(L, b_next, "next");
    tk_pushvalue(L, -1);
    tk_setfield(L, -3, "next");
    tk_pushcclosure(L, b_pairs, "pairs", 1);
    tk_setfield(L, -2, "pairs");
    tk_pushcclosurek(L, b_pcall, "pcall", 0, pcallcont);
    tk_setfield(L, -2, "pcall");
    tk_pushcclosurek(L, b_xpcall, "xpcall", 0, xpcallcont);
    tk_setfield(L, -2, "xpcall");
    tk_pop(L, 1);
    tki_typevalue(L, "Double", t_double);
    tki_typevalue(L, "String", t_string);
    tk_pop(L, 2);
    return 0;
}

#endif
