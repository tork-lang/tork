/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The interpreter's out-of-line pieces, included by tk_vm.c. Internal;
** every function is static inline, so the interpreter compiles to the same
** code.
*/
#ifndef TK_VMOPS_H
#define TK_VMOPS_H

#include <string.h>

#include "tk_func.h"
#include "tk_gc.h"
#include "tk_string.h"
#include "tk_table.h"
#include "tk_vm.h"

#define TKI_MAXTAGLOOP 100

/* v.x, v.y and v.z of a vector, in either case; 0
   for any other key. */
static inline int tki_veccomponent(const tk_Value *v, const tk_Value *k, tk_Value *res)
{
    if (k->tag == TKI_TSTRING && tki_strv(k)->len == 1) {
        unsigned c = (unsigned)((tki_strdata(tki_strv(k))[0] | ' ') - 'x');
        if (c < 3) {
            tki_setnum(res, c == 2 ? v->x.vz : v->u.vec[c]);
            return 1;
        }
    }
    return 0;
}

/* String interpolation (docs/internals/instructions.md): the stack slots b..c become
   their text, as tostring makes it, then one concatenation. */
static inline void tki_interpolate(tk_State *L, uint32_t b, uint32_t c)
{
    uint32_t j;
    for (j = b; j <= c; j++) {
        if (L->stack[j].tag != TKI_TSTRING) {
            tk_Value v = L->stack[j];
            L->top = L->stack + c + 1;
            tki_tostringany(L, &v);
            L->stack[j] = L->top[-1];
        }
    }
    L->top = L->stack + c + 1;
    if (c > b)
        tki_concat(L, (int)(c - b + 1));
}

/* Whether type table t is on v's type chain (docs/language/types.md): v's
   metatable, then each type's parent, the __index of the type table's own
   metatable. */
static inline int tki_isa(tki_Global *g, const tk_Value *v, const tki_Table *t)
{
    tki_Table *m;
    int loop;
    if (v->tag != TKI_TTABLE)
        return 0;
    m = tki_tabv(v)->meta;
    for (loop = 0; m && loop < TKI_MAXTAGLOOP; loop++) {
        const tk_Value *up;
        if (m == t)
            return 1;
        if (m->meta == NULL)
            return 0;
        up = tki_tgetstr(m->meta, g->tmname[TKI_TM_INDEX]);
        m = up->tag == TKI_TTABLE ? tki_tabv(up) : NULL;
    }
    return 0;
}

/* ---- Tables in the interpreter. ---- */

/* The value of `for x in xs` at array slot i (key i + 1), also beyond the
   array part. */
static inline const tk_Value *tki_arraynext(const tki_Table *t, int64_t i)
{
    if ((uint64_t)i < t->asize)
        return &t->array[i];
    return tki_isdummy(t) ? &tki_nilvalue : tki_tgetnum(t, (double)i + 1);
}

/* Prepares general iteration over R(A) (docs/internals/instructions.md): a function is
   called as is; __iter is called for its generator, state and control; a
   table without __iter is walked directly, its position kept in R(A+2). */
static inline void tki_forprep(tk_State *L, tk_Value *ra)
{
    const tk_Value *tm;
    uint32_t a = tki_stackidx(L, ra);
    if (ra->tag == TKI_TFUNCTION)
        return;
    if ((ra->tag == TKI_TTABLE || ra->tag == TKI_TUSERDATA) &&
        (tm = tki_gettmbyobj(L, ra, TKI_TM_ITER)) != NULL) {
        tk_Value f = *tm, obj = *ra, *top;
        tki_checkstack(L, 2);
        top = L->top;
        top[0] = f;
        top[1] = obj;
        L->top = top + 2;
        tki_call(L, top, 3);
        ra = L->stack + a;
        ra[0] = top[0];
        ra[1] = top[1];
        ra[2] = top[2];
        L->top = top;
        if (ra->tag == TKI_TTABLE)
            tki_typeerror(L, ra, "call");
        return;
    }
    if (ra->tag == TKI_TTABLE) {
        tki_setnil(ra + 1);
        tki_setlud(ra + 2, NULL, 0);
        ra[2].u.i64 = 0;
        return;
    }
    tki_runerror(L, "attempt to iterate over a %s value", tki_objtypename(L, ra));
}

/* One step of the call protocol: R(A)(R(A+1), R(A+2)) into R(A+3) and
   R(A+4); returns 0 when the first result is nil. */
static inline int tki_forcall(tk_State *L, uint32_t a, int nres)
{
    tk_Value *ra = L->stack + a;
    ra[3] = ra[0];
    ra[4] = ra[1];
    ra[5] = ra[2];
    L->top = ra + 6;
    tki_call(L, ra + 3, nres);
    ra = L->stack + a;
    if (tki_isnil(ra + 3))
        return 0;
    ra[2] = ra[3];
    return 1;
}

/* Next key and value of a table walked by `for (k, v) in t`, from the
   position in R(A+2): the array part, then the nodes. */
static inline int tki_tablenext(tk_Value *ra)
{
    tki_Table *t = tki_tabv(ra);
    uint64_t i = (uint64_t)ra[2].u.i64;
    uint32_t cap;
    for (; i < t->asize; i++) {
        if (!tki_isnil(&t->array[i])) {
            tki_setnum(ra + 3, (double)i + 1);
            ra[4] = t->array[i];
            ra[2].u.i64 = (int64_t)(i + 1);
            return 1;
        }
    }
    cap = tki_nodecap(t);
    for (i -= t->asize; i < cap; i++) {
        const tki_Node *n = &t->nodes[i];
        if (!tki_isnil(&n->val)) {
            ra[3].u = n->key.u;
            ra[3].x = n->key.x;
            ra[3].tag = (uint8_t)tki_keytag(&n->key);
            ra[3].pad[0] = ra[3].pad[1] = ra[3].pad[2] = 0;
            ra[4] = n->val;
            ra[2].u.i64 = (int64_t)(t->asize + i + 1);
            return 1;
        }
    }
    return 0;
}

static inline TKI_NORETURN void tki_forerror(tk_State *L, const tk_Value *v, const char *what)
{
    tki_runerror(L, "invalid 'for' %s (number expected, got %s)", what, tki_objtypename(L, v));
}

/* The numeric loop accepts strings that convert. */
static inline void tki_fornum(tk_State *L, tk_Value *ra)
{
    double d;
    if (!tki_tonumber(ra + 1, &d))
        tki_forerror(L, ra + 1, "limit");
    tki_setnum(ra + 1, d);
    if (!tki_tonumber(ra + 2, &d))
        tki_forerror(L, ra + 2, "step");
    tki_setnum(ra + 2, d);
    if (!tki_tonumber(ra, &d))
        tki_forerror(L, ra, "initial value");
    tki_setnum(ra, d);
}

/* ---- Import paths (docs/internals/tables.md). ---- */

/* The value of name in t without metamethods, recording its node in hint;
   NULL when t has no such key. */
static inline const tk_Value *tki_rawimport(const tki_Table *t, tki_String *name, uint16_t *hint)
{
    const tk_Value *v = tki_tgetstr(t, name);
    if (v == &tki_nilvalue)
        return NULL;
    {
        uint32_t ni = (uint32_t)((const tki_Node *)(const void *)v - t->nodes);
        if (ni <= 0xFFFF)
            *hint = (uint16_t)ni;
    }
    return v;
}

/* Resolves an import path into the stack slot res, as the lookups it stands
   for would, with __index and their errors. The value is cached when the
   environment is safe and every table the path read from is frozen, so
   nothing can change it while the environment stays safe
   (docs/internals/tables.md). */
static inline void tki_getimport(tk_State *L, tki_Proto *p, tki_Import *im, tki_Table *env, uint32_t res)
{
    tk_Value t, key;
    int j, frozen = (env->flags & TKI_TF_SAFEENV) != 0;
    tki_settab(&t, env);
    for (j = 0; j < im->n; j++) {
        if (frozen) {
            /* The table the name is read from: t itself, or for the root
               the table its __index leads to. */
            const tki_Table *h = tki_tabv(&t);
            const tk_Value *raw = tki_rawimport(h, im->name[j], &im->hint[j]);
            if (raw == NULL && j == 0 && h->meta) {
                const tk_Value *idx = tki_tgetstr(h->meta, L->g->tmname[TKI_TM_INDEX]);
                h = idx->tag == TKI_TTABLE ? tki_tabv(idx) : NULL;
                raw = h ? tki_tgetstr(h, im->name[j]) : NULL;
                if (raw == &tki_nilvalue)
                    raw = NULL;
            }
            frozen = raw != NULL && (h->flags & TKI_TF_READONLY);
        } else if (t.tag == TKI_TTABLE) {
            (void)tki_rawimport(tki_tabv(&t), im->name[j], &im->hint[j]);
        }
        tki_setstr(&key, im->name[j]);
        tki_gettable(L, &t, &key, res);
        t = L->stack[res];
        if (frozen && j + 1 < im->n && t.tag != TKI_TTABLE)
            frozen = 0;
    }
    if (frozen) {
        im->value = t;
        im->env = env;
        tki_barrierv(L->g, &p->h, &t);
        tki_barrierobj(L->g, &p->h, &env->h);
    }
}

/* ---- Direct userdata access (docs/embedding/c-api.md). ---- */

/* The tag's getter for the field: runs it into res and returns 1, or
   returns 0. w is the instruction's word 1, at wp: the node of the last
   hit. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((always_inline))
#endif
static inline int tki_directfield(tki_Global *g, tki_Udata *u, const tk_Value *key, uint32_t w, uint32_t *wp, tk_Value *res)
{
    uint32_t tl = u->taglen;   /* one load for the tag and the payload */
    const tki_Table *t;
    const tki_Node *n;
    const tk_Value *v;
    tk_UserdataDirectFieldGet fn;
    if ((t = g->udfields[tl & 0xFF]) == NULL)
        return 0;
    n = &t->nodes[TK_NODEHINT(w) & ((1u << t->lgcap) - 1)];
    /* The table holds only names and getters, and never loses a key: the
       name found is the getter's. */
    if (tki_likely(n->key.u.obj == key->u.obj)) {
        v = &n->val;
    } else {
        v = tki_tgetstr(t, tki_strv(key));
        if (v->tag != TKI_TLIGHTUD)
            return 0;
        if ((uint32_t)((const tki_Node *)(const void *)v - t->nodes) <= 0xFFFF)
            *wp = TK_KEYNODE(TK_KEY(w), (uint32_t)((const tki_Node *)(const void *)v - t->nodes));
    }
    memcpy(&fn, &v->u, sizeof fn);
    /* tki_uddata without a branch: a long payload's word ends in 0xFFFFFF,
       so adding 256 carries out of 32 bits exactly then. */
    fn((char *)(u + 1) + ((((uint64_t)tl + 256) >> 32) << 3), res);
    return 1;
}

typedef struct tki_Direct {
    tk_UserdataDirectAccess fn;
    void *data;
    int atom, tag, nres;
    uint16_t slot;
} tki_Direct;

static inline int tki_rundirect(tk_State *L, void *ud)
{
    tki_Direct *d = (tki_Direct *)ud;
    d->fn(L, d->data, d->atom, &d->slot, d->tag);
    return d->nres;
}

/* The tag's get (val NULL, result to stack slot res) or set callback for
   the field key of the userdata, called as its metamethod would be;
   returns 0 when the tag has none. */
static TKI_NOINLINE int tki_directaccess(tk_State *L, const tk_Value *ud, const tk_Value *key, const tk_Value *val,
                                     uint32_t res, uint32_t *word1)
{
    tki_Udata *u = tki_udv(ud);
    const tki_UdAccess *a;
    /* Above the registers, and above values a call left on the top. */
    tk_Value *f = L->top > L->stack + L->ci->top ? L->top : L->stack + L->ci->top;
    uint32_t fi = tki_stackidx(L, f), top = tki_stackidx(L, L->top);
    tki_Direct d;
    if (tki_udtag(u) >= TK_UTAG_LIMIT)
        return 0;
    a = &L->g->tags->udaccess[tki_udtag(u)];
    d.fn = val ? a->set : a->get;
    if (d.fn == NULL)
        return 0;
    d.data = tki_uddata(u);
    d.atom = tki_stratom(L->g, tki_strv(key));
    d.tag = tki_udtag(u);
    d.nres = val ? 0 : 1;
    d.slot = (uint16_t)TK_NODEHINT(*word1);
    {
        /* Copies first: the arguments may be on the stack, which can move. */
        tk_Value args[4];
        args[0] = val ? a->settm : a->gettm;
        args[1] = *ud;
        args[2] = *key;
        if (val)
            args[3] = *val;
        L->top = f;
        tki_checkstack(L, 4);
        f = L->stack + fi;
        memcpy(f, args, (val ? 4 : 3) * sizeof *f);
    }
    tki_calldirect(L, f, val ? 3 : 2, d.nres, tki_rundirect, &d);
    if (!val)
        L->stack[res] = L->stack[fi];
    L->top = L->stack + top;
    if (d.slot != TK_NODEHINT(*word1))
        *word1 = TK_KEYNODE(TK_KEY(*word1), d.slot);
    return 1;
}

#define TKI_CACHEDGET(t, kobj, wp, v) \
    do { \
        uint32_t w_ = *(wp); \
        const tki_Node *n_ = &(t)->nodes[TK_NODEHINT(w_) & ((1u << (t)->lgcap) - 1)]; \
        if (tki_likely(n_->key.u.obj == (kobj) && tki_keytag(&n_->key) == TKI_TSTRING)) { \
            v = &n_->val; \
        } else { \
            v = tki_tgetstr(t, (const tki_String *)(const void *)(kobj)); \
            if (v != &tki_nilvalue) { \
                uint32_t ni_ = (uint32_t)((const tki_Node *)(const void *)v - (t)->nodes); \
                if (ni_ <= 0xFFFF) \
                    *(wp) = TK_KEYNODE(TK_KEY(w_), ni_); \
            } \
        } \
    } while (0)


#endif
