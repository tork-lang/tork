/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Library helpers (tork_lib.h).
*/
#include <stdio.h>
#include <string.h>

#include "tork_lib.h"
#include "tk_vm.h"

void tkL_register(tk_State *L, const char *libname, const tkL_Reg *l)
{
    if (libname) {
        if (tk_getglobal(L, libname) != TK_TTABLE) {
            tk_pop(L, 1);
            tk_newtable(L);
            tk_pushvalue(L, -1);
            tk_setglobal(L, libname);
        }
    }
    for (; l->name; l++) {
        tk_pushcfunction(L, l->func, l->name);
        tk_setfield(L, -2, l->name);
    }
}

TKI_COLD void tkL_where(tk_State *L, int level)
{
    char buf[TKI_IDSIZE + 24];
    buf[0] = 0;
    /* The level is compared before the frame is formed: error's level can
       be any int. */
    if (level >= 0 && level < L->ci - L->frames)
        tki_where(L, L->ci - level, buf, sizeof buf);
    tk_pushstring(L, buf);
}

TKI_COLD void tkL_error(tk_State *L, const char *fmt, ...)
{
    va_list ap;
    tkL_where(L, 1);
    va_start(ap, fmt);
    tk_pushvfstring(L, fmt, ap);
    va_end(ap);
    tki_concat(L, 2);
    tk_error(L);
}

/* The running C function's name, as messages give it: the name
   it was pushed with, or the method name of a __namecall; NULL when it has
   none. */
static const char *fname(tk_State *L)
{
    const tk_Value *f = L->stack + L->ci->func;
    const char *name;
    if (L->ci == L->frames || f->tag != TKI_TFUNCTION || !tki_clv(f)->isc)
        return NULL;
    name = ((tki_CClosure *)tki_clv(f))->name;
    if (name && strcmp(name, "__namecall") == 0)
        return L->namecall ? tki_strdata(L->namecall) : NULL;
    return name;
}

TKI_COLD void tkL_argerror(tk_State *L, int narg, const char *msg)
{
    const char *f = fname(L);
    if (f)
        tkL_error(L, "invalid argument #%d to '%s' (%s)", narg, f, msg);
    tkL_error(L, "invalid argument #%d (%s)", narg, msg);
}

TKI_COLD void tkL_typeerror(tk_State *L, int narg, const char *tname)
{
    const char *f = fname(L);
    if (!tk_isnone(L, narg)) {
        const char *got = tkL_typename(L, narg);
        if (f)
            tkL_error(L, "invalid argument #%d to '%s' (%s expected, got %s)", narg, f, tname, got);
        tkL_error(L, "invalid argument #%d (%s expected, got %s)", narg, tname, got);
    }
    if (f)
        tkL_error(L, "missing argument #%d to '%s' (%s expected)", narg, f, tname);
    tkL_error(L, "missing argument #%d (%s expected)", narg, tname);
}

void tkL_checkany(tk_State *L, int narg)
{
    if (tk_type(L, narg) == TK_TNONE)
        tkL_error(L, "missing argument #%d", narg);
}

void tkL_checktype(tk_State *L, int narg, int t)
{
    if (tk_type(L, narg) != t)
        tkL_typeerror(L, narg, tk_typename(L, t));
}

double tkL_checknumber(tk_State *L, int narg)
{
    int ok;
    double d = tk_tonumberx(L, narg, &ok);
    if (!ok)
        tkL_typeerror(L, narg, "number");
    return d;
}

double tkL_optnumber(tk_State *L, int narg, double def)
{
    return tk_type(L, narg) <= TK_TNIL ? def : tkL_checknumber(L, narg);
}

int tkL_checkint(tk_State *L, int narg)
{
    double d = tkL_checknumber(L, narg);
    if (d != d)
        return 0;
    return d >= -2147483648.0 && d < 2147483648.0 ? (int)d : (d < 0 ? (-2147483647 - 1) : 2147483647);
}

int tkL_optint(tk_State *L, int narg, int def)
{
    return tk_type(L, narg) <= TK_TNIL ? def : tkL_checkint(L, narg);
}

const char *tkL_checklstring(tk_State *L, int narg, size_t *len)
{
    const char *s = tk_tolstring(L, narg, len);
    if (s == NULL)
        tkL_typeerror(L, narg, "string");
    return s;
}

const char *tkL_optlstring(tk_State *L, int narg, const char *def, size_t *len)
{
    if (tk_type(L, narg) <= TK_TNIL) {
        if (len)
            *len = def ? strlen(def) : 0;
        return def;
    }
    return tkL_checklstring(L, narg, len);
}

const char *tkL_tolstring(tk_State *L, int idx, size_t *len)
{
    tk_Value v;
    tk_pushvalue(L, idx);
    v = L->top[-1];
    L->top--;
    tki_tostringany(L, &v);
    return tk_tolstring(L, -1, len);
}

const char *tkL_typename(tk_State *L, int idx)
{
    tk_pushvalue(L, idx);
    {
        const char *s = tki_objtypename(L, L->top - 1);
        L->top--;
        return s;
    }
}

int tkL_checkboolean(tk_State *L, int narg)
{
    if (tk_type(L, narg) != TK_TBOOLEAN)
        tkL_typeerror(L, narg, "boolean");
    return tk_toboolean(L, narg);
}

int tkL_optboolean(tk_State *L, int narg, int def)
{
    return tk_isnoneornil(L, narg) ? def : tkL_checkboolean(L, narg);
}

int64_t tkL_checkinteger64(tk_State *L, int narg)
{
    int ok;
    int64_t i = tk_tointegerx(L, narg, &ok);
    if (!ok)
        tkL_typeerror(L, narg, "integer");
    return i;
}

int64_t tkL_optinteger64(tk_State *L, int narg, int64_t def)
{
    return tk_isnoneornil(L, narg) ? def : tkL_checkinteger64(L, narg);
}

unsigned tkL_checkunsigned(tk_State *L, int narg)
{
    int ok;
    unsigned u = tk_tounsignedx(L, narg, &ok);
    if (!ok)
        tkL_typeerror(L, narg, "number");
    return u;
}

unsigned tkL_optunsigned(tk_State *L, int narg, unsigned def)
{
    return tk_isnoneornil(L, narg) ? def : tkL_checkunsigned(L, narg);
}

const float *tkL_checkvector(tk_State *L, int narg)
{
    const float *v = tk_tovector(L, narg);
    if (v == NULL)
        tkL_typeerror(L, narg, "vector");
    return v;
}

const float *tkL_optvector(tk_State *L, int narg, const float *def)
{
    return tk_isnoneornil(L, narg) ? def : tkL_checkvector(L, narg);
}

void *tkL_checkbuffer(tk_State *L, int narg, size_t *len)
{
    void *b = tk_tobuffer(L, narg, len);
    if (b == NULL)
        tkL_typeerror(L, narg, "buffer");
    return b;
}

int tkL_checkoption(tk_State *L, int narg, const char *def, const char *const lst[])
{
    const char *name = def && tk_isnoneornil(L, narg) ? def : tkL_checkstring(L, narg);
    int i;
    for (i = 0; lst[i]; i++)
        if (strcmp(lst[i], name) == 0)
            return i;
    {
        const char *msg = tk_pushfstring(L, "invalid option '%s'", name);
        tkL_argerror(L, narg, msg);
    }
    return -1;
}

void tkL_checkstack(tk_State *L, int n, const char *msg)
{
    if (!tk_checkstack(L, n)) {
        if (msg)
            tkL_error(L, "stack overflow (%s)", msg);
        tkL_error(L, "stack overflow");
    }
}

int tkL_newmetatable(tk_State *L, const char *tname)
{
    if (tk_getfield(L, TK_REGISTRYINDEX, tname) != TK_TNIL)
        return 0;
    tk_pop(L, 1);
    tk_newtable(L);
    tk_pushvalue(L, -1);
    tk_setfield(L, TK_REGISTRYINDEX, tname);
    return 1;
}

void *tkL_checkudata(tk_State *L, int narg, const char *tname)
{
    void *p = tk_type(L, narg) == TK_TUSERDATA ? tk_touserdata(L, narg) : NULL;
    if (p && tk_getmetatable(L, narg)) {
        int same;
        tk_getfield(L, TK_REGISTRYINDEX, tname);
        same = tk_rawequal(L, -1, -2);
        tk_pop(L, 2);
        if (same)
            return p;
    }
    tkL_typeerror(L, narg, tname);
    return NULL;
}

void *tkL_checkudatatagged(tk_State *L, int narg, int tag)
{
    void *p = tk_touserdatatagged(L, narg, tag);
    if (p == NULL)
        tkL_typeerror(L, narg, tk_getuserdataname(L, tag));
    return p;
}

int tkL_getmetafield(tk_State *L, int obj, const char *e)
{
    int t;
    if (!tk_getmetatable(L, obj))
        return TK_TNIL;
    tk_pushstring(L, e);
    t = tk_rawget(L, -2);
    if (t == TK_TNIL)
        tk_pop(L, 2);
    else
        tk_remove(L, -2);
    return t;
}

int tkL_callmeta(tk_State *L, int obj, const char *e)
{
    obj = tk_absindex(L, obj);
    if (tkL_getmetafield(L, obj, e) == TK_TNIL)
        return 0;
    tk_pushvalue(L, obj);
    tk_call(L, 1, 1);
    return 1;
}

const char *tkL_findtable(tk_State *L, int idx, const char *fname, int szhint)
{
    const char *e;
    tk_pushvalue(L, idx);
    do {
        e = strchr(fname, '.');
        if (e == NULL)
            e = fname + strlen(fname);
        tk_pushlstring(L, fname, (size_t)(e - fname));
        tk_rawget(L, -2);
        if (tk_isnil(L, -1)) {
            tk_pop(L, 1);
            tk_createtable(L, 0, *e == '.' ? 1 : szhint);
            tk_pushlstring(L, fname, (size_t)(e - fname));
            tk_pushvalue(L, -2);
            tk_settable(L, -4);
        } else if (!tk_istable(L, -1)) {
            tk_pop(L, 2);
            return fname;
        }
        tk_remove(L, -2);
        fname = e + 1;
    } while (*e == '.');
    return NULL;
}

/* Named modules (docs/batteries/README.md): registry._LOADERS maps a name to its
   loader, registry._MODULES to its value once loaded. */
void tkL_registermodule(tk_State *L, const char *name, tk_CFunction loader)
{
    tkL_findtable(L, TK_REGISTRYINDEX, "_LOADERS", 4);
    tk_pushcfunction(L, loader, name);
    tk_setfield(L, -2, name);
    tk_pop(L, 1);
}

void tkL_sealtypes(tk_State *L, int idx)
{
    idx = tk_absindex(L, idx);
    if (tk_type(L, idx) != TK_TTABLE)
        return;
    tk_pushnil(L);
    while (tk_next(L, idx)) {
        if (tk_type(L, -1) == TK_TTABLE && !tk_getreadonly(L, -1)) {
            tk_pushstring(L, "__index");
            tk_rawget(L, -2);
            if (tk_rawequal(L, -1, -2))
                tk_freeze(L, -2);
            tk_pop(L, 1);
        }
        tk_pop(L, 1);
    }
}

/* The cache's mark for a module whose loader is running. */
static const char loadingmark = 0;

int tkL_findmodule(tk_State *L, const char *name)
{
    int status;
    tkL_findtable(L, TK_REGISTRYINDEX, "_MODULES", 4);
    if (tk_getfield(L, -1, name) != TK_TNIL) {
        if (tk_type(L, -1) == TK_TLIGHTUSERDATA && tk_tolightuserdata(L, -1, NULL) == (void *)&loadingmark)
            tkL_error(L, "cyclic require of module '%s', which is still loading", name);
        tk_remove(L, -2);
        return 1;
    }
    tk_pop(L, 1);
    tkL_findtable(L, TK_REGISTRYINDEX, "_LOADERS", 4);
    if (tk_getfield(L, -1, name) == TK_TNIL) {
        tk_pop(L, 3);
        return 0;
    }
    tk_remove(L, -2);
    tk_pushlightuserdata(L, (void *)&loadingmark, 0);
    tk_setfield(L, -3, name);
    tk_pushstring(L, name);
    status = tk_pcall(L, 1, 1, TK_NOHANDLER);
    if (status != TK_OK) { /* modules, error */
        tk_pushnil(L);
        tk_setfield(L, -3, name);
        tk_rethrow(L, status);
    }
    tkL_sealtypes(L, -1); /* its exported types (docs/language/modules.md) */
    tk_pushvalue(L, -1);
    tk_setfield(L, -3, name);
    tk_remove(L, -2);
    return 1;
}

tk_State *tkL_newstate(void)
{
    return tk_newstate(NULL, NULL, NULL);
}

/* ---- String building. ---- */

#define sbbase(B) ((B)->storage ? (char *)(B)->storage : (B)->buffer)

void tkL_buffinit(tk_State *L, tkL_Strbuf *B)
{
    B->p = B->buffer;
    B->end = B->buffer + TKL_BUFFERSIZE;
    B->L = L;
    B->storage = NULL;
}

char *tkL_buffinitsize(tk_State *L, tkL_Strbuf *B, size_t size)
{
    tkL_buffinit(L, B);
    return tkL_prepbuffsize(B, size);
}

/* Moves the characters into a buffer object of at least need bytes; it
   takes the old one's stack slot, or the top. */
char *tkL_prepbuffsize(tkL_Strbuf *B, size_t size)
{
    tk_State *L = B->L;
    size_t used = (size_t)(B->p - sbbase(B)), cap = (size_t)(B->end - sbbase(B)), ncap;
    char *nb;
    if ((size_t)(B->end - B->p) >= size)
        return B->p;
    if (size > (size_t)1 << 30 || used > ((size_t)1 << 30) - size)
        tkL_error(L, "buffer too large");
    ncap = cap * 2 > used + size ? cap * 2 : used + size;
    nb = (char *)tk_newbuffer(L, ncap);
    memcpy(nb, sbbase(B), used);
    if (B->storage)
        tk_replace(L, -2);
    B->storage = nb;
    B->p = nb + used;
    B->end = nb + ncap;
    return B->p;
}

void tkL_addlstring(tkL_Strbuf *B, const char *s, size_t len)
{
    if ((size_t)(B->end - B->p) < len)
        tkL_prepbuffsize(B, len);
    memcpy(B->p, s, len);
    B->p += len;
}

void tkL_addvalue(tkL_Strbuf *B)
{
    tk_State *L = B->L;
    size_t len;
    const char *s = tk_tolstring(L, -1, &len);
    int had = B->storage != NULL;
    if (s == NULL)
        tkL_error(L, "cannot add a %s value to a string buffer", tkL_typename(L, -1));
    /* The value stays below while it is copied; the storage goes on top. */
    if (had)
        tk_insert(L, -2);
    tkL_addlstring(B, s, len);
    if (had || B->storage)
        tk_remove(L, -2);
    else
        tk_pop(L, 1);
}

void tkL_addvalueany(tkL_Strbuf *B, int idx)
{
    tkL_tolstring(B->L, idx, NULL);
    tkL_addvalue(B);
}

void tkL_pushresult(tkL_Strbuf *B)
{
    tk_State *L = B->L;
    tk_pushlstring(L, sbbase(B), (size_t)(B->p - sbbase(B)));
    if (B->storage) {
        tk_remove(L, -2);
        B->storage = NULL;
    }
}

void tkL_pushresultsize(tkL_Strbuf *B, size_t size)
{
    B->p += size;
    tkL_pushresult(B);
}
