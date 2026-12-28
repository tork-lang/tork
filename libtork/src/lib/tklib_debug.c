/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The debug library (docs/library/README.md): info and traceback, and
** tkL_traceback for hosts. Levels count frames from the running function:
** 0 is the C function asking, 1 its caller. A function's name is the one it
** was declared with.
*/
#include <stdio.h>
#include <string.h>

#include "tork_lib.h"
#include "tk_func.h"
#include "tk_vm.h"

typedef struct Info {
    int isc;
    char src[TKI_IDSIZE];
    int line;
    const char *name;
    int nparams, vararg;
    tk_Value f;
} Info;

/* Fills ar for the frame at level of L1, or for the function fv when it is
   not NULL; 0 when there is no such frame. */
TKI_COLD static int getinfo(tk_State *L1, int level, const tk_Value *fv, Info *ar)
{
    tki_Frame *ci = NULL;
    tki_Closure *cl;
    if (fv) {
        ar->f = *fv;
    } else {
        if (level < 0 || level >= L1->ci - L1->frames)
            return 0;
        ci = L1->ci - level;
        ar->f = L1->stack[ci->func];
    }
    cl = tki_clv(&ar->f);
    ar->isc = cl->isc == 1;
    if (cl->isc) {
        strcpy(ar->src, "[C]");
        ar->line = -1;
        ar->name = ((tki_CClosure *)cl)->name;
        ar->nparams = 0;
        ar->vararg = 1;
        if (cl->isc == TKI_AOT) {
            tk_Debug d;
            L1->g->aotinfo((tki_CClosure *)cl, &d);
            tki_chunkidz(ar->src, d.source, strlen(d.source));
            ar->line = ci == NULL ? d.linedefined : tki_aotline(L1, ci) > 0 ? tki_aotline(L1, ci) : -1;
            ar->nparams = d.nparams;
            ar->vararg = d.isvararg;
        }
    } else {
        tki_Proto *p = ((tki_LClosure *)cl)->p;
        tki_chunkid(ar->src, p->source);
        if (ci == NULL) {
            ar->line = (int)p->linedefined;
        } else if (ci->flags & TKI_FR_TORK) {
            uint32_t pc = (uint32_t)(ci->u.pc - p->code);
            ar->line = tki_getline(p, pc ? pc - 1 : 0);
        } else {
            ar->line = -1;
        }
        ar->name = p->name ? tki_strdata(p->name) : NULL;
        ar->nparams = p->nparams;
        ar->vararg = (p->flags & TK_PF_VARARG) != 0;
    }
    return 1;
}

TKI_COLD void tkL_traceback(tk_State *L, tk_State *L1, const char *msg, int level)
{
    Info ar;
    int pieces = 0;
    tkL_checkstack(L, 34, "too many levels for traceback");
    if (msg) {
        tk_pushstring(L, msg);
        tk_pushstring(L, "\n");
        pieces = 2;
    }
    for (; getinfo(L1, level, NULL, &ar); level++) {
        if (ar.isc)
            continue;
        if (ar.line > 0)
            tk_pushfstring(L, "%s:%d", ar.src, ar.line);
        else
            tk_pushstring(L, ar.src);
        if (ar.name)
            tk_pushfstring(L, " function %s\n", ar.name);
        else
            tk_pushstring(L, "\n");
        pieces += 2;
        if (pieces >= 32) {
            tk_concat(L, pieces);
            pieces = 1;
        }
    }
    tk_concat(L, pieces);
}

/* The thread argument, when the first argument is one. */

#ifndef TORK_NO_LIB_DEBUG

static tk_State *getthread(tk_State *L, int *arg)
{
    const tk_Value *v = L->stack + L->ci->base;
    if (tk_gettop(L) >= 1 && v->tag == TKI_TTHREAD) {
        *arg = 1;
        return (tk_State *)(void *)v->u.obj;
    }
    *arg = 0;
    return L;
}

TKI_COLD static int d_info(tk_State *L)
{
    int arg, level = 0, results = 0;
    tk_State *L1 = getthread(L, &arg);
    const tk_Value *fv = NULL;
    const char *opts, *o;
    char seen[26];
    Info ar;
    if (tk_type(L, arg + 1) == TK_TNUMBER || (tk_type(L, arg + 1) == TK_TSTRING && tk_isnumber(L, arg + 1))) {
        level = tkL_checkint(L, arg + 1);
        tkL_argcheck(L, level >= 0, arg + 1, "level can't be negative");
    } else if (arg == 0 && tk_isfunction(L, 1)) {
        fv = L->stack + L->ci->base;
    } else {
        tkL_argerror(L, arg + 1, "function or level expected");
    }
    opts = tkL_checkstring(L, arg + 2);
    if (!getinfo(L1, level, fv, &ar))
        return 0;
    memset(seen, 0, sizeof seen);
    for (o = opts; *o; o++) {
        if ((unsigned)(*o - 'a') < 26) {
            if (seen[*o - 'a'])
                tkL_argerror(L, arg + 2, "duplicate option");
            seen[*o - 'a'] = 1;
        }
        if (!tk_checkstack(L, 2))
            tkL_error(L, "stack overflow");
        switch (*o) {
        case 's':
            tk_pushstring(L, ar.src);
            results++;
            break;
        case 'l':
            tk_pushnumber(L, ar.line);
            results++;
            break;
        case 'n':
            tk_pushstring(L, ar.name ? ar.name : "");
            results++;
            break;
        case 'f':
            *L->top++ = ar.f;
            results++;
            break;
        case 'a':
            tk_pushnumber(L, ar.nparams);
            tk_pushboolean(L, ar.vararg);
            results += 2;
            break;
        default:
            tkL_argerror(L, arg + 2, "invalid option");
        }
    }
    return results;
}

static int d_traceback(tk_State *L)
{
    int arg, level;
    tk_State *L1 = getthread(L, &arg);
    const char *msg = tkL_optstring(L, arg + 1, NULL);
    level = tkL_optint(L, arg + 2, L == L1 ? 1 : 0);
    tkL_argcheck(L, level >= 0, arg + 2, "level can't be negative");
    tkL_traceback(L, L1, msg, level);
    return 1;
}

static const tkL_Reg dblib[] = {
    {"info", d_info},
    {"traceback", d_traceback},
    {NULL, NULL}
};

int tk_opendebug(tk_State *L)
{
    tk_createtable(L, 0, 2);
    tkL_register(L, NULL, dblib);
    tk_setglobal(L, "Debug");
    return 0;
}

#endif
