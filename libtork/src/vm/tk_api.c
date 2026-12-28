/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Public C API
** (docs/embedding/c-api.md). Indices are 1-based (docs/language/values.md).
*/
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "tk_func.h"
#include "tk_gc.h"
#include "tk_mem.h"
#include "tk_string.h"
#include "tk_table.h"
#include "tk_vm.h"

static const char *const tmnames[TKI_TM_N] = {
    "__index", "__newindex", "__len", "__eq", "__call", "__iter",
    "__concat", "__unm", "__add", "__sub", "__mul", "__div", "__idiv",
    "__mod", "__pow", "__lt", "__le", "__tostring", "__mode",
    "__metatable", "__name", "__namecall", "__type"
};

/* ---- State. ---- */

static void *libcalloc(void *ud, void *ptr, size_t osize, size_t nsize)
{
    (void)ud;
    (void)osize;
    if (nsize == 0) {
        free(ptr);
        return NULL;
    }
    return realloc(ptr, nsize);
}

static void stateinit(tk_State *L, void *ud)
{
    tki_Global *g = L->g;
    int i;
    (void)ud;
    tki_strtinit(L);
    g->memerr = tki_newstr(L, "not enough memory");
    tki_fix(&g->memerr->h);
    g->errerr = tki_newstr(L, "error in error handling");
    tki_fix(&g->errerr->h);
    g->fieldsname = tki_newstr(L, "__fields");
    tki_fix(&g->fieldsname->h);
    g->deinitname = tki_newstr(L, "__deinit");
    tki_fix(&g->deinitname->h);
    tki_setnil(&g->finerror);
    for (i = 0; i < TKI_TM_N; i++) {
        g->tmname[i] = tki_newstr(L, tmnames[i]);
        tki_fix(&g->tmname[i]->h);
    }
    tki_settab(&g->registry, tki_newtable(L, 0, 0));
    tki_setnil(&g->tasks);
    tki_setnil(&g->weakreg);
    tki_initstack(L, L, TKI_BASICSTACK + TKI_EXTRASTACK);
    L->gt = tki_newtable(L, 0, 0);
    g->gcthreshold = g->totalbytes / 100 * TKI_GCFIRST;
    if (g->gcthreshold < TKI_GCMINHEAP)
        g->gcthreshold = TKI_GCMINHEAP;
}

tki_Udata *tki_newudata(tk_State *L, size_t len, int tag)
{
    tki_Udata *u;
    if (len > 0x7FFFFFFFu)
        tki_throw(L, TK_ERRMEM);
    u = (tki_Udata *)tki_newobj(L, tki_udsize(len), TKI_TUSERDATA);
    if (len >= TKI_UDLONG) {
        u->taglen = (TKI_UDLONG << 8) | (uint32_t)tag;
        *(uint64_t *)(void *)(u + 1) = len;
    } else {
        u->taglen = ((uint32_t)len << 8) | (uint32_t)tag;
    }
    u->meta = NULL;
#if UINTPTR_MAX <= 0xFFFFFFFFu
    u->pad = 0;
#endif
    if (tki_unlikely(L->g->cb.onallocate != NULL))
        tki_allocated(L, u, 0, tki_udsize(len), L->memcat, TKI_TUSERDATA, tag);
    return u;
}

static void freestate(tki_Global *g)
{
    tk_Alloc alloc = g->alloc;
    void *ud = g->ud;
    if (g->udfields != tki_nofields)
        tki_free(g, (void *)(uintptr_t)g->udfields, TKI_NUTAGS * sizeof(tki_Table *), 0);
    if (g->tags) {
        tki_Tags *t = g->tags;
        if (t->udaccess)
            tki_free(g, t->udaccess, TK_UTAG_LIMIT * sizeof(tki_UdAccess), 0);
        tki_free(g, t, sizeof(tki_Tags), 0);
    }
    tki_freestack(&g->mainthread);
    tki_freeall(g);
    tki_assert(g->totalbytes == sizeof(tki_Global));
    tki_assert(g->hostbytes == sizeof(tki_Global));
    alloc(ud, g, sizeof(tki_Global), 0);
}

tk_State *tk_newstate(tk_Alloc alloc, void *ud, const tk_Config *cfg)
{
    tki_Global *g;
    tk_State *L;
    if (alloc == NULL) {
        alloc = libcalloc;
        ud = NULL;
    }
    g = (tki_Global *)alloc(ud, NULL, 0, sizeof(tki_Global));
    if (g == NULL)
        return NULL;
    memset(g, 0, sizeof *g);
    g->alloc = alloc;
    g->ud = ud;
    g->udfields = tki_nofields;
    if (cfg) {
        g->seed = cfg->hash_seed;
        g->heaplimit = cfg->heap_limit;
        if (cfg->bytecode_key) {
            memcpy(g->bckey, cfg->bytecode_key, 32);
            g->hasbckey = 1;
        }
    }
    g->totalbytes = g->hostbytes = sizeof(tki_Global);
    g->memcatbytes[0] = sizeof(tki_Global);
    g->currentwhite = TKI_WHITE0;
    g->gckeep = TKI_KEEP0;
    g->gcgoal = TKI_GCGOAL;
    g->gcstepmul = TKI_GCSTEPMUL;
    g->gcstepsize = TKI_GCSTEPSIZE;
    g->gcthreshold = (size_t)-1;
    L = &g->mainthread;
    L->h.kind = TKI_TTHREAD;
    L->h.gcbits = TKI_FIXED;
    L->h.sclass = TKI_LARGE;
    L->g = g;
    if (tki_protect(L, stateinit, NULL) != TK_OK) {
        freestate(g);
        return NULL;
    }
    return L;
}

void tk_close(tk_State *L)
{
    L = &L->g->mainthread;
    tki_closefinalizers(L);
    tki_closeupvals(L, L->stack);
    freestate(L->g);
}

/* A coroutine: a thread sharing the globals, with its own stack. */
tk_State *tki_newthread(tk_State *L)
{
    tki_Global *g = L->g;
    tk_State *T = (tk_State *)tki_newobj(L, sizeof(tk_State), TKI_TTHREAD);
    memset((char *)T + sizeof(tki_Obj), 0, sizeof(tk_State) - sizeof(tki_Obj));
    T->g = g;
    T->memcat = L->memcat;
    T->gt = L->gt;
    /* Reachable from L's stack before its stack is made. */
    tki_setobj(L->top, T, TKI_TTHREAD);
    tki_threadbarrier(L);
    L->top++;
    tki_initstack(L, T, TKI_THREADSTACK);
    if (g->cb.userthread)
        g->cb.userthread(L, T);
    return T;
}

tk_State *tk_newthread(tk_State *L)
{
    tki_gccheck(L);
    return tki_newthread(L);
}

tk_Callbacks *tk_callbacks(tk_State *L)
{
    /* The host may set onallocate or onfree through it: allocation takes
       the reporting paths until a cycle ends with both unset (docs/embedding/c-api.md). */
    tki_armhooks(L->g, 1);
    return &L->g->cb;
}

tk_State *tk_mainthread(tk_State *L)
{
    return &L->g->mainthread;
}

TKI_COLD void tk_resetthread(tk_State *L)
{
    tki_resetthread(L);
}

int tk_isthreadreset(tk_State *L)
{
    return L->ci == L->frames && L->top == L->stack + L->ci->base && L->status == TK_OK;
}

void *tk_getthreaddata(tk_State *L)
{
    return L->userdata;
}

void tk_setthreaddata(tk_State *L, void *data)
{
    L->userdata = data;
}

tk_Alloc tk_getallocf(tk_State *L, void **ud)
{
    if (ud)
        *ud = L->g->ud;
    return L->g->alloc;
}

tki_Table *const tki_nofields[TKI_NUTAGS] = {NULL};

tki_Tags *tki_gettags(tk_State *L)
{
    tki_Global *g = L->g;
    if (g->tags == NULL) {
        g->tags = (tki_Tags *)tki_alloc(L, sizeof(tki_Tags), 0);
        memset(g->tags, 0, sizeof(tki_Tags));
    }
    return g->tags;
}

/* ---- Indices. ---- */

#define nonevalue ((tk_Value *)(void *)&tki_nilvalue)

/* The uncommon registry, globals and upvalue indices share one path. */
static TKI_NOINLINE tk_Value *pseudoindex(tk_State *L, int idx, tk_Value *tmp)
{
    if (idx == TK_REGISTRYINDEX)
        return &L->g->registry;
    if (idx == TK_GLOBALSINDEX) {
        tki_settab(tmp, L->gt);
        return tmp;
    }
    {
        tki_CClosure *cl = (tki_CClosure *)tki_clv(L->stack + L->ci->func);
        int up = TK_GLOBALSINDEX - 1 - idx;
        tki_assert(cl->isc);
        return up < cl->nupvals ? &cl->up[up] : nonevalue;
    }
}

/* The value at an index; the globals pseudo-index uses tmp. */
static tk_Value *index2val(tk_State *L, int idx, tk_Value *tmp)
{
    if (idx > 0) {
        tk_Value *o = L->stack + L->ci->base + idx - 1;
        return o < L->top ? o : nonevalue;
    }
    tki_assert(idx != 0);
    if (idx > TK_REGISTRYINDEX) {
        tki_assert(-idx <= L->top - (L->stack + L->ci->base));
        return L->top + idx;
    }
    return pseudoindex(L, idx, tmp);
}

#define V(L, idx, tmp) index2val(L, idx, &(tmp))

/* Pushing: the C function's limit is checked in testing builds. A thread
   written while it is suspended takes the barrier (docs/internals/gc.md). */
#define incrtop(L) \
    do { \
        tki_assert((L)->top < (L)->stack + (L)->ci->top || !((L)->ci->flags & TKI_FR_TORK)); \
        tki_threadbarrier(L); \
        (L)->top++; \
    } while (0)

int tk_absindex(tk_State *L, int idx)
{
    if (idx > 0 || idx <= TK_REGISTRYINDEX)
        return idx;
    return (int)(L->top - (L->stack + L->ci->base)) + idx + 1;
}

int tk_gettop(tk_State *L)
{
    return (int)(L->top - (L->stack + L->ci->base));
}

void tk_settop(tk_State *L, int idx)
{
    if (idx >= 0) {
        tk_Value *nt = L->stack + L->ci->base + idx;
        tki_assert(nt <= L->stacklast);
        while (L->top < nt)
            tki_setnil(L->top++);
        L->top = nt;
    } else {
        tki_assert(-(idx + 1) <= L->top - (L->stack + L->ci->base));
        L->top += idx + 1;
    }
}

void tk_pushvalue(tk_State *L, int idx)
{
    tk_Value tmp, *v = V(L, idx, tmp);
    *L->top = *v;
    incrtop(L);
}

void tk_remove(tk_State *L, int idx)
{
    tk_Value tmp, *p = V(L, idx, tmp);
    if (p == nonevalue)
        return;
    while (++p < L->top)
        p[-1] = p[0];
    L->top--;
}

void tk_insert(tk_State *L, int idx)
{
    tk_Value tmp, *p = V(L, idx, tmp), *q;
    if (p == nonevalue)
        return;
    for (q = L->top; q > p; q--)
        q[0] = q[-1];
    *p = *L->top;
}

void tk_replace(tk_State *L, int idx)
{
    tk_Value tmp, *p = V(L, idx, tmp);
    if (idx == TK_GLOBALSINDEX) {
        tki_assert(L->top[-1].tag == TKI_TTABLE);
        L->gt = tki_tabv(L->top - 1);
        tki_threadbarrier(L);
    } else if (p != nonevalue) {
        *p = L->top[-1];
        /* A C closure's upvalue. */
        if (idx < TK_GLOBALSINDEX)
            tki_barrierv(L->g, L->stack[L->ci->func].u.obj, p);
    }
    L->top--;
}

int tk_checkstack(tk_State *L, int n)
{
    if (n > TK_MAXCSTACK || (L->top - L->stack) + n > TKI_MAXSTACK)
        return 0;
    if (L->stacklast - L->top <= n)
        tki_growstack(L, n);
    if (L->stack + L->ci->top < L->top + n)
        L->ci->top = (uint32_t)(L->top - L->stack) + (uint32_t)n;
    return 1;
}

void tk_rawcheckstack(tk_State *L, int n)
{
    if ((L->top - L->stack) + n > TKI_MAXSTACK)
        tki_runerror(L, "stack overflow");
    tki_checkstack(L, n);
    if (L->stack + L->ci->top < L->top + n)
        L->ci->top = (uint32_t)(L->top - L->stack) + (uint32_t)n;
}

void tk_xmove(tk_State *from, tk_State *to, int n)
{
    int i;
    if (from == to || n <= 0)
        return;
    tki_checkstack(to, n);
    tki_threadbarrier(to);
    for (i = 0; i < n; i++)
        to->top[i] = from->top[i - n];
    from->top -= n;
    to->top += n;
}

void tk_xpush(tk_State *from, tk_State *to, int idx)
{
    tk_Value tmp, v = *V(from, idx, tmp);
    tki_checkstack(to, 1);
    *to->top = v;
    incrtop(to);
}

/* ---- Push. ---- */

void tk_pushnil(tk_State *L)
{
    tki_setnil(L->top);
    incrtop(L);
}

void tk_pushboolean(tk_State *L, int b)
{
    tki_setbool(L->top, b);
    incrtop(L);
}

void tk_pushnumber(tk_State *L, double n)
{
    tki_setnum(L->top, n);
    incrtop(L);
}

void tk_pushinteger(tk_State *L, int64_t i)
{
    tki_setint(L->top, i);
    incrtop(L);
}

void tk_pushvector(tk_State *L, float x, float y, float z)
{
    tki_setvec(L->top, x, y, z);
    incrtop(L);
}

void tk_pushlstring(tk_State *L, const char *s, size_t len)
{
    tki_gccheck(L);
    tki_setstr(L->top, tki_newlstr(L, s, len));
    incrtop(L);
}

void tk_pushstring(tk_State *L, const char *s)
{
    if (s == NULL)
        tk_pushnil(L);
    else
        tk_pushlstring(L, s, strlen(s));
}

const char *tki_pushvfstring(tk_State *L, const char *fmt, va_list ap)
{
    char buf[256];
    va_list aq;
    int n;
    va_copy(aq, ap);
    n = vsnprintf(buf, sizeof buf, fmt, aq);
    va_end(aq);
    if (n < 0)
        n = 0;
    if ((size_t)n < sizeof buf) {
        tki_setstr(L->top, tki_newlstr(L, buf, (size_t)n));
    } else {
        char *p = tki_sbreserve(L, (size_t)n + 1);
        vsnprintf(p, (size_t)n + 1, fmt, ap);
        tki_sbadvance(L->g, (size_t)n);
        tki_setstr(L->top, tki_sbfinish(L));
    }
    L->top++;
    return tki_strdata(tki_strv(L->top - 1));
}

TKI_COLD const char *tk_pushvfstring(tk_State *L, const char *fmt, va_list ap)
{
    tki_gccheck(L);
    return tki_pushvfstring(L, fmt, ap);
}

TKI_COLD const char *tk_pushfstring(tk_State *L, const char *fmt, ...)
{
    const char *r;
    va_list ap;
    va_start(ap, fmt);
    r = tk_pushvfstring(L, fmt, ap);
    va_end(ap);
    return r;
}

void tk_pushcclosurek(tk_State *L, tk_CFunction fn, const char *name, int nup, tk_Continuation k)
{
    tki_CClosure *cl;
    int i;
    tki_gccheck(L);
    tki_assert(nup >= 0 && nup <= 255 && L->top - nup >= L->stack + L->ci->base);
    cl = tki_newcclosure(L, fn, name, nup);
    cl->cont = k;
    L->top -= nup;
    for (i = 0; i < nup; i++)
        cl->up[i] = L->top[i];
    tki_setobj(L->top, cl, TKI_TFUNCTION);
    incrtop(L);
}

void tk_pushcclosure(tk_State *L, tk_CFunction fn, const char *name, int nup)
{
    tk_pushcclosurek(L, fn, name, nup, NULL);
}

void tk_pushlightuserdata(tk_State *L, void *p, uint32_t tag)
{
    tki_setlud(L->top, p, tag);
    incrtop(L);
}

void tk_pushunsigned(tk_State *L, unsigned n)
{
    tki_setnum(L->top, (double)n);
    incrtop(L);
}

int tk_pushthread(tk_State *L)
{
    tki_setobj(L->top, L, TKI_TTHREAD);
    incrtop(L);
    return L == &L->g->mainthread;
}

/* ---- Read. ---- */

int tk_type(tk_State *L, int idx)
{
    tk_Value tmp, *v = V(L, idx, tmp);
    return v == nonevalue ? TK_TNONE : v->tag;
}

const char *tk_typename(tk_State *L, int type)
{
    (void)L;
    return type == TK_TNONE ? "no value" : tki_typenames[type];
}

int tk_isnumber(tk_State *L, int idx)
{
    int ok;
    (void)tk_tonumberx(L, idx, &ok);
    return ok;
}

int tk_isstring(tk_State *L, int idx)
{
    int t = tk_type(L, idx);
    return t == TK_TSTRING || t == TK_TNUMBER;
}

int tk_iscfunction(tk_State *L, int idx)
{
    tk_Value tmp, *v = V(L, idx, tmp);
    return v->tag == TKI_TFUNCTION && tki_clv(v)->isc;
}

int tk_toboolean(tk_State *L, int idx)
{
    tk_Value tmp;
    return !tki_isfalse(V(L, idx, tmp));
}

/* Share index resolution and conversion with tk_isnumber without duplicating
   them there. Numbers need no call to the string conversion path. */
TKI_NOINLINE double tk_tonumberx(tk_State *L, int idx, int *ok)
{
    tk_Value tmp, *v = V(L, idx, tmp);
    double d;
    int r;
    if (tki_likely(v->tag == TKI_TNUMBER)) {
        if (ok)
            *ok = 1;
        return v->u.num;
    }
    r = tki_tonumber(v, &d);
    if (ok)
        *ok = r;
    return r ? d : 0;
}

int64_t tk_tointegerx(tk_State *L, int idx, int *ok)
{
    tk_Value tmp, *v = V(L, idx, tmp);
    if (ok)
        *ok = v->tag == TKI_TINTEGER;
    return v->tag == TKI_TINTEGER ? v->u.i64 : 0;
}

const float *tk_tovector(tk_State *L, int idx)
{
    tk_Value tmp, *v = V(L, idx, tmp);
    return v->tag == TKI_TVECTOR ? v->u.vec : NULL;
}

const char *tk_tolstring(tk_State *L, int idx, size_t *len)
{
    tk_Value tmp, *v = V(L, idx, tmp);
    if (v->tag == TKI_TNUMBER) {
        tki_gccheck(L);
        v = V(L, idx, tmp);
        tki_tostringinplace(L, v);
    }
    if (v->tag != TKI_TSTRING) {
        if (len)
            *len = 0;
        return NULL;
    }
    if (len)
        *len = tki_strv(v)->len;
    return tki_strdata(tki_strv(v));
}

unsigned tk_tounsignedx(tk_State *L, int idx, int *ok)
{
    tk_Value tmp;
    double d;
    int r = tki_tonumber(V(L, idx, tmp), &d);
    if (ok)
        *ok = r;
    if (!r || !(d > -9223372036854775808.0 && d < 9223372036854775808.0))
        return 0;
    return (unsigned)(uint64_t)(int64_t)d;
}

int tki_stratom(tki_Global *g, tki_String *s)
{
    if (s->atom == TKI_NOATOM && g->cb.useratom)
        s->atom = g->cb.useratom(tki_strdata(s), s->len);
    return s->atom;
}

const char *tk_tolstringatom(tk_State *L, int idx, size_t *len, int *atom)
{
    tk_Value tmp, *v = V(L, idx, tmp);
    if (v->tag != TKI_TSTRING) {
        if (len)
            *len = 0;
        return NULL;
    }
    if (len)
        *len = tki_strv(v)->len;
    if (atom)
        *atom = tki_stratom(L->g, tki_strv(v));
    return tki_strdata(tki_strv(v));
}

void *tk_tolightuserdatatagged(tk_State *L, int idx, uint32_t tag)
{
    tk_Value tmp, *v = V(L, idx, tmp);
    return v->tag == TKI_TLIGHTUD && v->x.ltag == tag ? v->u.ptr : NULL;
}

int tk_lightuserdatatag(tk_State *L, int idx)
{
    tk_Value tmp, *v = V(L, idx, tmp);
    return v->tag == TKI_TLIGHTUD ? (int)v->x.ltag : -1;
}

void *tk_touserdata(tk_State *L, int idx)
{
    tk_Value tmp, *v = V(L, idx, tmp);
    if (v->tag == TKI_TUSERDATA)
        return tki_uddata(tki_udv(v));
    if (v->tag == TKI_TLIGHTUD)
        return v->u.ptr;
    return NULL;
}

void *tk_touserdatatagged(tk_State *L, int idx, int tag)
{
    tk_Value tmp, *v = V(L, idx, tmp);
    return v->tag == TKI_TUSERDATA && tki_udtag(tki_udv(v)) == tag ? tki_uddata(tki_udv(v)) : NULL;
}

int tk_userdatatag(tk_State *L, int idx)
{
    tk_Value tmp, *v = V(L, idx, tmp);
    return v->tag == TKI_TUSERDATA ? tki_udtag(tki_udv(v)) : -1;
}

tk_State *tk_tothread(tk_State *L, int idx)
{
    tk_Value tmp, *v = V(L, idx, tmp);
    return v->tag == TKI_TTHREAD ? (tk_State *)(void *)v->u.obj : NULL;
}

void *tk_tolightuserdata(tk_State *L, int idx, uint32_t *tag)
{
    tk_Value tmp, *v = V(L, idx, tmp);
    if (v->tag != TKI_TLIGHTUD)
        return NULL;
    if (tag)
        *tag = v->x.ltag;
    return v->u.ptr;
}

const void *tk_topointer(tk_State *L, int idx)
{
    tk_Value tmp, *v = V(L, idx, tmp);
    if (v->tag == TKI_TLIGHTUD)
        return v->u.ptr;
    if (v->tag == TKI_TUSERDATA)
        return tki_uddata(tki_udv(v));
    return tki_iscollectable(v) ? (const void *)v->u.obj : NULL;
}

size_t tk_objlen(tk_State *L, int idx)
{
    tk_Value tmp, *v = V(L, idx, tmp);
    switch (v->tag) {
    case TKI_TSTRING:
        return tki_strv(v)->len;
    case TKI_TTABLE:
        return tki_len(tki_tabv(v));
    case TKI_TUSERDATA: {
        tki_Udata *u = tki_udv(v);
        size_t len = tki_udlen(u);
        return tki_udtag(u) == TKI_UTAG_IDTOR && len >= sizeof(tk_Destructor) ? len - sizeof(tk_Destructor) : len;
    }
    case TKI_TBUFFER:
        return tki_bufv(v)->len;
    default:
        return 0;
    }
}

int tk_rawequal(tk_State *L, int a, int b)
{
    tk_Value t1, t2, *x = V(L, a, t1), *y = V(L, b, t2);
    return x != nonevalue && y != nonevalue && tki_rawequal(x, y);
}

int tk_equal(tk_State *L, int a, int b)
{
    tk_Value t1, t2, *x = V(L, a, t1), *y = V(L, b, t2), xv, yv;
    if (x == nonevalue || y == nonevalue)
        return 0;
    xv = *x;
    yv = *y;
    return tki_equal(L, &xv, &yv);
}

int tk_lessthan(tk_State *L, int a, int b)
{
    tk_Value t1, t2, *x = V(L, a, t1), *y = V(L, b, t2), xv, yv;
    if (x == nonevalue || y == nonevalue)
        return 0;
    xv = *x;
    yv = *y;
    return tki_lessthan(L, &xv, &yv);
}

/* ---- Tables. ---- */

void tk_createtable(tk_State *L, int narr, int nhash)
{
    tki_gccheck(L);
    tki_settab(L->top, tki_newtable(L, (uint32_t)(narr > 0 ? narr : 0), (uint32_t)(nhash > 0 ? nhash : 0)));
    incrtop(L);
}

int tk_gettable(tk_State *L, int idx)
{
    tk_Value tmp, t = *V(L, idx, tmp);
    tki_gettable(L, &t, L->top - 1, tki_stackidx(L, L->top - 1));
    return L->top[-1].tag;
}

int tk_getfield(tk_State *L, int idx, const char *k)
{
    tk_Value tmp, t = *V(L, idx, tmp), key;
    tki_setstr(&key, tki_newstr(L, k));
    tki_setnil(L->top);
    incrtop(L);
    tki_gettable(L, &t, &key, tki_stackidx(L, L->top - 1));
    return L->top[-1].tag;
}

int tk_rawget(tk_State *L, int idx)
{
    tk_Value tmp, *t = V(L, idx, tmp);
    tki_assert(t->tag == TKI_TTABLE);
    L->top[-1] = *tki_tget(tki_tabv(t), L->top - 1);
    return L->top[-1].tag;
}

int tk_rawgeti(tk_State *L, int idx, int64_t n)
{
    tk_Value tmp, *t = V(L, idx, tmp);
    tki_assert(t->tag == TKI_TTABLE);
    *L->top = *tki_tgetnum(tki_tabv(t), (double)n);
    incrtop(L);
    return L->top[-1].tag;
}

void tk_settable(tk_State *L, int idx)
{
    tk_Value tmp, t = *V(L, idx, tmp);
    tki_settable(L, &t, L->top - 2, L->top - 1);
    L->top -= 2;
}

void tk_setfield(tk_State *L, int idx, const char *k)
{
    tk_Value tmp, t = *V(L, idx, tmp), key;
    tki_setstr(&key, tki_newstr(L, k));
    tki_settable(L, &t, &key, L->top - 1);
    L->top--;
}

void tk_rawset(tk_State *L, int idx)
{
    tk_Value tmp, *t = V(L, idx, tmp);
    tki_assert(t->tag == TKI_TTABLE);
    tki_rawset(L, tki_tabv(t), L->top - 2, L->top - 1);
    L->top -= 2;
}

void tk_rawseti(tk_State *L, int idx, int64_t n)
{
    tk_Value tmp, *t = V(L, idx, tmp), key;
    tki_assert(t->tag == TKI_TTABLE);
    tki_setnum(&key, (double)n);
    tki_rawset(L, tki_tabv(t), &key, L->top - 1);
    L->top--;
}

int tk_next(tk_State *L, int idx)
{
    tk_Value tmp, *t = V(L, idx, tmp);
    int r;
    tki_assert(t->tag == TKI_TTABLE);
    r = tki_next(tki_tabv(t), L->top - 1, L->top);
    if (r < 0)
        tki_runerror(L, "invalid key to 'next'");
    if (r > 0)
        incrtop(L);
    else
        L->top--;
    return r;
}

int tk_getmetatable(tk_State *L, int idx)
{
    tk_Value tmp, *v = V(L, idx, tmp);
    tki_Table *mt = tki_getmetatable(L->g, v);
    if (mt == NULL)
        return 0;
    if (v->tag == TKI_TTABLE)
        tki_keepclasslayout(L, tki_tabv(v), mt);
    tki_settab(L->top, mt);
    incrtop(L);
    return 1;
}

void tk_setmetatable(tk_State *L, int idx)
{
    tk_Value tmp, *v = V(L, idx, tmp);
    tki_Table *mt = L->top[-1].tag == TKI_TNIL ? NULL : tki_tabv(L->top - 1);
    tki_assert(L->top[-1].tag == TKI_TNIL || L->top[-1].tag == TKI_TTABLE);
    switch (v->tag) {
    case TKI_TTABLE:
        if (tki_tabv(v)->flags & TKI_TF_READONLY)
            tki_runerror(L, "attempt to modify a readonly table");
        tki_keepclasslayout(L, tki_tabv(v), tki_tabv(v));
        tki_tabv(v)->meta = mt;
        if (!(v->u.obj->gcbits & TKI_TYPEDOBJ))
            tki_tabv(v)->flags &= (uint8_t)~TKI_TF_SAFEENV;
        tki_barrierobj(L->g, &tki_tabv(v)->h, (tki_Obj *)mt);
        break;
    case TKI_TUSERDATA:
        tki_udv(v)->meta = mt;
        tki_barrierobj(L->g, &tki_udv(v)->h, (tki_Obj *)mt);
        break;
    default:
        L->g->typemt[v->tag] = mt;
        break;
    }
    L->top--;
}

void tk_settablemethods(tk_State *L)
{
    tki_assert(L->top[-1].tag == TKI_TNIL || L->top[-1].tag == TKI_TTABLE);
    L->g->tablemethods = L->top[-1].tag == TKI_TNIL ? NULL : tki_tabv(L->top - 1);
    L->top--;
}

int tk_gettablemethods(tk_State *L)
{
    if (L->g->tablemethods == NULL) {
        tki_setnil(L->top);
        incrtop(L);
        return TK_TNIL;
    }
    tki_settab(L->top, L->g->tablemethods);
    incrtop(L);
    return TK_TTABLE;
}

void tk_freeze(tk_State *L, int idx)
{
    tk_setreadonly(L, idx, 1);
}

static tki_Table *checktable(tk_State *L, int idx)
{
    tk_Value tmp, *t = V(L, idx, tmp);
    tki_assert(t->tag == TKI_TTABLE);
    (void)L;
    return tki_tabv(t);
}

int tk_rawgetfield(tk_State *L, int idx, const char *k)
{
    tki_Table *t = checktable(L, idx);
    *L->top = *tki_tgetstr(t, tki_newstr(L, k));
    incrtop(L);
    return L->top[-1].tag;
}

void tk_rawsetfield(tk_State *L, int idx, const char *k)
{
    tki_Table *t = checktable(L, idx);
    tk_Value key;
    tki_setstr(&key, tki_newstr(L, k));
    tki_rawset(L, t, &key, L->top - 1);
    L->top--;
}

int tk_rawgetptagged(tk_State *L, int idx, void *p, uint32_t tag)
{
    tki_Table *t = checktable(L, idx);
    tk_Value key;
    tki_setlud(&key, p, tag);
    *L->top = *tki_tget(t, &key);
    incrtop(L);
    return L->top[-1].tag;
}

void tk_rawsetptagged(tk_State *L, int idx, void *p, uint32_t tag)
{
    tki_Table *t = checktable(L, idx);
    tk_Value key;
    tki_setlud(&key, p, tag);
    tki_rawset(L, t, &key, L->top - 1);
    L->top--;
}

int tk_rawiter(tk_State *L, int idx, int iter)
{
    tki_Table *t = checktable(L, idx);
    tki_assert(iter >= 0);
    tki_checkstack(L, 2);
    iter = tki_rawiter(t, (uint32_t)iter, L->top, L->top + 1);
    if (iter >= 0) {
        incrtop(L);
        incrtop(L);
    }
    return iter;
}

void tk_setreadonly(tk_State *L, int idx, int enabled)
{
    tki_Table *t = checktable(L, idx);
    if (enabled)
        t->flags |= TKI_TF_READONLY;
    else
        t->flags &= (uint8_t)~TKI_TF_READONLY;
}

int tk_getreadonly(tk_State *L, int idx)
{
    return (checktable(L, idx)->flags & TKI_TF_READONLY) != 0;
}

void tk_setsafeenv(tk_State *L, int idx, int enabled)
{
    tki_Table *t = checktable(L, idx);
    if (tki_isstruct(t))
        return; /* the bit means a struct there, and no struct is an environment */
    if (enabled)
        t->flags |= TKI_TF_SAFEENV;
    else
        t->flags &= (uint8_t)~TKI_TF_SAFEENV;
}

void tk_clonetable(tk_State *L, int idx)
{
    tki_Table *t = checktable(L, idx);
    tki_gccheck(L);
    t = checktable(L, idx);
    tki_settab(L->top, tki_clonetable(L, t));
    incrtop(L);
}

void tk_cleartable(tk_State *L, int idx)
{
    tki_Table *t = checktable(L, idx);
    if (t->flags & TKI_TF_READONLY)
        tki_runerror(L, "attempt to modify a readonly table");
    tki_cleartable(t);
}

void tk_getfenv(tk_State *L, int idx)
{
    tk_Value tmp, *v = V(L, idx, tmp);
    tki_Table *env = v->tag == TKI_TFUNCTION ? tki_clv(v)->env
                   : v->tag == TKI_TTHREAD ? ((tk_State *)(void *)v->u.obj)->gt : NULL;
    if (env)
        tki_settab(L->top, env);
    else
        tki_setnil(L->top);
    incrtop(L);
}

int tk_setfenv(tk_State *L, int idx)
{
    tk_Value tmp, *v = V(L, idx, tmp);
    tki_Table *env = tki_tabv(L->top - 1);
    int r = 1;
    tki_assert(L->top[-1].tag == TKI_TTABLE);
    if (tki_isstruct(env))
        tki_runerror(L, "a struct cannot be an environment");
    if (v->tag == TKI_TFUNCTION) {
        tki_clv(v)->env = env;
        tki_barrierobj(L->g, v->u.obj, &env->h);
    } else if (v->tag == TKI_TTHREAD) {
        tk_State *T = (tk_State *)(void *)v->u.obj;
        tki_threadbarrier(T);
        T->gt = env;
    } else {
        r = 0;
    }
    L->top--;
    return r;
}

/* ---- Userdata. ---- */

void *tk_newuserdatatagged(tk_State *L, size_t size, int tag)
{
    tki_Udata *u;
    tki_assert(tag >= 0 && tag < TK_UTAG_LIMIT);
    tki_gccheck(L);
    u = tki_newudata(L, size, tag);
    u->meta = L->g->udatamt[tag];
    tki_setobj(L->top, u, TKI_TUSERDATA);
    incrtop(L);
    return tki_uddata(u);
}

tki_Buffer *tki_newbuffer(tk_State *L, size_t len)
{
    tki_Buffer *b;
    if (len > TKI_MAXBUFFER)
        tki_runerror(L, "memory allocation error: block too big");
    b = (tki_Buffer *)tki_newobj(L, tki_bufsize(len), TKI_TBUFFER);
    b->len = (uint32_t)len;
    memset(tki_bufdata(b), 0, len);
    return b;
}

void *tk_newbuffer(tk_State *L, size_t size)
{
    tki_Buffer *b;
    tki_gccheck(L);
    b = tki_newbuffer(L, size);
    tki_setobj(L->top, b, TKI_TBUFFER);
    incrtop(L);
    return tki_bufdata(b);
}

void *tk_tobuffer(tk_State *L, int idx, size_t *len)
{
    tk_Value tmp, *v = V(L, idx, tmp);
    if (v->tag != TKI_TBUFFER)
        return NULL;
    if (len)
        *len = tki_bufv(v)->len;
    return tki_bufdata(tki_bufv(v));
}

void *tk_newuserdata(tk_State *L, size_t size)
{
    return tk_newuserdatatagged(L, size, 0);
}

TKI_COLD void tk_setuserdatadtor(tk_State *L, int tag, tk_Destructor dtor)
{
    tki_assert(tag >= 0 && tag < TK_UTAG_LIMIT);
    L->g->udtor[tag] = dtor;
}

tk_Destructor tk_getuserdatadtor(tk_State *L, int tag)
{
    tki_assert(tag >= 0 && tag < TK_UTAG_LIMIT);
    return L->g->udtor[tag];
}

TKI_COLD void *tk_newuserdatadtor(tk_State *L, size_t size, tk_Destructor dtor)
{
    tki_Udata *u;
    tki_assert(dtor != NULL);
    tki_gccheck(L);
    if (size > 0x7FFFFFFFu)
        tki_throw(L, TK_ERRMEM);
    u = tki_newudata(L, size + sizeof dtor, TKI_UTAG_IDTOR);
    memcpy((char *)tki_uddata(u) + size, &dtor, sizeof dtor);
    tki_setobj(L->top, u, TKI_TUSERDATA);
    incrtop(L);
    return tki_uddata(u);
}

void tk_setuserdatatag(tk_State *L, int idx, int tag)
{
    tk_Value tmp, *v = V(L, idx, tmp);
    tki_assert(v->tag == TKI_TUSERDATA && tag >= 0 && tag < TK_UTAG_LIMIT);
    tki_assert(tki_udtag(tki_udv(v)) != TKI_UTAG_IDTOR);
    tki_udv(v)->taglen = (tki_udv(v)->taglen & ~0xFFu) | (uint32_t)tag;
}

TKI_COLD const char *tk_getuserdataname(tk_State *L, int tag)
{
    tki_Table *mt;
    tki_assert(tag >= 0 && tag < TK_UTAG_LIMIT);
    if ((mt = L->g->udatamt[tag]) != NULL) {
        const tk_Value *t = tki_tgetstr(mt, L->g->tmname[TKI_TM_TYPE]);
        if (t->tag == TKI_TSTRING)
            return tki_strdata(tki_strv(t));
    }
    return "userdata";
}

TKI_COLD void tk_setlightuserdataname(tk_State *L, int tag, const char *name)
{
    tki_Tags *t;
    tki_assert(tag >= 0 && tag < TK_LUTAG_LIMIT && name != NULL);
    t = tki_gettags(L);
    if (t->ludname[tag] == NULL) {
        t->ludname[tag] = tki_newstr(L, name);
        tki_fix(&t->ludname[tag]->h);
    }
}

TKI_COLD const char *tk_getlightuserdataname(tk_State *L, int tag)
{
    tki_assert(tag >= 0 && tag < TK_LUTAG_LIMIT);
    return L->g->tags && L->g->tags->ludname[tag] ? tki_strdata(L->g->tags->ludname[tag]) : NULL;
}

TKI_COLD void tk_setuserdatametatable(tk_State *L, int tag)
{
    tki_assert(tag >= 0 && tag < TK_UTAG_LIMIT);
    L->g->udatamt[tag] = L->top[-1].tag == TKI_TTABLE ? tki_tabv(L->top - 1) : NULL;
    L->top--;
}

TKI_COLD void tk_getuserdatametatable(tk_State *L, int tag)
{
    tki_Table *mt = L->g->udatamt[tag];
    if (mt)
        tki_settab(L->top, mt);
    else
        tki_setnil(L->top);
    incrtop(L);
}

/* ---- References: slots of the registry's array part, with a free list
   threaded through the free slots. ---- */

int tk_ref(tk_State *L, int idx)
{
    tki_Global *g = L->g;
    tk_Value tmp, v = *V(L, idx, tmp);
    tki_Table *r = tki_tabv(&g->registry);
    int ref;
    if (tki_isnil(&v))
        return TK_NOREF;
    if (g->reffree) {
        ref = (int)g->reffree;
        g->reffree = (uint32_t)tki_tgetnum(r, (double)ref)->u.num;
    } else {
        ref = (int)tki_len(r) + 1;
    }
    *tki_tsetnum(L, r, (double)ref) = v;
    tki_barriert(g, r, &v);
    return ref;
}

void tk_unref(tk_State *L, int ref)
{
    tki_Global *g = L->g;
    tki_Table *r = tki_tabv(&g->registry);
    if (ref <= 0)
        return;
    tki_setnum(tki_tsetnum(L, r, (double)ref), (double)g->reffree);
    g->reffree = (uint32_t)ref;
}

void tk_getref(tk_State *L, int ref)
{
    tki_Table *r = tki_tabv(&L->g->registry);
    if (ref <= 0)
        tki_setnil(L->top);
    else
        *L->top = *tki_tgetnum(r, (double)ref);
    incrtop(L);
}

/* ---- The host's objects in the collection (docs/internals/gc.md). ---- */

TKI_COLD void tk_setuserdatamark(tk_State *L, int tag, tk_UserdataMark markfn)
{
    tki_assert(tag >= 0 && tag < TK_UTAG_LIMIT);
    tki_gettags(L)->udmark[tag] = markfn;
    L->g->gcnominor = 1;
}

TKI_COLD void tk_setembeddergc(tk_State *L, tk_EmbedderGc fn)
{
    L->g->embeddergc = fn;
    L->g->gcnominor = 1;
}

TKI_COLD int tk_weakref(tk_State *L, int idx)
{
    tki_Global *g = L->g;
    tk_Value tmp, v = *V(L, idx, tmp);
    tki_Table *r;
    int ref;
    if (tki_isnil(&v))
        return TK_NOREF;
    if (g->weakreg.tag != TKI_TTABLE) {
        /* A table with weak values: what the host does not mark goes. */
        tki_Table *mt = tki_newtable(L, 0, 1);
        tk_Value mode;
        tki_settab(L->top, mt);
        incrtop(L);
        tki_setstr(&mode, tki_newstr(L, "v"));
        *tki_tsetstr(L, mt, g->tmname[TKI_TM_MODE]) = mode;
        tki_barriert(g, mt, &mode);
        r = tki_newtable(L, 0, 0);
        r->meta = mt;
        tki_barrierobj(g, &r->h, &mt->h);
        tki_settab(&g->weakreg, r);
        L->top--;
    }
    r = tki_tabv(&g->weakreg);
    /* Slots the collector cleared stay unused until tk_weakunref. */
    if (g->weakfree) {
        ref = (int)g->weakfree;
        g->weakfree = (uint32_t)tki_tgetnum(r, (double)ref)->u.num;
    } else {
        ref = (int)++g->weaktop;
    }
    *tki_tsetnum(L, r, (double)ref) = v;
    tki_barriert(g, r, &v);
    return ref;
}

TKI_COLD int tk_weakunref(tk_State *L, int ref)
{
    tki_Global *g = L->g;
    if (ref > 0 && g->weakreg.tag == TKI_TTABLE) {
        tki_setnum(tki_tsetnum(L, tki_tabv(&g->weakreg), (double)ref), (double)g->weakfree);
        g->weakfree = (uint32_t)ref;
    }
    return TK_NOREF;
}

TKI_COLD int tk_getweakref(tk_State *L, int ref)
{
    tki_Global *g = L->g;
    if (ref > 0 && g->weakreg.tag == TKI_TTABLE)
        *L->top = *tki_tgetnum(tki_tabv(&g->weakreg), (double)ref);
    else
        tki_setnil(L->top);
    incrtop(L);
    return L->top[-1].tag;
}

/* ---- Direct userdata access (docs/embedding/c-api.md). ---- */

/* The __namecall of a tag with a direct namecall: the CALL after SELF
   runs it (tki_precall), with SELF's word in g->ncword for the cached
   slot. */
static int ncdirect(tk_State *L)
{
    tki_Global *g = L->g;
    tk_Value *self = L->stack + L->ci->base;
    uint32_t *w = g->ncword;
    tki_Udata *u;
    uint16_t slot;
    int n;
    g->ncword = NULL;
    tki_assert(self < L->top && self->tag == TKI_TUSERDATA);
    u = tki_udv(self);
    slot = w ? (uint16_t)TK_NODEHINT(*w) : 0;
    n = g->tags->udaccess[tki_udtag(u)].namecall(L, tki_uddata(u), tki_stratom(g, L->namecall), &slot,
                                                tki_udtag(u));
    if (w && slot != TK_NODEHINT(*w))
        *w = TK_KEYNODE(TK_KEY(*w), slot);
    return n;
}

TKI_COLD int tk_registeruserdatadirectaccess(tk_State *L, int tag, tk_UserdataDirectAccess get,
                                    tk_UserdataDirectAccess set, tk_UserdataDirectNamecall namecall)
{
    tki_Global *g = L->g;
    tki_Table *mt;
    tki_Tags *t;
    tki_UdAccess *a;
    const tk_Value *tm;
    tki_assert(tag >= 0 && tag < TK_UTAG_LIMIT);
    if ((mt = g->udatamt[tag]) == NULL)
        return 0;
    t = tki_gettags(L);
    if (t->udaccess == NULL) {
        t->udaccess = (tki_UdAccess *)tki_alloc(L, TK_UTAG_LIMIT * sizeof(tki_UdAccess), 0);
        memset(t->udaccess, 0, TK_UTAG_LIMIT * sizeof(tki_UdAccess)); /* nil is tag 0 */
    }
    if (namecall && t->ncdirect == NULL) {
        t->ncdirect = tki_newcclosure(L, ncdirect, "__namecall", 0);
        tki_fix(&t->ncdirect->h);
    }
    a = &t->udaccess[tag];
    if (!tki_isnil(tm = tki_tgetstr(mt, g->tmname[TKI_TM_INDEX]))) {
        a->gettm = *tm;
        a->get = get;
    }
    if (!tki_isnil(tm = tki_tgetstr(mt, g->tmname[TKI_TM_NEWINDEX]))) {
        a->settm = *tm;
        a->set = set;
    }
    if (!tki_isnil(tm = tki_tgetstr(mt, g->tmname[TKI_TM_NAMECALL]))) {
        a->nctm = *tm;
        a->namecall = namecall;
    }
    return 1;
}

/* A function pointer fits a value's payload; it is copied bytewise, which
   C allows where a cast to void * is not. */
TKI_STATIC_ASSERT(sizeof(tk_UserdataDirectFieldGet) <= sizeof(union tki_U));

TKI_COLD void tk_registeruserdatadirectfieldget(tk_State *L, int tag, const char *field, tk_UserdataDirectFieldGet fn)
{
    tki_Global *g = L->g;
    tk_Value key, v;
    tki_Table **fields;
    tki_assert(tag >= 0 && tag < TK_UTAG_LIMIT && field != NULL && fn != NULL);
    if (g->udfields == tki_nofields) {
        fields = (tki_Table **)tki_alloc(L, TKI_NUTAGS * sizeof(tki_Table *), 0);
        memset(fields, 0, TKI_NUTAGS * sizeof(tki_Table *));
        g->udfields = fields;
    }
    fields = (tki_Table **)(uintptr_t)g->udfields; /* ours once allocated */
    if (fields[tag] == NULL)
        fields[tag] = tki_newtable(L, 0, 1);
    tki_setstr(&key, tki_newstr(L, field));
    tki_setlud(&v, NULL, 0);
    memcpy(&v.u, &fn, sizeof fn);
    tki_rawset(L, fields[tag], &key, &v);
}

void tk_userdatadirectfield_setnumber(void *result, double n)
{
    tki_setnum((tk_Value *)result, n);
}

void tk_userdatadirectfield_setvector(void *result, float x, float y, float z)
{
    tki_setvec((tk_Value *)result, x, y, z);
}

void tk_userdatadirectfield_setboolean(void *result, int b)
{
    tki_setbool((tk_Value *)result, b);
}

void tk_userdatadirectfield_setinteger64(void *result, int64_t n)
{
    tki_setint((tk_Value *)result, n);
}

void tk_userdatadirectfield_setnil(void *result)
{
    tki_setnil((tk_Value *)result);
}

/* ---- Host method calls. ---- */

const char *tk_namecallatom(tk_State *L, int *atom)
{
    tki_String *s = L->namecall;
    if (s == NULL)
        return NULL;
    if (atom)
        *atom = tki_stratom(L->g, s);
    return tki_strdata(s);
}

/* ---- Calls. ---- */

/* A thread C calls without resuming it runs like a resumed one: marked
   active, so the atomic phase rescans its stack (docs/internals/gc.md).
   Returns the flag to restore. */
static uint8_t enter(tk_State *L)
{
    uint8_t active = L->active;
    L->active = 1;
    tki_threadbarrier(L);
    return active;
}

void tk_call(tk_State *L, int nargs, int nresults)
{
    tk_Value *func = L->top - nargs - 1;
    uint8_t active = enter(L);
    tki_call(L, func, nresults);
    L->active = active;
    if (nresults == TK_MULTRET && L->stack + L->ci->top < L->top)
        L->ci->top = tki_stackidx(L, L->top);
}

typedef struct CallArgs {
    tk_Value *func;
    int nresults;
} CallArgs;

static void docall(tk_State *L, void *ud)
{
    CallArgs *c = (CallArgs *)ud;
    tki_call(L, c->func, c->nresults);
}

static void callhandler(tk_State *L, void *ud)
{
    tk_Value *h;
    tki_checkstack(L, 2);
    h = L->stack + *(uint32_t *)ud;
    L->top[0] = L->top[-1];
    L->top[-1] = *h;
    L->top++;
    tki_call(L, L->top - 2, 1);
}

int tk_pcall(tk_State *L, int nargs, int nresults, int errfunc)
{
    CallArgs c;
    uint32_t func = tki_stackidx(L, L->top - nargs - 1);
    uint32_t ci = (uint32_t)(L->ci - L->frames), nh = L->nhandlers, ef = 0;
    uint16_t nccalls = L->nccalls, baseccalls = L->baseccalls;
    uint8_t active;
    int status;
    if (errfunc != TK_NOHANDLER) {
        tk_Value tmp;
        ef = tki_stackidx(L, V(L, errfunc, tmp)) + 1;
    }
    c.func = L->stack + func;
    c.nresults = nresults;
    active = enter(L);
    status = tki_protect(L, docall, &c);
    if (status == TK_OK && tki_suspended(L)) {
        L->active = active;
        return TK_OK; /* a yield crossed it: its frames stay as they are */
    }
    if (status != TK_OK && status != TK_ERRABORT && L->g->cb.debugprotectederror) {
        /* Before the frames unwind, so a debugger sees where it failed:
           for pcall and xpcall (their frame handles errors), and any call a
           yield may cross, where a break stops the thread
           (docs/embedding/c-api.md). */
        L->nccalls = nccalls;
        L->baseccalls = baseccalls;
        if (tk_isyieldable(L)) {
            L->g->cb.debugprotectederror(L);
            if (L->status == TK_BREAK) {
                L->active = active;
                return TK_OK;
            }
        } else if (L->frames[ci].flags & TKI_FR_HANDLE) {
            uint8_t st = L->status;
            L->g->cb.debugprotectederror(L);
            L->status = st;
        }
    }
    if (status != TK_OK) {
        tk_Value err;
        if (ef && status != TK_ERRABORT) {
            /* The handler runs where the error happened, before the frames
               unwind; it changes the value, not the status
               (docs/internals/threads.md). */
            uint32_t h = ef - 1;
            int e;
            if (status != TK_ERRRUN) {
                err = tki_errvalue(L, status);
                if (L->top >= L->stack + L->stacksize)
                    L->top = L->stack + L->stacksize - 1;
                *L->top++ = err;
            }
            e = tki_protect(L, callhandler, &h);
            if (e == TK_OK) {
                err = L->top[-1];
            } else {
                if (e == TK_ERRABORT)
                    status = e; /* an abort in the handler is uncatchable too */
                else if (!(status == TK_ERRMEM && e == TK_ERRMEM))
                    status = TK_ERRERR;
                err = tki_errvalue(L, status);
            }
        } else {
            err = tki_errvalue(L, status);
        }
        tki_closeupvals(L, L->stack + func);
        L->stack[func] = err;
        L->top = L->stack + func + 1;
        L->ci = L->frames + ci;
        L->nhandlers = nh;
        L->nccalls = nccalls;
        L->baseccalls = baseccalls;
    } else if (nresults == TK_MULTRET && L->stack + L->ci->top < L->top) {
        L->ci->top = tki_stackidx(L, L->top);
    }
    L->active = active;
    return status;
}

/* A pcall a yield may cross (docs/internals/threads.md), for the base library: the
   calling C function's frame is marked, so that after a resume an error
   below it goes to its continuation. Returns TK_YIELD when the call
   yielded; the C function then returns -1. */
int tki_pcallk(tk_State *L, int nargs, int nresults, int errfunc)
{
    uint32_t f = (uint32_t)(L->ci - L->frames);
    tki_Frame *ci = L->ci;
    int status;
    ci->flags |= TKI_FR_HANDLE;
    ci->callslot = (uint8_t)(tki_stackidx(L, L->top - nargs - 1) - ci->base);
    if (errfunc == TK_NOHANDLER) {
        ci->u.errfunc = 0;
    } else {
        tk_Value tmp;
        ci->u.errfunc = tki_stackidx(L, V(L, errfunc, tmp)) + 1;
    }
    L->baseccalls++;
    status = tk_pcall(L, nargs, nresults, errfunc);
    L->baseccalls--;
    if (status == TK_OK && tki_suspended(L))
        return TK_YIELD;
    L->frames[f].flags &= (uint8_t)~TKI_FR_HANDLE;
    if (status == TK_ERRABORT)
        tki_throw(L, status); /* no script catches it */
    return status;
}

void tk_error(tk_State *L)
{
    tki_errorv(L);
}

typedef struct CPCall {
    tk_CFunction fn;
    void *ud;
} CPCall;

static void docpcall(tk_State *L, void *ud)
{
    CPCall *c = (CPCall *)ud;
    tki_checkstack(L, 2);
    tki_setobj(L->top, tki_newcclosure(L, c->fn, NULL, 0), TKI_TFUNCTION);
    L->top++;
    tki_setlud(L->top, c->ud, 0);
    L->top++;
    tki_call(L, L->top - 2, 0);
}

TKI_COLD int tk_cpcall(tk_State *L, tk_CFunction fn, void *ud)
{
    CPCall c;
    uint32_t top = tki_stackidx(L, L->top);
    uint32_t ci = (uint32_t)(L->ci - L->frames), nh = L->nhandlers;
    uint16_t nccalls = L->nccalls, baseccalls = L->baseccalls;
    uint8_t active = enter(L);
    int status;
    c.fn = fn;
    c.ud = ud;
    status = tki_protect(L, docpcall, &c);
    L->active = active;
    if (status != TK_OK) {
        tk_Value err = tki_errvalue(L, status);
        tki_closeupvals(L, L->stack + top);
        L->stack[top] = err;
        L->top = L->stack + top + 1;
        L->ci = L->frames + ci;
        L->nhandlers = nh;
        L->nccalls = nccalls;
        L->baseccalls = baseccalls;
    }
    return status;
}

/* The continuation of the C function running in L. */
static tk_Continuation continuation(tk_State *L)
{
    tki_CClosure *cl = (tki_CClosure *)tki_clv(L->stack + L->ci->func);
    tki_assert(cl->isc && cl->cont != NULL);
    return cl->cont;
}

int tk_callyieldable(tk_State *L, int nargs, int nresults)
{
    tk_Continuation k = continuation(L);
    L->baseccalls++;
    tk_call(L, nargs, nresults);
    L->baseccalls--;
    if (tki_suspended(L))
        return -1;
    return k(L, TK_OK);
}

int tk_pcallyieldable(tk_State *L, int nargs, int nresults, int errfunc)
{
    tk_Continuation k = continuation(L);
    int status = tki_pcallk(L, nargs, nresults, errfunc);
    if (status == TK_YIELD)
        return -1;
    return k(L, status);
}

int tk_resumeerror(tk_State *T, tk_State *from)
{
    return tki_resumeerror(T, from);
}

int tk_costatus(tk_State *L, tk_State *co)
{
    if (co == L)
        return TK_CORUN;
    if (co->status == TK_YIELD)
        return TK_COSUS;
    if (co->status == TK_BREAK)
        return TK_CONOR;
    if (co->status != TK_OK)
        return TK_COERR;
    if (co->ci != co->frames)
        return TK_CONOR; /* it resumed another */
    if (co->top == co->stack + co->ci->base)
        return TK_COFIN;
    return TK_COSUS; /* not started */
}

/* ---- GC, memory. ---- */

TKI_COLD int tk_gc(tk_State *L, int what, int arg)
{
    tki_Global *g = L->g;
    int old;
    switch (what) {
    case TK_GC_STOP:
        g->gcstopped = 1;
        return 0;
    case TK_GC_RESTART:
        g->gcstopped = 0;
        return 0;
    case TK_GC_COLLECT:
        /* Then the finalizers it queued, and what they left
           (docs/contributing.md). */
        tki_fullgc(L);
        if (g->npend > g->pendhead && !g->finrunning) {
            (void)tki_runfinalizers(L, 0);
            tki_fullgc(L);
        }
        return 0;
    case TK_GC_COUNT:
        return (int)(g->totalbytes >> 10);
    case TK_GC_COUNTB:
        return (int)(g->totalbytes & 0x3FF);
    case TK_GC_ISRUNNING:
        return !g->gcstopped;
    case TK_GC_STEP:
        return tki_gcstepn(L, arg > 0 ? (size_t)arg << 10 : 0);
    case TK_GC_SETGOAL:
        old = g->gcgoal;
        g->gcgoal = (uint16_t)(arg < 0 ? 0 : arg > 0xFFFF ? 0xFFFF : arg);
        return old;
    case TK_GC_SETSTEPMUL:
        old = g->gcstepmul;
        g->gcstepmul = (uint16_t)(arg < 1 ? 1 : arg > 0xFFFF ? 0xFFFF : arg);
        return old;
    case TK_GC_SETSTEPSIZE:
        old = (int)(g->gcstepsize >> 10);
        g->gcstepsize = (size_t)(arg < 1 ? 1 : arg) << 10;
        return old;
    default:
        return -1;
    }
}

void tk_setinterrupt(tk_State *L, tk_Interrupt fn)
{
    L->g->cb.interrupt = fn;
}

void tk_requestinterrupt(tk_State *L)
{
    tki_intset(L->g, TKI_INT_HOST);
}

/* ---- Finalizers (docs/internals/gc.md). ---- */

TKI_COLD void tk_addfinalizer(tk_State *L, int idx)
{
    tk_Value tmp, *v = index2val(L, idx, &tmp);
    if (v->tag == TKI_TTABLE) {
        tki_Global *g = L->g;
        uint32_t i;
        for (i = 0; i < g->nfin; i++)
            if (g->fin[i] == v->u.obj)
                return;
        for (i = g->pendhead; i < g->npend; i++)
            if (g->pend[i] == v->u.obj)
                return;
        tki_addfinalizer(L, v->u.obj);
    }
}

int tk_hasfinalizers(tk_State *L)
{
    return L->g->npend > L->g->pendhead;
}

int tk_runfinalizers(tk_State *L, double budget)
{
    return tki_runfinalizers(L, budget);
}

TKI_COLD void tk_setfinalizererror(tk_State *L, tk_CFunction handler)
{
    tki_Global *g = L->g;
    if (handler == NULL) {
        tki_setnil(&g->finerror);
        return;
    }
    tki_setobj(&g->finerror, tki_newcclosure(L, handler, "finalizererror", 0), TKI_TFUNCTION);
}

void tk_concat(tk_State *L, int n)
{
    if (n >= 2) {
        tki_gccheck(L);
        tki_concat(L, n);
    } else if (n == 0) {
        tk_pushlstring(L, "", 0);
    }
}

double tk_clock(tk_State *L)
{
    if (L->g->cb.clock)
        return L->g->cb.clock(L);
    return (double)clock() / CLOCKS_PER_SEC;
}

void tk_setmemcat(tk_State *L, int category)
{
    tki_assert(category >= 0 && category < TK_MEMCATS);
    L->memcat = (uint8_t)category;
}

TKI_COLD int64_t tk_allocationrate(tk_State *L)
{
    tki_Global *g = L->g;
    double t;
    /* The collector reads the clock only once a host asks: from now on. */
    if (!g->gctiming) {
        g->gctiming = 1;
        g->gcendtime = g->gcatomictime = tk_clock(L);
        g->gcendbytes = g->gcatomicbytes = g->totalbytes;
        return -1;
    }
    t = g->gcstate == TKI_GCSWEEP ? g->gcatomictime : tk_clock(L);
    size_t now = g->gcstate == TKI_GCSWEEP ? g->gcatomicbytes : g->totalbytes;
    double d = t - g->gcendtime;
    /* totalbytes falls during a sweep: use what the mark phase saw. */
    if (d < 1e-3)
        return -1;
    return (int64_t)((double)(now > g->gcendbytes ? now - g->gcendbytes : 0) / d);
}

/* ---- Pointer encoding: a four-round Feistel network over the two halves
   of the pointer, so the encoding is a permutation; each round mixes one
   half with its round key. ---- */

static uint64_t mix64(uint64_t x)
{
    x ^= x >> 30;
    x *= 0xBF58476D1CE4E5B9u;
    x ^= x >> 27;
    x *= 0x94D049BB133111EBu;
    return x ^ (x >> 31);
}

TKI_COLD void tk_setpointerencodekey(tk_State *L, uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
    tki_Global *g = L->g;
    uint64_t seed[4];
    int i;
    seed[0] = a;
    seed[1] = b;
    seed[2] = c;
    seed[3] = d;
    for (i = 0; i < 8; i++)
        g->ptrkey[i] = mix64(seed[i & 3] ^ mix64(seed[(i + 1) & 3] + (uint64_t)i));
    g->ptrencode = 1;
}

uintptr_t tk_encodepointer(tk_State *L, uintptr_t p)
{
    tki_Global *g = L->g;
    int half = (int)(sizeof p * 4), i;
    uintptr_t mask = ((uintptr_t)1 << half) - 1, l = p & mask, r = p >> half;
    if (!g->ptrencode)
        return p;
    for (i = 0; i < 4; i++) {
        uintptr_t f = (uintptr_t)mix64((uint64_t)r ^ g->ptrkey[2 * i] ^ (g->ptrkey[2 * i + 1] << 1)) & mask;
        uintptr_t t = r;
        r = l ^ f;
        l = t;
    }
    return (r << half) | l;
}

size_t tk_totalbytes(tk_State *L, int category)
{
    tki_Global *g = L->g;
    if (category < 0)
        return g->totalbytes;
    tki_assert(category < TK_MEMCATS);
    return g->memcatbytes[category];
}
