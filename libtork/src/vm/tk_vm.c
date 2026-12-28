/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The interpreter (docs/internals/instructions.md) and the semantics of every operation,
** with its behaviour and messages (docs/language/README.md).
**
** Handlers put the expected case first and leave everything else to the
** out-of-line functions at the top of this file. The program counter,
** register base and constants are locals of the loop, written back to the
** frame only before something that can raise or move the stack.
*/
#include <math.h>
#include <stdio.h>

#include "tk_func.h"
#include "tk_gc.h"
#include "tk_mem.h"
#include "tk_string.h"
#include "tk_table.h"
#include "tk_vm.h"
#include "tk_vmops.h"

const char *const tki_typenames[TKI_NTAGS] = {
    "nil", "boolean", "number", "integer", "vector", "userdata", "string",
    "table", "function", "userdata", "buffer", "thread", "proto", "upval",
    "deadkey",
    "function" /* TKI_TNAMECALL: a method between SELF and its CALL */
};

/* ---- Metatables. ---- */

tki_Table *tki_getmetatable(tki_Global *g, const tk_Value *v)
{
    switch (v->tag) {
    case TKI_TTABLE:
        return tki_tabv(v)->meta;
    case TKI_TUSERDATA:
        return tki_udv(v)->meta;
    default:
        return g->typemt[v->tag];
    }
}

const tk_Value *tki_gettmbyobj(tk_State *L, const tk_Value *v, int event)
{
    tki_Table *mt = tki_getmetatable(L->g, v);
    const tk_Value *tm;
    if (mt == NULL)
        return NULL;
    tm = tki_tgetstr(mt, L->g->tmname[event]);
    return tki_isnil(tm) ? NULL : tm;
}

const char *tki_objtypename(tk_State *L, const tk_Value *v)
{
    if (v->tag == TKI_TTABLE || (v->tag == TKI_TUSERDATA && tki_udtag(tki_udv(v)) != TKI_UTAG_PROXY)) {
        const tk_Value *t = tki_gettmbyobj(L, v, TKI_TM_TYPE);
        if (t && t->tag == TKI_TSTRING)
            return tki_strdata(tki_strv(t));
    } else if (v->tag == TKI_TLIGHTUD && v->x.ltag < TK_LUTAG_LIMIT && L->g->tags &&
               L->g->tags->ludname[v->x.ltag]) {
        return tki_strdata(L->g->tags->ludname[v->x.ltag]);
    }
    return tki_typenames[v->tag];
}

/* ---- Errors. ---- */

TKI_COLD void tki_typeerror(tk_State *L, const tk_Value *v, const char *op)
{
    tki_runerror(L, "attempt to %s a %s value", op, tki_objtypename(L, v));
}

TKI_COLD void tki_indexerror(tk_State *L, const tk_Value *t, const tk_Value *k)
{
    if (k->tag == TKI_TSTRING && tki_strv(k)->len <= 64)
        tki_runerror(L, "attempt to index %s with '%s'", tki_objtypename(L, t),
                     tki_strdata(tki_strv(k)));
    tki_runerror(L, "attempt to index %s with %s", tki_objtypename(L, t), tki_objtypename(L, k));
}

static TKI_NORETURN void aritherror(tk_State *L, const tk_Value *a, const tk_Value *b, int event)
{
    const char *ta = tki_objtypename(L, a), *tb = tki_objtypename(L, b);
    const char *op = tki_strdata(L->g->tmname[event]) + 2;
    if (ta == tb)
        tki_runerror(L, "attempt to perform arithmetic (%s) on %s", op, ta);
    tki_runerror(L, "attempt to perform arithmetic (%s) on %s and %s", op, ta, tb);
}

static TKI_NORETURN void ordererror(tk_State *L, const tk_Value *a, const tk_Value *b, int event)
{
    tki_runerror(L, "attempt to compare %s %s %s", tki_objtypename(L, a),
                 event == TKI_TM_LT ? "<" : event == TKI_TM_LE ? "<=" : "==", tki_objtypename(L, b));
}

/* ---- Calling metamethods. The function and its arguments are pushed
   above the top; the results replace them. ---- */

/* f(a, b) with one result, stored at the stack offset res. */
static void calltm1(tk_State *L, const tk_Value *f, const tk_Value *a, const tk_Value *b, uint32_t res)
{
    tk_Value fv = *f, av = *a, bv = *b, *top;
    tki_checkstack(L, 3);
    top = L->top;
    top[0] = fv;
    top[1] = av;
    top[2] = bv;
    L->top = top + 3;
    tki_call(L, top, 1);
    L->top--;
    L->stack[res] = *L->top;
}

/* f(a, b, c) with no results. */
static void calltm0(tk_State *L, const tk_Value *f, const tk_Value *a, const tk_Value *b, const tk_Value *c)
{
    tk_Value fv = *f, av = *a, bv = *b, cv = *c, *top;
    tki_checkstack(L, 4);
    top = L->top;
    top[0] = fv;
    top[1] = av;
    top[2] = bv;
    top[3] = cv;
    L->top = top + 4;
    tki_call(L, top, 0);
}

/* The truth of f(a, b). */
static int calltmbool(tk_State *L, const tk_Value *f, const tk_Value *a, const tk_Value *b)
{
    uint32_t res = tki_stackidx(L, L->top);
    tki_checkstack(L, 4);
    L->top++;
    calltm1(L, f, a, b, res);
    L->top--;
    return !tki_isfalse(L->stack + res);
}

/* ---- Indexing (chains: __index and __newindex may be tables or
   functions, followed up to a limit). ---- */


void tki_gettable(tk_State *L, const tk_Value *t0, const tk_Value *k0, uint32_t res)
{
    tk_Value t = *t0, k = *k0;
    int loop;
    if (t.tag == TKI_TVECTOR && tki_veccomponent(&t, &k, L->stack + res))
        return;
    for (loop = 0; loop < TKI_MAXTAGLOOP; loop++) {
        const tk_Value *tm;
        if (t.tag == TKI_TTABLE) {
            tki_Table *h = tki_tabv(&t);
            const tk_Value *v = tki_tget(h, &k);
            if (!tki_isnil(v) || (tm = tki_fasttm(L->g, h->meta, TKI_TM_INDEX)) == NULL) {
                L->stack[res] = *v;
                return;
            }
        } else if ((tm = tki_gettmbyobj(L, &t, TKI_TM_INDEX)) == NULL) {
            tki_indexerror(L, &t, &k);
        }
        if (tm->tag == TKI_TFUNCTION) {
            calltm1(L, tm, &t, &k, res);
            return;
        }
        t = *tm;
    }
    tki_runerror(L, "'__index' chain too long; possible loop");
}

void tki_rawset(tk_State *L, tki_Table *t, const tk_Value *k, const tk_Value *v)
{
    if (t->flags & TKI_TF_READONLY)
        tki_runerror(L, "attempt to modify a readonly table");
    if (k->tag == TKI_TNIL)
        tki_runerror(L, "table index is nil");
    if (k->tag == TKI_TNUMBER && k->u.num != k->u.num)
        tki_runerror(L, "table index is NaN");
    if (k->tag == TKI_TVECTOR && (k->u.vec[0] != k->u.vec[0] || k->u.vec[1] != k->u.vec[1] ||
                                  k->x.vz != k->x.vz))
        tki_runerror(L, "table index contains NaN");
    if (tki_isnil(v)) {
        /* Storing nil never adds a key. */
        const tk_Value *old = tki_tget(t, k);
        if (old != &tki_nilvalue)
            tki_setnil((tk_Value *)old);
        return;
    }
    *tki_tset(L, t, k) = *v;
    tki_barriert(L->g, t, k);
    tki_barriert(L->g, t, v);
}

/* A cached layout, or the template of the canonical constructor's first
   TOBJ with parameter zero as its metatable (docs/internals/compiler.md).
   Exposing a metatable inspects that metatable rather than instance fields. */
static TKI_COLD const tki_Table *classlayout(tki_Global *g, const tki_Table *type, int exposed)
{
    const tk_Value *layout;
    const tki_Proto *p;
    uint32_t insn, index;
    if (!exposed) {
        layout = tki_tgetstr(type, g->fieldsname);
        if (layout->tag == TKI_TTABLE && (tki_tabv(layout)->flags & TKI_TF_READONLY) &&
            (tki_tabv(layout)->h.gcbits & TKI_TYPEDOBJ))
            return tki_tabv(layout);
    }
    if (!type->meta)
        return NULL;
    layout = tki_tgetstr(type->meta, g->fieldsname);
    if (layout->tag == TKI_TTABLE && (tki_tabv(layout)->flags & TKI_TF_READONLY) &&
        (tki_tabv(layout)->h.gcbits & TKI_TYPEDOBJ))
        return tki_tabv(layout);
    layout = tki_tgetstr(type->meta, g->tmname[TKI_TM_CALL]);
    if (layout->tag != TKI_TFUNCTION || tki_clv(layout)->isc)
        return NULL;
    p = ((const tki_LClosure *)tki_clv(layout))->p;
    if (p->ncode < 2)
        return NULL;
    insn = p->code[0];
    if (TK_OP(insn) == TK_OP_BREAK && p->dbg && p->dbg->ops)
        insn = (insn & ~0xffu) | p->dbg->ops[0];
    if (TK_OP(insn) != TK_OP_TOBJ || TK_B(insn) != 0)
        return NULL;
    index = p->code[1];
    return index < p->nk && p->k[index].tag == TKI_TTABLE ? tki_tabv(&p->k[index]) : NULL;
}

TKI_COLD void tki_keepclasslayout(tk_State *L, tki_Table *type, tki_Table *target)
{
    const tki_Table *layout;
    tk_Value value;
    /* An instance's metatable is another TOBJ table; a type's own small
       metatable is made by TNEW. Do not attach type metadata to instances. */
    if (!(type->h.gcbits & TKI_TYPEDOBJ) || !type->meta ||
        (type->meta->h.gcbits & TKI_TYPEDOBJ))
        return;
    layout = classlayout(L->g, type, 1);
    if (!layout || (target->flags & TKI_TF_READONLY))
        return;
    ((tki_Table *)layout)->h.gcbits |= TKI_TYPEDOBJ;
    tki_settab(&value, (tki_Table *)layout);
    *tki_tsetstr(L, target, L->g->fieldsname) = value;
    tki_barriert(L->g, target, &value);
}

TKI_COLD void tki_classdefaults(tk_State *L, tki_Table *object, tki_Table *type)
{
    int loop;
    uint32_t j;
    tki_String *supername = tki_newstr(L, "__super");
    /* Hold nil keys through resizes, as the bytecode loader does for a
       template. No Tork code or collection runs before these are reset. */
    for (j = 0; j < tki_nodecap(object); j++)
        if (tki_isnil(&object->nodes[j].val) && tki_keytag(&object->nodes[j].key) == TKI_TSTRING)
            tki_settab(&object->nodes[j].val, object);
    for (loop = 0; type && loop < TKI_MAXTAGLOOP; loop++) {
        const tk_Value *parent = tki_tgetstr(type, supername);
        const tki_Table *layout;
        uint32_t i;
        if (parent->tag != TKI_TTABLE)
            break;
        type = tki_tabv(parent);
        layout = classlayout(L->g, type, 0);
        if (!layout)
            continue;
        for (i = 0; i < tki_nodecap(layout); i++) {
            const tki_Node *n = &layout->nodes[i];
            if (tki_keytag(&n->key) == TKI_TSTRING &&
                tki_tgetstr(object, tki_strv(&n->key)) == &tki_nilvalue) {
                tk_Value value = n->val;
                if (tki_isnil(&value))
                    tki_settab(&value, object);
                *tki_tsetstr(L, object, tki_strv(&n->key)) = value;
                tki_barrierobj(L->g, &object->h, n->key.u.obj);
                tki_barriert(L->g, object, &value);
            }
        }
    }
    for (j = 0; j < tki_nodecap(object); j++)
        if (object->nodes[j].val.tag == TKI_TTABLE && tki_tabv(&object->nodes[j].val) == object)
            tki_setnil(&object->nodes[j].val);
}

/* Stored-property membership, including nil defaults: explicit subscript
   metadata first, otherwise a shared constructor layout, along the chain. */
static int isfield(tki_Global *g, const tki_Table *h, const tk_Value *k)
{
    const tki_Table *m = h->meta;
    int loop;
    if (k->tag != TKI_TSTRING)
        return 0;
    for (loop = 0; m && loop < TKI_MAXTAGLOOP; loop++) {
        const tk_Value *up, *fields = tki_tgetstr(m, g->fieldsname);
        if (fields->tag == TKI_TTABLE) {
            if (tki_tgetstr(tki_tabv(fields), tki_strv(k)) != &tki_nilvalue)
                return 1;
        } else {
            const tki_Table *layout = classlayout(g, m, 0);
            if (layout && tki_tgetstr(layout, tki_strv(k)) != &tki_nilvalue)
                return 1;
        }
        if (m->meta == NULL)
            return 0;
        up = tki_tgetstr(m->meta, g->tmname[TKI_TM_INDEX]);
        m = up->tag == TKI_TTABLE ? tki_tabv(up) : NULL;
    }
    return 0;
}

void tki_settable(tk_State *L, const tk_Value *t0, const tk_Value *k0, const tk_Value *v0)
{
    tk_Value t = *t0, k = *k0, v = *v0;
    int loop;
    for (loop = 0; loop < TKI_MAXTAGLOOP; loop++) {
        const tk_Value *tm;
        if (t.tag == TKI_TTABLE) {
            tki_Table *h = tki_tabv(&t);
            const tk_Value *old = tki_tget(h, &k);
            if (!tki_isnil(old) || (tm = tki_fasttm(L->g, h->meta, TKI_TM_NEWINDEX)) == NULL ||
                ((h->h.gcbits & TKI_TYPEDOBJ) && isfield(L->g, h, &k))) {
                if (h->flags & TKI_TF_READONLY)
                    tki_runerror(L, "attempt to modify a readonly table");
                if (old != &tki_nilvalue) {
                    *(tk_Value *)old = v;
                    tki_barriert(L->g, h, &v);
                    return;
                }
                tki_rawset(L, h, &k, &v);
                return;
            }
        } else if ((tm = tki_gettmbyobj(L, &t, TKI_TM_NEWINDEX)) == NULL) {
            tki_indexerror(L, &t, &k);
        }
        if (tm->tag == TKI_TFUNCTION) {
            calltm0(L, tm, &t, &k, &v);
            return;
        }
        t = *tm;
    }
    tki_runerror(L, "'__newindex' chain too long; possible loop");
}

/* ---- Comparison. ---- */

int tki_rawequal(const tk_Value *a, const tk_Value *b)
{
    if (a->tag != b->tag)
        return 0;
    switch (a->tag) {
    case TKI_TNIL:
        return 1;
    case TKI_TBOOLEAN:
        return a->u.b == b->u.b;
    case TKI_TNUMBER:
        return a->u.num == b->u.num;
    case TKI_TINTEGER:
        return a->u.i64 == b->u.i64;
    case TKI_TVECTOR:
        return a->u.vec[0] == b->u.vec[0] && a->u.vec[1] == b->u.vec[1] && a->x.vz == b->x.vz;
    case TKI_TLIGHTUD:
        return a->u.ptr == b->u.ptr && a->x.ltag == b->x.ltag;
    default:
        return a->u.obj == b->u.obj;
    }
}

/* __eq when both metatables give the same metamethod. */
static const tk_Value *eqtm(tk_State *L, tki_Table *m1, tki_Table *m2)
{
    const tk_Value *t1 = tki_fasttm(L->g, m1, TKI_TM_EQ), *t2;
    if (t1 == NULL)
        return NULL;
    if (m1 == m2)
        return t1;
    t2 = tki_fasttm(L->g, m2, TKI_TM_EQ);
    return t2 && tki_rawequal(t1, t2) ? t1 : NULL;
}

static int equal(tk_State *L, const tk_Value *a, const tk_Value *b, int depth);

/* Two structs of one type are equal when their properties are
   (docs/language/types.md#struct). The values stay reachable through a and b's
   tables, which a metamethod may only change, not move. */
static int structequal(tk_State *L, const tk_Value *a, const tk_Value *b, int depth)
{
    const tki_Table *s, *t;
    uint32_t i;
    if (!tki_valisstruct(a) || !tki_valisstruct(b))
        return 0;
    s = tki_tabv(a);
    t = tki_tabv(b);
    if (s->meta != t->meta)
        return 0;
    if (depth >= TKI_MAXSTRUCTDEPTH)
        tki_runerror(L, "structs are nested too deeply");
    for (i = 0; i < tki_nodecap(s); i++) {
        const tki_Node *n = &s->nodes[i];
        tk_Value x = n->val, y;
        if (tki_keytag(&n->key) != TKI_TSTRING)
            continue;
        y = *tki_tgetstr(t, (const tki_String *)(const void *)n->key.u.obj);
        if (!equal(L, &x, &y, depth + 1))
            return 0;
    }
    return 1;
}

static int equal(tk_State *L, const tk_Value *a, const tk_Value *b, int depth)
{
    const tk_Value *tm;
    tk_Value x, y;
    if (a->tag != b->tag)
        return 0;
    if (a->tag == TKI_TTABLE && (a->u.obj != b->u.obj || tki_isstruct(tki_tabv(a))))
        tm = eqtm(L, tki_tabv(a)->meta, tki_tabv(b)->meta);
    else if (a->tag == TKI_TUSERDATA && a->u.obj != b->u.obj)
        tm = eqtm(L, tki_udv(a)->meta, tki_udv(b)->meta);
    else
        return tki_rawequal(a, b);
    if (tm == NULL)
        return structequal(L, a, b, depth);
    x = *a;
    y = *b;
    return calltmbool(L, tm, &x, &y);
}

int tki_equal(tk_State *L, const tk_Value *a, const tk_Value *b)
{
    return equal(L, a, b, 0);
}

static int strcmpv(const tki_String *a, const tki_String *b)
{
    size_t n = a->len < b->len ? a->len : b->len;
    int r;
    if (a == b)
        return 0;
    r = memcmp(tki_strdata(a), tki_strdata(b), n);
    if (r != 0)
        return r;
    return a->len == b->len ? 0 : a->len < b->len ? -1 : 1;
}

/* The order metamethod when both operands have the same one; -1 when
   they do not. */
static int ordertm(tk_State *L, const tk_Value *a, const tk_Value *b, int event)
{
    const tk_Value *t1 = tki_gettmbyobj(L, a, event), *t2;
    tk_Value f, x, y;
    if (t1 == NULL)
        return -1;
    t2 = tki_gettmbyobj(L, b, event);
    if (t2 == NULL || !tki_rawequal(t1, t2))
        return -1;
    f = *t1;
    x = *a;
    y = *b;
    return calltmbool(L, &f, &x, &y);
}

int tki_lessthan(tk_State *L, const tk_Value *a, const tk_Value *b)
{
    int r;
    if (a->tag != b->tag)
        ordererror(L, a, b, TKI_TM_LT);
    if (a->tag == TKI_TNUMBER)
        return a->u.num < b->u.num;
    if (a->tag == TKI_TINTEGER)
        return a->u.i64 < b->u.i64;
    if (a->tag == TKI_TSTRING)
        return strcmpv(tki_strv(a), tki_strv(b)) < 0;
    if ((r = ordertm(L, a, b, TKI_TM_LT)) < 0)
        ordererror(L, a, b, TKI_TM_LT);
    return r;
}

int tki_lessequal(tk_State *L, const tk_Value *a, const tk_Value *b)
{
    int r;
    if (a->tag != b->tag)
        ordererror(L, a, b, TKI_TM_LE);
    if (a->tag == TKI_TNUMBER)
        return a->u.num <= b->u.num;
    if (a->tag == TKI_TINTEGER)
        return a->u.i64 <= b->u.i64;
    if (a->tag == TKI_TSTRING)
        return strcmpv(tki_strv(a), tki_strv(b)) <= 0;
    if ((r = ordertm(L, a, b, TKI_TM_LE)) >= 0)
        return r;
    /* Without __le, a <= b is not (b < a). */
    if ((r = ordertm(L, b, a, TKI_TM_LT)) < 0)
        ordererror(L, a, b, TKI_TM_LE);
    return !r;
}

/* ---- Arithmetic. ---- */

int tki_tonumber(const tk_Value *v, double *n)
{
    if (v->tag == TKI_TNUMBER) {
        *n = v->u.num;
        return 1;
    }
    return v->tag == TKI_TSTRING && tki_str2num(tki_strdata(tki_strv(v)), n);
}

static double numop(int event, double a, double b)
{
    switch (event) {
    case TKI_TM_ADD: return a + b;
    case TKI_TM_SUB: return a - b;
    case TKI_TM_MUL: return a * b;
    case TKI_TM_DIV: return a / b;
    case TKI_TM_IDIV: return floor(a / b);
    case TKI_TM_MOD: return a - floor(a / b) * b;
    case TKI_TM_POW: return b == 2 ? a * a : pow(a, b);
    default: return -a; /* TKI_TM_UNM */
    }
}

/* Vector arithmetic: v+v v-v -v v*v v/v v~/v, and a number with
   *, / and ~/ on either side. */
static int vecop(tk_Value *r, const tk_Value *a, const tk_Value *b, int event)
{
    double s;
    float x0, x1, x2, y0, y1, y2;
    if (a->tag == TKI_TVECTOR && b->tag == TKI_TVECTOR) {
        if (event == TKI_TM_MOD || event == TKI_TM_POW)
            return 0;
        y0 = b->u.vec[0]; y1 = b->u.vec[1]; y2 = b->x.vz;
        x0 = a->u.vec[0]; x1 = a->u.vec[1]; x2 = a->x.vz;
    } else if (a->tag == TKI_TVECTOR && (b->tag == TKI_TNUMBER ? (s = b->u.num, 1) : tki_tonumber(b, &s))) {
        if (event != TKI_TM_MUL && event != TKI_TM_DIV && event != TKI_TM_IDIV)
            return 0;
        x0 = a->u.vec[0]; x1 = a->u.vec[1]; x2 = a->x.vz;
        y0 = y1 = y2 = (float)s;
    } else if (b->tag == TKI_TVECTOR && (a->tag == TKI_TNUMBER ? (s = a->u.num, 1) : tki_tonumber(a, &s))) {
        if (event != TKI_TM_MUL && event != TKI_TM_DIV && event != TKI_TM_IDIV)
            return 0;
        x0 = x1 = x2 = (float)s;
        y0 = b->u.vec[0]; y1 = b->u.vec[1]; y2 = b->x.vz;
    } else {
        return 0;
    }
    switch (event) {
    case TKI_TM_ADD: tki_setvec(r, x0 + y0, x1 + y1, x2 + y2); break;
    case TKI_TM_SUB: tki_setvec(r, x0 - y0, x1 - y1, x2 - y2); break;
    case TKI_TM_MUL: tki_setvec(r, x0 * y0, x1 * y1, x2 * y2); break;
    case TKI_TM_DIV: tki_setvec(r, x0 / y0, x1 / y1, x2 / y2); break;
    case TKI_TM_IDIV:
        tki_setvec(r, (float)floor((double)x0 / (double)y0), (float)floor((double)x1 / (double)y1),
                   (float)floor((double)x2 / (double)y2));
        break;
    default: tki_setvec(r, -x0, -x1, -x2); break;
    }
    return 1;
}

/* Two integers (docs/language/values.md): + - * and unary - wrap, / truncates,
   ~/ floors, % takes the divisor's sign. ^ is not defined (returns 0). */
static int intop(tk_State *L, tk_Value *r, const tk_Value *a, const tk_Value *b, int event)
{
    int64_t x, y, q;
    if (a->tag != TKI_TINTEGER || b->tag != TKI_TINTEGER || event == TKI_TM_POW)
        return 0;
    x = a->u.i64;
    y = b->u.i64;
    switch (event) {
    case TKI_TM_ADD: q = (int64_t)((uint64_t)x + (uint64_t)y); break;
    case TKI_TM_SUB: q = (int64_t)((uint64_t)x - (uint64_t)y); break;
    case TKI_TM_MUL: q = (int64_t)((uint64_t)x * (uint64_t)y); break;
    case TKI_TM_UNM: q = (int64_t)(0 - (uint64_t)x); break;
    default:
        if (y == 0)
            tki_runerror(L, "division by zero");
        if (y == -1 && x == INT64_MIN) {
            if (event != TKI_TM_MOD)
                tki_runerror(L, "integer overflow");
            q = 0;
            break;
        }
        if (event == TKI_TM_DIV) {
            q = x / y;
        } else if (event == TKI_TM_IDIV) {
            q = x / y;
            if (x % y != 0 && (x < 0) != (y < 0))
                q--;
        } else {
            q = x % y;
            if (q != 0 && (x < 0) != (y < 0))
                q += y;
        }
        break;
    }
    tki_setint(r, q);
    return 1;
}

void tki_arith(tk_State *L, uint32_t res, const tk_Value *a, const tk_Value *b, int event)
{
    double x, y;
    tk_Value r;
    const tk_Value *tm;
    if (vecop(&r, a, b, event)) {
        L->stack[res] = r;
        return;
    }
    if (tki_tonumber(a, &x) && tki_tonumber(b, &y)) {
        tki_setnum(L->stack + res, numop(event, x, y));
        return;
    }
    if (intop(L, &r, a, b, event)) {
        L->stack[res] = r;
        return;
    }
    tm = tki_gettmbyobj(L, a, event);
    if (tm == NULL)
        tm = tki_gettmbyobj(L, b, event);
    if (tm == NULL)
        aritherror(L, a, b, event);
    {
        tk_Value f = *tm, x1 = *a, y1 = *b;
        calltm1(L, &f, &x1, &y1, res);
    }
}

void tki_objlen(tk_State *L, uint32_t res, const tk_Value *v)
{
    const tk_Value *tm;
    switch (v->tag) {
    case TKI_TSTRING:
        tki_setnum(L->stack + res, (double)tki_strv(v)->len);
        return;
    case TKI_TTABLE:
        tm = tki_fasttm(L->g, tki_tabv(v)->meta, TKI_TM_LEN);
        if (tm == NULL) {
            tki_setnum(L->stack + res, (double)tki_len(tki_tabv(v)));
            return;
        }
        break;
    default:
        tm = tki_gettmbyobj(L, v, TKI_TM_LEN);
        if (tm == NULL)
            tki_typeerror(L, v, "get length of");
        break;
    }
    {
        tk_Value f = *tm, x = *v;
        calltm1(L, &f, &x, &x, res);
        if (L->stack[res].tag != TKI_TNUMBER)
            tki_runerror(L, "'__len' must return a number");
    }
}

/* ---- Strings. ---- */

int tki_tostringinplace(tk_State *L, tk_Value *v)
{
    char buf[TKI_MAXNUM2STR];
    int n;
    if (v->tag != TKI_TNUMBER)
        return 0;
    n = tki_num2str(buf, v->u.num);
    tki_setstr(v, tki_newlstr(L, buf, (size_t)n));
    return 1;
}

#define tostr(L, v) ((v)->tag == TKI_TSTRING || tki_tostringinplace(L, v))

void tki_concat(tk_State *L, int total)
{
    tki_Global *g = L->g;
    do {
        tk_Value *top = L->top;
        int n = 2;
        if (!(top[-2].tag == TKI_TSTRING || top[-2].tag == TKI_TNUMBER) || !tostr(L, &top[-1])) {
            const tk_Value *tm = tki_gettmbyobj(L, &top[-2], TKI_TM_CONCAT);
            if (tm == NULL)
                tm = tki_gettmbyobj(L, &top[-1], TKI_TM_CONCAT);
            if (tm == NULL)
                tki_runerror(L, "attempt to concatenate %s with %s", tki_objtypename(L, &top[-2]),
                             tki_objtypename(L, &top[-1]));
            {
                tk_Value f = *tm, a = top[-2], b = top[-1];
                calltm1(L, &f, &a, &b, tki_stackidx(L, top - 2));
            }
        } else if (tki_strv(&top[-1])->len == 0) {
            (void)tostr(L, &top[-2]);
        } else {
            size_t len = tki_strv(&top[-1])->len;
            int i;
            char *p;
            for (n = 1; n < total && tostr(L, &top[-n - 1]); n++) {
                size_t l = tki_strv(&top[-n - 1])->len;
                if (l >= 0x7FFFFFFFu - len)
                    tki_runerror(L, "string length overflow");
                len += l;
            }
            if (len > TKI_MAXSMALL) {
                /* Long: built in its own object, with no copy. */
                tki_String *r = tki_strbegin(L, len);
                p = tki_strdata(r);
                for (i = n; i > 0; i--) {
                    tki_String *s = tki_strv(&top[-i]);
                    memcpy(p, tki_strdata(s), s->len);
                    p += s->len;
                }
                tki_setstr(&top[-n], tki_strend(L, r));
            } else {
                p = tki_sbreserve(L, len);
                for (i = n; i > 0; i--) {
                    tki_String *s = tki_strv(&top[-i]);
                    memcpy(p, tki_strdata(s), s->len);
                    p += s->len;
                }
                tki_sbadvance(g, len);
                tki_setstr(&top[-n], tki_sbfinish(L));
            }
        }
        total -= n - 1;
        L->top -= n - 1;
    } while (total > 1);
}

void tki_tostringany(tk_State *L, const tk_Value *v0)
{
    tk_Value v = *v0;
    const tk_Value *tm = tki_gettmbyobj(L, &v, TKI_TM_TOSTRING);
    char buf[TKI_MAXNUM2STR + 64];
    int n;
    tki_checkstack(L, 2);
    if (tm) {
        tk_Value f = *tm;
        uint32_t res = tki_stackidx(L, L->top);
        L->top++;
        calltm1(L, &f, &v, &v, res);
        if (L->stack[res].tag != TKI_TSTRING)
            tki_runerror(L, "'__tostring' must return a string");
        return;
    }
    switch (v.tag) {
    case TKI_TNIL:
        tki_setstr(L->top, tki_newstr(L, "nil"));
        break;
    case TKI_TBOOLEAN:
        tki_setstr(L->top, tki_newstr(L, v.u.b ? "true" : "false"));
        break;
    case TKI_TNUMBER:
        n = tki_num2str(buf, v.u.num);
        tki_setstr(L->top, tki_newlstr(L, buf, (size_t)n));
        break;
    case TKI_TINTEGER:
        n = tki_int2str(buf, v.u.i64);
        tki_setstr(L->top, tki_newlstr(L, buf, (size_t)n));
        break;
    case TKI_TSTRING:
        *L->top = v;
        break;
    case TKI_TVECTOR: {
        char a[TKI_MAXNUM2STR], b[TKI_MAXNUM2STR], c[TKI_MAXNUM2STR];
        tki_num2str(a, v.u.vec[0]);
        tki_num2str(b, v.u.vec[1]);
        tki_num2str(c, v.x.vz);
        n = snprintf(buf, sizeof buf, "%s, %s, %s", a, b, c);
        tki_setstr(L->top, tki_newlstr(L, buf, (size_t)n));
        break;
    }
    default: {
        const tk_Value *name = tki_gettmbyobj(L, &v, TKI_TM_NAME);
        const char *tn = name && name->tag == TKI_TSTRING ? tki_strdata(tki_strv(name))
                                                          : tki_objtypename(L, &v);
        const void *p = v.tag == TKI_TLIGHTUD ? v.u.ptr : (const void *)v.u.obj;
        if (L->g->ptrencode)
            n = snprintf(buf, sizeof buf, "%.40s: 0x%llx", tn,
                         (unsigned long long)tk_encodepointer(L, (uintptr_t)p));
        else
            n = snprintf(buf, sizeof buf, "%.40s: %p", tn, p);
        tki_setstr(L->top, tki_newlstr(L, buf, (size_t)n));
        break;
    }
    }
    L->top++;
}



/* ---- Protected regions (docs/internals/instructions.md). ---- */

static void pushhandler(tk_State *L, uint8_t reg, const uint32_t *target)
{
    tki_Handler *h;
    if (L->nhandlers == L->hcap) {
        uint32_t n = L->hcap ? L->hcap * 2 : 4;
        L->handlers = (tki_Handler *)tki_realloc(L, L->handlers, L->hcap * sizeof(tki_Handler),
                                                 n * sizeof(tki_Handler), L->memcat);
        L->hcap = n;
    }
    h = &L->handlers[L->nhandlers++];
    h->frame = (uint32_t)(L->ci - L->frames);
    h->reg = reg;
    h->pad = 0;
    h->pad16 = 0;
    h->pc = target;
}

/* An error reached the tki_execute that runs frames from `entry` on, at
   nccalls C levels: when the innermost handler is in one of them, unwind to
   it and return 1. */
static int catcherror(tk_State *L, uint32_t entry, int status, uint16_t nccalls, uint16_t baseccalls)
{
    tki_Handler *h;
    tki_Frame *ci;
    tk_Value err;
    if (L->nhandlers == 0 || status == TK_ERRABORT)
        return 0;
    h = &L->handlers[L->nhandlers - 1];
    if (h->frame < entry)
        return 0;
    if (L->g->cb.debugprotectederror) {
        /* Before the frames unwind, so a debugger sees where it failed; a
           break is ignored here (docs/embedding/c-api.md). */
        uint8_t st = L->status;
        L->nccalls = nccalls;
        L->baseccalls = baseccalls;
        L->g->cb.debugprotectederror(L);
        L->status = st;
    }
    err = tki_errvalue(L, status);
    ci = L->frames + h->frame;
    tki_closeupvals(L, L->stack + ci->base + h->reg);
    L->ci = ci;
    L->nccalls = nccalls;
    L->baseccalls = baseccalls;
    L->nhandlers--;
    L->stack[ci->base + h->reg] = err;
    ci->u.pc = h->pc;
    L->top = L->stack + ci->top;
    return 1;
}


/* ---- The loop. ---- */

#if TORK_USE_COMPUTED_GOTO
#define VM_GOTO 1
/* Label addresses are the one extension, and only on this path. */
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wgnu-label-as-value"
#elif defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wpedantic"
#endif
#endif

#ifdef VM_GOTO
/* Each handler fetches its own instruction, so the dispatch at the end of a
   handler is only the jump: it stays one indirect branch per handler
   instead of being merged into a shared one. */
#define VM_CASE(op) \
    L_##op: \
    i = *pc++;
#if defined(__aarch64__) || defined(__x86_64__)
/* An empty asm with a different constant at each site, between the load of
   the target and the jump: clang's tail merging would otherwise fold the
   identical "load, jump" tails into one shared indirect branch, which costs
   the interpreter its per-handler branch prediction. */
#define VM_NEXT() \
    do { \
        void *vm_to_ = dt[TK_OP(*pc)]; \
        __asm__ volatile("" : "+r"(vm_to_) : "i"(__COUNTER__)); \
        goto *vm_to_; \
    } while (0)
#else
#define VM_NEXT() goto *dt[TK_OP(*pc)]
#endif
#define VM_DISPATCH() VM_NEXT();
#else
#define VM_CASE(op) case TK_OP_##op:
#define VM_NEXT() goto next
#define VM_DISPATCH() \
    next: \
    i = *pc++; \
    redispatch: \
    switch (TK_OP(i))
#endif

/* A conditional jump: each outcome dispatches on its own, so the compiler
   keeps a predicted branch instead of selecting pc from the condition, which
   would make the next dispatch wait for it. */
#define VM_BRANCH(cond, taken, nottaken) \
    do { \
        if (cond) { \
            pc += (taken); \
            VM_NEXT(); \
        } \
        pc += (nottaken); \
        VM_NEXT(); \
    } while (0)

/* The interrupt flag (docs/embedding/sandbox.md), read at loop back-edges and calls.
   The callback sees the frame at the current instruction, so an error it
   raises has that line; a yield resumes at target. */
#define VM_INTERRUPT(target) \
    do { \
        if (tki_unlikely(g->interruptreq)) { \
            VM_PROTECT(tki_interrupt(L)); \
            if (tki_suspended(L)) { \
                L->ci[-1].u.pc = (target); \
                return RUN_YIELD; \
            } \
        } \
    } while (0)

#define RA (base + TK_A(i))
/* Jump offset of a D whose bit 0 is a flag. */
#define FOROFF(d) (((d) - ((d) & 1)) / 2)
#define RB (base + TK_B(i))
#define RC (base + TK_C(i))

/* Before anything that may raise, call or move the stack. */
#define SAVEPC() (ci->u.pc = pc)
#define VM_PROTECT(x) \
    do { \
        SAVEPC(); \
        x; \
        ci = L->ci; \
        base = L->stack + ci->base; \
    } while (0)
#define VM_GCCHECK() \
    do { \
        if (tki_unlikely(g->totalbytes >= g->gcthreshold) && !g->gcstopped) \
            VM_PROTECT(tki_gcstep(L)); \
    } while (0)

/* State of the current frame, after a call or return. */
#define LOADFRAME() \
    do { \
        cl = (tki_LClosure *)tki_clv(L->stack + ci->func); \
        k = cl->p->k; \
        base = L->stack + ci->base; \
        pc = ci->u.pc; \
    } while (0)

/* String field lookup with the instruction's cache: word 1, at wp, holds the
   node index of its last hit (docs/internals/tables.md). */
/* ---- Debugging (docs/embedding/c-api.md). ---- */

static TKI_NOINLINE int runhook(tk_State *L, tk_Hook h)
{
    tki_callhook(L, h, NULL);
    return L->status;
}

/* Word 1 of the instruction being run. */
#define WORD1 ((uint32_t *)(uintptr_t)(pc - 1))

/* Runs frames from entry on until a fresh frame returns (RUN_DONE), a TRY
   needs errors caught here (RUN_ARM; it is then rerun from the same
   instruction), or a call yields (RUN_YIELD). */
enum { RUN_DONE, RUN_ARM, RUN_YIELD };
static int run(tk_State *L, uint32_t entry)
{
#ifdef VM_GOTO
#define TK_OPLABEL(name, words) &&L_##name,
    static void *const disp[TK_NOPCODES] __attribute__((aligned(64))) = {TK_OPCODES(TK_OPLABEL)};
    /* Dispatch through a local: the compiler may keep the table's address
       in a register instead of forming it at every jump. */
    void *const *const dt = disp;
#undef TK_OPLABEL
#endif
    tki_Global *g = L->g;
    tki_Frame *ci = L->ci;
    tki_LClosure *cl;
    const tk_Value *k;
    tk_Value *base;
    const uint32_t *pc;
    uint32_t i;

    LOADFRAME();

    for (;;) {
        VM_DISPATCH()
        {
        VM_CASE(NOP)
            VM_NEXT();

        VM_CASE(MOV)
            *RA = *RB;
            VM_NEXT();

        VM_CASE(COPY) {
            const tk_Value *rb = RB;
            if (tki_unlikely(tki_valisstruct(rb))) {
                tki_Table *t;
                SAVEPC();
                t = tki_copystruct(L, tki_tabv(rb));
                tki_settab(RA, t);
                VM_GCCHECK();
                VM_NEXT();
            }
            *RA = *rb;
            VM_NEXT();
        }

        VM_CASE(TGETC) {
            const tk_Value *v;
            tk_Value *rb = RB, *rc = RC;
            if (tki_likely(rb->tag == TKI_TTABLE)) {
                tki_Table *t = tki_tabv(rb);
                
                uint32_t ai;
                if (rc->tag == TKI_TNUMBER && tki_arrayindex(rc->u.num, t->asize, &ai))
                    v = &t->array[ai];
                else
                    v = tki_tget(t, rc);
                if (tki_likely(!tki_isnil(v)) || tki_fasttm(g, t->meta, TKI_TM_INDEX) == NULL) {
                    if (tki_unlikely(tki_valisstruct(v)))
                        {
                        SAVEPC();
                        tki_settab(RA, tki_copystruct(L, tki_tabv(v)));
                        VM_GCCHECK();
                        VM_NEXT();
                    }
                    *RA = *v;
                    VM_NEXT();
                }
            }
            VM_PROTECT(tki_gettable(L, rb, rc, tki_stackidx(L, RA)));
            v = RA;
            if (tki_unlikely(tki_valisstruct(v)))
                {
                        SAVEPC();
                        tki_settab(RA, tki_copystruct(L, tki_tabv(v)));
                        VM_GCCHECK();
                        VM_NEXT();
                    }
            VM_NEXT();
        }

        VM_CASE(TGETNC) {
            const tk_Value *v;
            tk_Value *rb = RB;
            if (tki_likely(rb->tag == TKI_TTABLE)) {
                tki_Table *t = tki_tabv(rb);
                uint32_t n = (uint32_t)TK_C(i);
                v = n < t->asize ? &t->array[n] : tki_tgetnum(t, (double)n + 1);
                if (tki_likely(!tki_isnil(v)) || tki_fasttm(g, t->meta, TKI_TM_INDEX) == NULL) {
                    if (tki_unlikely(tki_valisstruct(v)))
                        {
                        SAVEPC();
                        tki_settab(RA, tki_copystruct(L, tki_tabv(v)));
                        VM_GCCHECK();
                        VM_NEXT();
                    }
                    *RA = *v;
                    VM_NEXT();
                }
            }
            {
                tk_Value key;
                tki_setnum(&key, (double)TK_C(i) + 1);
                VM_PROTECT(tki_gettable(L, rb, &key, tki_stackidx(L, RA)));
            }
            v = RA;
            if (tki_unlikely(tki_valisstruct(v)))
                {
                        SAVEPC();
                        tki_settab(RA, tki_copystruct(L, tki_tabv(v)));
                        VM_GCCHECK();
                        VM_NEXT();
                    }
            VM_NEXT();
        }

        VM_CASE(TGETFC) {
            const tk_Value *v;
            uint32_t w = *pc++;
            tk_Value *rb = RB;
            const tk_Value *key = &k[TK_KEY(w)];
            if (tki_likely(rb->tag == TKI_TTABLE)) {
                tki_Table *t = tki_tabv(rb);
                
                TKI_CACHEDGET(t, key->u.obj, WORD1, v);
                if (tki_likely(!tki_isnil(v)) || tki_fasttm(g, t->meta, TKI_TM_INDEX) == NULL) {
                    if (tki_unlikely(tki_valisstruct(v)))
                        {
                        SAVEPC();
                        tki_settab(RA, tki_copystruct(L, tki_tabv(v)));
                        VM_GCCHECK();
                        VM_NEXT();
                    }
                    *RA = *v;
                    VM_NEXT();
                }
            } else if (rb->tag == TKI_TUSERDATA) {
                /* A host's field getter, then its get callback. */
                int done;
                if (tki_directfield(g, tki_udv(rb), key, w, WORD1, RA))
                    VM_NEXT();
                if (g->tags && g->tags->udaccess) {
                    VM_PROTECT(done = tki_directaccess(L, rb, key, NULL, tki_stackidx(L, RA), WORD1));
                    if (done)
                        VM_NEXT();
                }
            } else if (rb->tag == TKI_TVECTOR && tki_veccomponent(rb, key, RA)) {
                VM_NEXT();
            }
            VM_PROTECT(tki_gettable(L, rb, key, tki_stackidx(L, RA)));
            v = RA;
            if (tki_unlikely(tki_valisstruct(v)))
                {
                        SAVEPC();
                        tki_settab(RA, tki_copystruct(L, tki_tabv(v)));
                        VM_GCCHECK();
                        VM_NEXT();
                    }
            VM_NEXT();
        }

        VM_CASE(KNIL) {
            tk_Value *ra = RA;
            int n = TK_B(i);
            do
                tki_setnil(ra++);
            while (n-- > 0);
            VM_NEXT();
        }

        VM_CASE(KBOOL)
            tki_setbool(RA, TK_B(i));
            pc += TK_C(i);
            VM_NEXT();

        VM_CASE(KNUM)
            tki_setnum(RA, (double)TK_SD(i));
            VM_NEXT();

        VM_CASE(KCONST)
            *RA = k[TK_D(i)];
            VM_NEXT();

        VM_CASE(KCONSTX)
            *RA = k[*pc++];
            VM_NEXT();

        VM_CASE(UGET) {
            const tk_Value *u = &cl->up[TK_B(i)];
            if (u->tag == TKI_TUPVAL)
                u = ((tki_Upval *)(void *)u->u.obj)->v;
            *RA = *u;
            VM_NEXT();
        }

        VM_CASE(USET) {
            tki_Upval *uv = (tki_Upval *)(void *)cl->up[TK_B(i)].u.obj;
            *uv->v = *RA;
            tki_barrierv(g, &uv->h, RA);
            VM_NEXT();
        }

        VM_CASE(UCLOSE)
            tki_closeupvals(L, RA);
            VM_NEXT();

        VM_CASE(GGET) {
            uint32_t w = *pc++;
            const tk_Value *key = &k[TK_KEY(w)], *v;
            tki_Table *env = cl->env;
            TKI_CACHEDGET(env, key->u.obj, WORD1, v);
            if (tki_likely(!tki_isnil(v)) || env->meta == NULL) {
                *RA = *v;
                VM_NEXT();
            }
            {
                tk_Value e;
                tki_settab(&e, env);
                VM_PROTECT(tki_gettable(L, &e, key, tki_stackidx(L, RA)));
            }
            VM_NEXT();
        }

        VM_CASE(GSET) {
            uint32_t w = *pc++;
            const tk_Value *key = &k[TK_KEY(w)], *v;
            tki_Table *env = cl->env;
            TKI_CACHEDGET(env, key->u.obj, WORD1, v);
            if (tki_likely(!tki_isnil(v)) && !(env->flags & TKI_TF_READONLY)) {
                *(tk_Value *)v = *RA;
                tki_barriert(g, env, RA);
                VM_NEXT();
            }
            {
                tk_Value e;
                tki_settab(&e, env);
                VM_PROTECT(tki_settable(L, &e, key, RA));
            }
            VM_NEXT();
        }

        VM_CASE(GPATH) {
            tki_Import *im = (tki_Import *)k[TK_D(i)].u.ptr;
            tki_Table *env = cl->env;
            if (tki_likely(im->env == env && (env->flags & TKI_TF_SAFEENV))) {
                *RA = im->value;
                VM_NEXT();
            }
            {
                /* Each name where it was found last time. */
                const tki_Table *t = env;
                const tk_Value *v = NULL;
                int j;
                for (j = 0;; j++) {
                    const tki_Node *n = &t->nodes[im->hint[j] & ((1u << t->lgcap) - 1)];
                    if (n->key.u.obj != &im->name[j]->h || tki_keytag(&n->key) != TKI_TSTRING || tki_isnil(&n->val))
                        break;
                    v = &n->val;
                    if (j + 1 == im->n) {
                        *RA = *v;
                        VM_NEXT();
                    }
                    if (v->tag != TKI_TTABLE)
                        break;
                    t = tki_tabv(v);
                }
            }
            VM_PROTECT(tki_getimport(L, cl->p, im, env, tki_stackidx(L, RA)));
            VM_NEXT();
        }

        VM_CASE(TNEW) {
            uint32_t w = *pc++;
            int b = TK_B(i);
            tki_Table *t;
            SAVEPC();
            t = tki_newtable(L, w, b ? 1u << (b - 1) : 0);
            t->flags |= (uint8_t)(TK_C(i) ? TKI_TF_READONLY : 0);
            tki_settab(RA, t);
            VM_GCCHECK();
            VM_NEXT();
        }

        VM_CASE(TCLONE) {
            tki_Table *t;
            SAVEPC();
            t = tki_clonetable(L, tki_tabv(&k[TK_D(i)]));
            tki_settab(RA, t);
            VM_GCCHECK();
            VM_NEXT();
        }

        VM_CASE(TCLONER) {
            tki_Table *t;
            SAVEPC();
            t = tki_clonetable(L, tki_tabv(&k[TK_D(i)]));
            t->flags |= TKI_TF_READONLY;
            tki_settab(RA, t);
            VM_GCCHECK();
            VM_NEXT();
        }

        VM_CASE(TSEAL) {
            if (RA->tag == TKI_TTABLE)
                tki_tabv(RA)->flags |= TKI_TF_READONLY;
            VM_NEXT();
        }

        VM_CASE(TOBJ) {
            tki_Table *t, *mt = tki_tabv(RB);
            uint32_t w = *pc++;
            SAVEPC();
            t = tki_clonetable(L, tki_tabv(&k[w]));
            t->h.gcbits |= TKI_TYPEDOBJ;
            t->meta = mt;
            tki_barrierobj(g, &t->h, &mt->h);
            tki_settab(RA, t);
            /* C=2 fills unseen ancestors' defaults even when this class has
               its own deinit; both paths then register any finalizer. */
            if (tki_unlikely(TK_C(i) == 3)) {
                t->flags |= TKI_TF_STRUCT;
            } else if (tki_unlikely(TK_C(i))) {
                if (TK_C(i) == 2)
                    tki_classdefaults(L, t, mt);
                if (TK_C(i) == 1 || tki_tgetstr(mt, g->deinitname)->tag == TKI_TFUNCTION)
                    VM_PROTECT(tki_addfinalizer(L, &t->h));
            }
            VM_GCCHECK();
            VM_NEXT();
        }

        VM_CASE(TGET) {
            tk_Value *rb = RB, *rc = RC;
            if (tki_likely(rb->tag == TKI_TTABLE)) {
                tki_Table *t = tki_tabv(rb);
                const tk_Value *v;
                uint32_t ai;
                if (rc->tag == TKI_TNUMBER && tki_arrayindex(rc->u.num, t->asize, &ai))
                    v = &t->array[ai];
                else
                    v = tki_tget(t, rc);
                if (tki_likely(!tki_isnil(v)) || tki_fasttm(g, t->meta, TKI_TM_INDEX) == NULL) {
                    *RA = *v;
                    VM_NEXT();
                }
            }
            VM_PROTECT(tki_gettable(L, rb, rc, tki_stackidx(L, RA)));
            VM_NEXT();
        }

        VM_CASE(TSET) {
            tk_Value *rb = RB, *rc = RC;
            if (tki_likely(rb->tag == TKI_TTABLE)) {
                tki_Table *t = tki_tabv(rb);
                uint32_t ai;
                if (rc->tag == TKI_TNUMBER && tki_arrayindex(rc->u.num, t->asize, &ai) &&
                    !tki_isnil(&t->array[ai]) && !(t->flags & TKI_TF_READONLY)) {
                    t->array[ai] = *RA;
                    tki_barriert(g, t, RA);
                    VM_NEXT();
                }
                if (t->meta == NULL || tki_fasttm(g, t->meta, TKI_TM_NEWINDEX) == NULL) {
                    VM_PROTECT(tki_rawset(L, t, rc, RA));
                    VM_GCCHECK();
                    VM_NEXT();
                }
            }
            VM_PROTECT(tki_settable(L, rb, rc, RA));
            VM_NEXT();
        }

        VM_CASE(TGETN) {
            tk_Value *rb = RB;
            if (tki_likely(rb->tag == TKI_TTABLE)) {
                tki_Table *t = tki_tabv(rb);
                uint32_t n = (uint32_t)TK_C(i);
                const tk_Value *v = n < t->asize ? &t->array[n] : tki_tgetnum(t, (double)n + 1);
                if (tki_likely(!tki_isnil(v)) || tki_fasttm(g, t->meta, TKI_TM_INDEX) == NULL) {
                    *RA = *v;
                    VM_NEXT();
                }
            }
            {
                tk_Value key;
                tki_setnum(&key, (double)TK_C(i) + 1);
                VM_PROTECT(tki_gettable(L, rb, &key, tki_stackidx(L, RA)));
            }
            VM_NEXT();
        }

        VM_CASE(TSETN) {
            tk_Value *rb = RB, key;
            if (tki_likely(rb->tag == TKI_TTABLE)) {
                tki_Table *t = tki_tabv(rb);
                uint32_t n = (uint32_t)TK_C(i);
                if (n < t->asize && !tki_isnil(&t->array[n]) && !(t->flags & TKI_TF_READONLY)) {
                    t->array[n] = *RA;
                    tki_barriert(g, t, RA);
                    VM_NEXT();
                }
            }
            tki_setnum(&key, (double)TK_C(i) + 1);
            VM_PROTECT(tki_settable(L, rb, &key, RA));
            VM_NEXT();
        }

        VM_CASE(TGETF) {
            uint32_t w = *pc++;
            tk_Value *rb = RB;
            const tk_Value *key = &k[TK_KEY(w)];
            if (tki_likely(rb->tag == TKI_TTABLE)) {
                tki_Table *t = tki_tabv(rb);
                const tk_Value *v;
                TKI_CACHEDGET(t, key->u.obj, WORD1, v);
                if (tki_likely(!tki_isnil(v)) || tki_fasttm(g, t->meta, TKI_TM_INDEX) == NULL) {
                    *RA = *v;
                    VM_NEXT();
                }
            } else if (rb->tag == TKI_TUSERDATA) {
                /* A host's field getter, then its get callback. */
                int done;
                if (tki_directfield(g, tki_udv(rb), key, w, WORD1, RA))
                    VM_NEXT();
                if (g->tags && g->tags->udaccess) {
                    VM_PROTECT(done = tki_directaccess(L, rb, key, NULL, tki_stackidx(L, RA), WORD1));
                    if (done)
                        VM_NEXT();
                }
            } else if (rb->tag == TKI_TVECTOR && tki_veccomponent(rb, key, RA)) {
                VM_NEXT();
            }
            VM_PROTECT(tki_gettable(L, rb, key, tki_stackidx(L, RA)));
            VM_NEXT();
        }

        VM_CASE(TSETF) {
            uint32_t w = *pc++;
            tk_Value *rb = RB;
            const tk_Value *key = &k[TK_KEY(w)];
            if (tki_likely(rb->tag == TKI_TTABLE)) {
                tki_Table *t = tki_tabv(rb);
                const tki_Node *n = &t->nodes[TK_NODEHINT(w) & ((1u << t->lgcap) - 1)];
                if (tki_likely(n->key.u.obj == key->u.obj && tki_keytag(&n->key) == TKI_TSTRING &&
                               !tki_isnil(&n->val) && !(t->flags & TKI_TF_READONLY))) {
                    *(tk_Value *)&n->val = *RA;
                    tki_barriert(g, t, RA);
                    VM_NEXT();
                }
                if ((t->meta == NULL || tki_fasttm(g, t->meta, TKI_TM_NEWINDEX) == NULL) &&
                    !(t->flags & TKI_TF_READONLY) && !tki_isnil(RA)) {
                    tk_Value *slot;
                    SAVEPC();
                    slot = tki_tsetstr(L, t, (tki_String *)(void *)key->u.obj);
                    uint32_t ni = (uint32_t)((tki_Node *)(void *)slot - t->nodes);
                    *slot = *RA;
                    tki_barriert(g, t, key);
                    tki_barriert(g, t, RA);
                    if (ni <= 0xFFFF)
                        *WORD1 = TK_KEYNODE(TK_KEY(w), ni);
                    VM_GCCHECK();
                    VM_NEXT();
                }
            } else if (rb->tag == TKI_TUSERDATA && g->tags && g->tags->udaccess) {
                int done;
                VM_PROTECT(done = tki_directaccess(L, rb, key, RA, 0, WORD1));
                if (done)
                    VM_NEXT();
            }
            VM_PROTECT(tki_settable(L, rb, key, RA));
            VM_NEXT();
        }

        VM_CASE(TFILL) {
            uint32_t w = *pc++;
            tk_Value *ra = RA;
            tki_Table *t = tki_tabv(ra);
            uint32_t n = TK_C(i) ? (uint32_t)TK_B(i) : (uint32_t)(L->top - ra - 1), j;
            if (w + n > t->asize) {
                SAVEPC();
                tki_resize(L, t, w + n, tki_nodecap(t));
            }
            for (j = 0; j < n; j++) {
                t->array[w + j] = ra[1 + j];
                tki_barriert(g, t, &ra[1 + j]);
            }
            L->top = L->stack + ci->top;
            VM_NEXT();
        }

        VM_CASE(SELF) {
            uint32_t w = *pc++;
            tk_Value *rb = RB, obj = *rb;
            const tk_Value *key = &k[TK_KEY(w)];
            if (tki_likely(obj.tag == TKI_TTABLE)) {
                tki_Table *t = tki_tabv(&obj);
                const tk_Value *v = tki_tgetstr(t, (const tki_String *)(const void *)key->u.obj);
                if (!tki_isnil(v)) {
                    base[TK_A(i) + 1] = obj;
                    *RA = *v;
                    VM_NEXT();
                }
                /* A class method: the instance misses, its metatable's
                   __index table holds it (docs/internals/tables.md). */
                if (t->meta) {
                    const tk_Value *ix = tki_fasttm(g, t->meta, TKI_TM_INDEX);
                    if (ix && ix->tag == TKI_TTABLE) {
                        tki_Table *c = tki_tabv(ix);
                        TKI_CACHEDGET(c, key->u.obj, WORD1, v);
                        if (!tki_isnil(v)) {
                            base[TK_A(i) + 1] = obj;
                            *RA = *v;
                            VM_NEXT();
                        }
                        if (c->meta == NULL)
                            goto selftablemethod;
                    }
                } else {
                    /* A table method (docs/language/values.md). */
                selftablemethod:
                    v = &tki_nilvalue;
                    if (g->tablemethods)
                        TKI_CACHEDGET(g->tablemethods, key->u.obj, WORD1, v);
                    base[TK_A(i) + 1] = obj;
                    *RA = *v;
                    VM_NEXT();
                }
            } else if ((obj.tag == TKI_TSTRING || obj.tag == TKI_TVECTOR || obj.tag == TKI_TBUFFER) && g->typemt[obj.tag]) {
                /* A string, vector or buffer method: the type metatable's
                   __index table holds it (docs/library/README.md; the Math
                   battery's for vectors, docs/batteries/math.md). */
                const tk_Value *ix = tki_fasttm(g, g->typemt[obj.tag], TKI_TM_INDEX);
                if (ix && ix->tag == TKI_TTABLE) {
                    const tk_Value *v;
                    TKI_CACHEDGET(tki_tabv(ix), key->u.obj, WORD1, v);
                    if (!tki_isnil(v)) {
                        base[TK_A(i) + 1] = obj;
                        *RA = *v;
                        VM_NEXT();
                    }
                }
            } else if (obj.tag == TKI_TUSERDATA && tki_udv(&obj)->meta) {
                const tk_Value *nc = tki_fasttm(g, tki_udv(&obj)->meta, TKI_TM_NAMECALL);
                if (nc) {
                    /* The CALL finds __namecall again and sets the name. */
                    base[TK_A(i) + 1] = obj;
                    tki_setobj(RA, key->u.obj, TKI_TNAMECALL);
                    RA->x.ltag = (uint32_t)(WORD1 - cl->p->code);
                    VM_NEXT();
                }
            }
            VM_PROTECT(tki_gettable(L, &obj, key, tki_stackidx(L, RA)));
            if (obj.tag == TKI_TTABLE && tki_isnil(RA) && g->tablemethods) {
                const tk_Value *v;
                TKI_CACHEDGET(g->tablemethods, key->u.obj, WORD1, v);
                *RA = *v;
            }
            base[TK_A(i) + 1] = obj;
            VM_NEXT();
        }

        VM_CASE(BUILTIN) {
            /* The callee is still the library function and the
               environment is safe: run its fast version on the registers
               and skip the CALL (docs/internals/instructions.md). */
            uint32_t w = *pc++, id = TK_BIID(w);
            tk_Value *ra = RA;
            if (g->builtins[id].fast != NULL &&
                ((ra->tag == g->builtins[id].tag && ra->u.obj == g->builtins[id].obj) ||
                 ((w & TK_BIANY) && ra->tag == TKI_TFUNCTION)) &&
                (cl->env->flags & TKI_TF_SAFEENV)) {
                int nres = TK_C(i) - 1, n;
                SAVEPC();
                n = g->builtins[id].fast(L, ra, nres, ra + 1, TK_B(i) - 1);
                if (n >= 0) {
                    if (nres == TK_MULTRET) {
                        L->top = ra + n;
                    } else {
                        for (; n < nres; n++)
                            tki_setnil(&ra[n]);
                    }
                    pc++;
                    VM_GCCHECK();
                }
            }
            VM_NEXT();
        }

        VM_CASE(CALL) {
            tk_Value *ra;
            int b = TK_B(i), nres = TK_C(i) - 1, nargs;
            VM_INTERRUPT(pc - 1);
            ra = RA;
            nargs = b ? b - 1 : (int)(L->top - ra - 1);
            if (tki_likely(ra->tag == TKI_TFUNCTION && !tki_clv(ra)->isc)) {
                tki_LClosure *ncl = (tki_LClosure *)tki_clv(ra);
                tki_Proto *np = ncl->p;
                if (tki_likely(!(np->flags & (TK_PF_VARARG | TK_PF_NAMED)) && L->stacklast - ra > (ptrdiff_t)np->maxregs + 1 &&
                               ci != L->frameslast)) {
                    tk_Value *nb;
                    int j;
                callenter:
                    nb = ra + 1;
                    for (j = nargs; j < np->nparams; j++)
                        tki_setnil(&nb[j]);
                    ci->u.pc = pc;
                    ci++;
                    ci->func = tki_stackidx(L, ra);
                    ci->base = ci->func + 1;
                    ci->top = ci->base + np->maxregs;
                    ci->nresults = (int16_t)nres;
                    ci->flags = TKI_FR_TORK;
                    L->ci = ci;
                    L->top = L->stack + ci->top;
                    cl = ncl;
                    k = np->k;
                    base = nb;
                    pc = np->code;
                    VM_NEXT();
                }
                if ((np->flags & (TK_PF_VARARG | TK_PF_NAMED)) == TK_PF_NAMED) {
                    /* Its labels bind on entry, then the frame is pushed
                       here (docs/internals/instructions.md#calls-with-labels). */
                    SAVEPC();
                    L->top = ra + 1 + nargs;
                    nargs = tki_bindcall(L, ra, nargs);
                    ci = L->ci;
                    base = L->stack + ci->base;
                    ra = RA;
                    goto callenter;
                }
            }
            SAVEPC();
            L->top = ra + 1 + nargs;
            switch (tki_precall(L, ra, nargs, nres)) {
            case TKI_PCR_TORK:
                ci = L->ci;
                LOADFRAME();
                break;
            case TKI_PCR_C:
                ci = L->ci;
                base = L->stack + ci->base;
                if (nres != TK_MULTRET)
                    L->top = L->stack + ci->top;
                break;
            default:
                return RUN_YIELD;
            }
            VM_NEXT();
        }

        VM_CASE(RET) {
            tk_Value *ra = RA, *res = L->stack + ci->func;
            int n = TK_B(i) ? TK_B(i) - 1 : (int)(L->top - ra);
            int wanted = ci->nresults, j;
            uint8_t flags = ci->flags;
            /* Boxes of this frame's registers outlive it; close them before
               the results overwrite the registers. */
            if (tki_unlikely(L->openupval != NULL) && L->openupval->v >= base)
                tki_closeupvals(L, base);
            if (wanted == TK_MULTRET) {
                for (j = 0; j < n; j++)
                    res[j] = ra[j];
                L->top = res + n;
                L->ci = --ci;
                if (flags & TKI_FR_FRESH)
                    return RUN_DONE;
            } else {
                for (j = 0; j < wanted && j < n; j++)
                    res[j] = ra[j];
                for (; j < wanted; j++)
                    tki_setnil(&res[j]);
                L->ci = --ci;
                if (flags & TKI_FR_FRESH) {
                    L->top = res + wanted;
                    return RUN_DONE;
                }
                /* A Tork caller: its top is its frame's limit. */
                L->top = L->stack + ci->top;
            }
            LOADFRAME();
            VM_NEXT();
        }

        VM_CASE(VARARG) {
            tk_Value *ra = RA;
            int nvar = (int)(ci->base - ci->func - 1) - cl->p->nparams, n = TK_B(i) - 1, j;
            if (nvar < 0)
                nvar = 0;
            if (n < 0) {
                n = nvar;
                if (L->stacklast - ra <= n) {
                    uint32_t a = tki_stackidx(L, ra);
                    VM_PROTECT(L->top = ra; tki_growstack(L, n));
                    ra = L->stack + a;
                }
                L->top = ra + n;
            }
            for (j = 0; j < n && j < nvar; j++) {
                ra[j] = base[j - nvar];
                if (tki_unlikely(tki_valisstruct(&ra[j]))) {
                    SAVEPC();
                    tki_settab(&ra[j], tki_copystruct(L, tki_tabv(&ra[j])));
                }
            }
            for (; j < n; j++)
                tki_setnil(&ra[j]);
            VM_NEXT();
        }

#define ARITH(OPN, EV, EXPR) \
        VM_CASE(OPN) { \
            tk_Value *rb = RB, *rc = RC; \
            if (tki_likely(rb->tag == TKI_TNUMBER && rc->tag == TKI_TNUMBER)) { \
                double x = rb->u.num, y = rc->u.num; \
                tki_setnum(RA, EXPR); \
                VM_NEXT(); \
            } \
            VM_PROTECT(tki_arith(L, tki_stackidx(L, RA), rb, rc, EV)); \
            VM_NEXT(); \
        }
#define ARITHK(OPN, EV, EXPR) \
        VM_CASE(OPN) { \
            tk_Value *rb = RB; \
            const tk_Value *rc = &k[TK_C(i)]; \
            if (tki_likely(rb->tag == TKI_TNUMBER)) { \
                double x = rb->u.num, y = rc->u.num; \
                tki_setnum(RA, EXPR); \
                VM_NEXT(); \
            } \
            VM_PROTECT(tki_arith(L, tki_stackidx(L, RA), rb, rc, EV)); \
            VM_NEXT(); \
        }

        ARITH(ADD, TKI_TM_ADD, x + y)
        ARITH(SUB, TKI_TM_SUB, x - y)
        ARITH(MUL, TKI_TM_MUL, x * y)
        ARITH(DIV, TKI_TM_DIV, x / y)
        ARITH(MOD, TKI_TM_MOD, x - floor(x / y) * y)
        ARITH(POW, TKI_TM_POW, y == 2 ? x * x : pow(x, y))
        ARITH(IDIV, TKI_TM_IDIV, floor(x / y))
        ARITHK(ADDK, TKI_TM_ADD, x + y)
        ARITHK(SUBK, TKI_TM_SUB, x - y)
        ARITHK(MULK, TKI_TM_MUL, x * y)
        ARITHK(DIVK, TKI_TM_DIV, x / y)
        ARITHK(MODK, TKI_TM_MOD, x - floor(x / y) * y)
        ARITHK(POWK, TKI_TM_POW, y == 2 ? x * x : pow(x, y))
        ARITHK(IDIVK, TKI_TM_IDIV, floor(x / y))

        VM_CASE(RSUBK) {
            tk_Value *rb = RB;
            const tk_Value *kc = &k[TK_C(i)];
            if (tki_likely(rb->tag == TKI_TNUMBER)) {
                tki_setnum(RA, kc->u.num - rb->u.num);
                VM_NEXT();
            }
            VM_PROTECT(tki_arith(L, tki_stackidx(L, RA), kc, rb, TKI_TM_SUB));
            VM_NEXT();
        }

        VM_CASE(RDIVK) {
            tk_Value *rb = RB;
            const tk_Value *kc = &k[TK_C(i)];
            if (tki_likely(rb->tag == TKI_TNUMBER)) {
                tki_setnum(RA, kc->u.num / rb->u.num);
                VM_NEXT();
            }
            VM_PROTECT(tki_arith(L, tki_stackidx(L, RA), kc, rb, TKI_TM_DIV));
            VM_NEXT();
        }

        VM_CASE(NEG) {
            tk_Value *rb = RB;
            if (tki_likely(rb->tag == TKI_TNUMBER)) {
                tki_setnum(RA, -rb->u.num);
                VM_NEXT();
            }
            VM_PROTECT(tki_arith(L, tki_stackidx(L, RA), rb, rb, TKI_TM_UNM));
            VM_NEXT();
        }

        VM_CASE(NOT)
            tki_setbool(RA, tki_isfalse(RB));
            VM_NEXT();

        VM_CASE(LEN) {
            tk_Value *rb = RB;
            if (rb->tag == TKI_TTABLE && tki_fasttm(g, tki_tabv(rb)->meta, TKI_TM_LEN) == NULL) {
                tki_setnum(RA, (double)tki_len(tki_tabv(rb)));
                VM_NEXT();
            }
            if (rb->tag == TKI_TSTRING) {
                tki_setnum(RA, (double)tki_strv(rb)->len);
                VM_NEXT();
            }
            VM_PROTECT(tki_objlen(L, tki_stackidx(L, RA), rb));
            VM_NEXT();
        }

        VM_CASE(CAT) {
            int b = TK_B(i), c = TK_C(i);
            VM_PROTECT(L->top = base + c + 1; tki_concat(L, c - b + 1));
            *RA = base[b];
            L->top = L->stack + ci->top;
            VM_GCCHECK();
            VM_NEXT();
        }

        VM_CASE(ICAT) {
            int b = TK_B(i), c = TK_C(i);
            VM_PROTECT(tki_interpolate(L, ci->base + (uint32_t)b, ci->base + (uint32_t)c));
            *RA = base[b];
            L->top = L->stack + ci->top;
            VM_GCCHECK();
            VM_NEXT();
        }

        VM_CASE(ISTYPE)
            tki_setbool(RA, RB->tag == TK_C(i));
            VM_NEXT();

        VM_CASE(ISA)
            tki_setbool(RA, RC->tag == TKI_TTABLE && tki_isa(g, RB, tki_tabv(RC)));
            VM_NEXT();

        VM_CASE(UNWRAP)
            if (tki_unlikely(tki_isnil(RA)))
                VM_PROTECT(tki_runerror(L, "unexpectedly found nil"));
            VM_NEXT();

        VM_CASE(JMP)
            pc += TK_E(i);
            VM_NEXT();

        VM_CASE(LOOP)
            VM_INTERRUPT(pc + TK_E(i));
            pc += TK_E(i);
            VM_NEXT();

        VM_CASE(JT)
            VM_BRANCH(!tki_isfalse(RA), TK_SD(i), 0);

        VM_CASE(JF)
            VM_BRANCH(tki_isfalse(RA), TK_SD(i), 0);

        VM_CASE(JNIL)
            VM_BRANCH(tki_isnil(RA), TK_SD(i), 0);

        VM_CASE(JNNIL)
            VM_BRANCH(!tki_isnil(RA), TK_SD(i), 0);

        VM_CASE(JEQ) {
            tk_Value *ra = RA, *rb = RB;
            int r;
            if (tki_likely(ra->tag == rb->tag && ra->tag == TKI_TNUMBER))
                r = ra->u.num == rb->u.num;
            else if (ra->tag != rb->tag)
                r = 0;
            else if ((ra->tag == TKI_TTABLE || ra->tag == TKI_TUSERDATA) && (ra->u.obj != rb->u.obj || tki_valisstruct(ra)))
                VM_PROTECT(r = tki_equal(L, ra, rb));
            else
                r = tki_rawequal(ra, rb);
            VM_BRANCH(r, (int32_t)pc[0] + 1, 1);
        }

        VM_CASE(JNE) {
            tk_Value *ra = RA, *rb = RB;
            int r;
            if (tki_likely(ra->tag == rb->tag && ra->tag == TKI_TNUMBER))
                r = ra->u.num == rb->u.num;
            else if (ra->tag != rb->tag)
                r = 0;
            else if ((ra->tag == TKI_TTABLE || ra->tag == TKI_TUSERDATA) && (ra->u.obj != rb->u.obj || tki_valisstruct(ra)))
                VM_PROTECT(r = tki_equal(L, ra, rb));
            else
                r = tki_rawequal(ra, rb);
            VM_BRANCH(!r, (int32_t)pc[0] + 1, 1);
        }

#define ORDER(OPN, NUMTEST, SLOW) \
        VM_CASE(OPN) { \
            tk_Value *ra = RA, *rb = RB; \
            int r; \
            if (tki_likely(ra->tag == TKI_TNUMBER && rb->tag == TKI_TNUMBER)) { \
                double x = ra->u.num, y = rb->u.num; \
                r = NUMTEST; \
            } else { \
                VM_PROTECT(r = SLOW); \
            } \
            VM_BRANCH(r, (int32_t)pc[0] + 1, 1); \
        }

        ORDER(JLT, x < y, tki_lessthan(L, ra, rb))
        ORDER(JLE, x <= y, tki_lessequal(L, ra, rb))
        ORDER(JNLT, !(x < y), !tki_lessthan(L, ra, rb))
        ORDER(JNLE, !(x <= y), !tki_lessequal(L, ra, rb))

        VM_CASE(JEQK) {
            uint32_t w = *pc++;
            VM_BRANCH(tki_rawequal(RA, &k[TK_KEY(w)]), TK_KOFF(w), 0);
        }

        VM_CASE(JNEK) {
            uint32_t w = *pc++;
            VM_BRANCH(!tki_rawequal(RA, &k[TK_KEY(w)]), TK_KOFF(w), 0);
        }

        VM_CASE(JTABLE) {
            const tki_JumpMap *m = (const tki_JumpMap *)k[TK_D(i)].u.ptr;
            const tk_Value *ra = RA;
            uint32_t lo = 0, hi = m->n, h = 0;
            if (ra->tag == TKI_TSTRING || (ra->tag == TKI_TNUMBER && ra->u.num == ra->u.num)) {
                if (ra->tag == TKI_TSTRING)
                    h = tki_strv(ra)->hash;
                while (lo < hi) {
                    uint32_t mid = (lo + hi) >> 1;
                    int c = tki_jumpcmp(ra, h, &m->e[mid]);
                    if (c == 0) {
                        pc += m->e[mid].off;
                        break;
                    }
                    if (c < 0)
                        hi = mid;
                    else
                        lo = mid + 1;
                }
            }
            VM_NEXT();
        }

        VM_CASE(NFORPREP) {
            tk_Value *ra = RA;
            int d = TK_SD(i);
            double x, lim, st;
            if (tki_unlikely(ra[0].tag != TKI_TNUMBER || ra[1].tag != TKI_TNUMBER || ra[2].tag != TKI_TNUMBER))
                VM_PROTECT(tki_fornum(L, RA));
            ra = RA;
            x = ra[0].u.num;
            lim = ra[1].u.num;
            st = ra[2].u.num;
            if (d & 1 ? !(st > 0 ? x < lim : x > lim) : !(st > 0 ? x <= lim : x >= lim))
                pc += FOROFF(d);
            VM_NEXT();
        }

        VM_CASE(NFORLOOP) {
            tk_Value *ra = RA;
            int d = TK_SD(i);
            double st = ra[2].u.num, x = ra[0].u.num + st, lim = ra[1].u.num;
            ra[0].u.num = x;
            if (d & 1 ? (st > 0 ? x < lim : x > lim) : (st > 0 ? x <= lim : x >= lim)) {
                VM_INTERRUPT(pc + FOROFF(d));
                pc += FOROFF(d);
            }
            VM_NEXT();
        }

        VM_CASE(RFORPREP) {
            tk_Value *ra = RA;
            int d = TK_SD(i);
            if (tki_unlikely(ra[0].tag != TKI_TNUMBER || ra[1].tag != TKI_TNUMBER)) {
                tki_setnum(ra + 2, 1);
                VM_PROTECT(tki_fornum(L, RA));
                ra = RA;
            }
            if (d & 1 ? !(ra[0].u.num < ra[1].u.num) : !(ra[0].u.num <= ra[1].u.num))
                pc += FOROFF(d);
            VM_NEXT();
        }

        VM_CASE(RFORLOOP) {
            /* Each outcome dispatches on its own, so the test stays a
               predicted branch rather than a select on pc. */
            tk_Value *ra = RA;
            double x = ra[0].u.num + 1;
            ra[0].u.num = x;
            if (tki_likely(x <= ra[1].u.num)) {
                VM_INTERRUPT(pc + TK_SD(i));
                pc += TK_SD(i);
                VM_NEXT();
            }
            VM_NEXT();
        }

        VM_CASE(RFORLOOPX) {
            /* Each outcome dispatches on its own, so the test stays a
               predicted branch rather than a select on pc. */
            tk_Value *ra = RA;
            double x = ra[0].u.num + 1;
            ra[0].u.num = x;
            if (tki_likely(x < ra[1].u.num)) {
                VM_INTERRUPT(pc + TK_SD(i));
                pc += TK_SD(i);
                VM_NEXT();
            }
            VM_NEXT();
        }

        VM_CASE(AFORPREP) {
            tk_Value *ra = RA;
            int d = TK_SD(i);
            if (tki_likely(ra->tag == TKI_TTABLE) &&
                (tki_tabv(ra)->meta == NULL || tki_fasttm(g, tki_tabv(ra)->meta, TKI_TM_ITER) == NULL)) {
                tki_setnil(ra + 1);
                tki_setlud(ra + 2, NULL, 0);
                ra[2].u.i64 = 0;
            } else {
                /* Not a plain table: generalized iteration, binding the first
                   value (docs/language/control-flow.md). */
                if (d & 1)
                    VM_PROTECT(tki_runerror(L, "attempt to iterate over enumerated() of a %s value",
                                            tki_objtypename(L, RA)));
                VM_PROTECT(tki_forprep(L, RA));
            }
            pc += FOROFF(d);
            VM_NEXT();
        }

        VM_CASE(AFORLOOP) {
            tk_Value *ra = RA;
            int d = TK_SD(i);
            if (tki_likely(ra->tag == TKI_TTABLE)) {
                int64_t idx = ra[2].u.i64;
                const tk_Value *v = tki_arraynext(tki_tabv(ra), idx);
                if (!tki_isnil(v)) {
                    ra[2].u.i64 = idx + 1;
                    if (d & 1) {
                        tki_setnum(ra + 3, (double)idx + 1);
                        ra[4] = *v;
                    } else {
                        ra[3] = *v;
                    }
                    if (tki_unlikely(tki_valisstruct(v))) {
                        tki_Table *t;
                        SAVEPC();
                        t = tki_copystruct(L, tki_tabv(v));
                        ra = RA;
                        tki_settab(ra + 3 + (d & 1), t);
                        VM_GCCHECK();
                    }
                    VM_INTERRUPT(pc + FOROFF(d));
                    pc += FOROFF(d);
                }
                VM_NEXT();
            }
            {
                int more;
                uint32_t a = (uint32_t)(ra - L->stack);
                VM_PROTECT(more = tki_forcall(L, a, 1));
                L->top = L->stack + ci->top;
                if (more) {
                    VM_INTERRUPT(pc + FOROFF(d));
                    pc += FOROFF(d);
                }
            }
            VM_NEXT();
        }

        VM_CASE(GFORPREP)
            if (RA->tag != TKI_TFUNCTION)
                VM_PROTECT(tki_forprep(L, RA));
            pc += TK_SD(i);
            VM_NEXT();

        VM_CASE(GFORLOOP) {
            tk_Value *ra = RA;
            if (tki_likely(ra->tag == TKI_TTABLE)) {
                if (tki_tablenext(ra)) {
                    if (tki_unlikely(tki_valisstruct(ra + 4))) {
                        SAVEPC();
                        tki_settab(ra + 4, tki_copystruct(L, tki_tabv(ra + 4)));
                        VM_GCCHECK();
                    }
                    VM_INTERRUPT(pc + TK_SD(i));
                    pc += TK_SD(i);
                }
                VM_NEXT();
            }
            {
                int more;
                uint32_t a = (uint32_t)(ra - L->stack);
                VM_PROTECT(more = tki_forcall(L, a, 2));
                L->top = L->stack + ci->top;
                if (more) {
                    VM_INTERRUPT(pc + TK_SD(i));
                    pc += TK_SD(i);
                }
            }
            VM_NEXT();
        }

        VM_CASE(CLOSURE) {
            tki_Proto *np = cl->p->child[TK_D(i)];
            tki_LClosure *ncl;
            int j;
            SAVEPC();
            ncl = tki_newlclosure(L, np, cl->env);
            /* The closure is stored first, so a local function captures
               itself by value. */
            tki_setobj(RA, ncl, TKI_TFUNCTION);
            for (j = 0; j < np->nupvals; j++) {
                int kind = np->upinfo[2 * j], idx = np->upinfo[2 * j + 1];
                if (kind == TK_UPVAL)
                    ncl->up[j] = base[idx];
                else if (kind == TK_UPUP)
                    ncl->up[j] = cl->up[idx];
                else
                    tki_setobj(&ncl->up[j], tki_findupval(L, base + idx), TKI_TUPVAL);
            }
            VM_GCCHECK();
            VM_NEXT();
        }

        VM_CASE(TRY) {
            if (!(L->frames[entry].flags & TKI_FR_ARMED)) {
                ci->u.pc = pc - 1;
                return RUN_ARM;
            }
            SAVEPC();
            pushhandler(L, (uint8_t)TK_A(i), pc + TK_SD(i));
            VM_NEXT();
        }

        VM_CASE(ENDTRY)
            L->nhandlers--;
            VM_NEXT();

        VM_CASE(VARPACK) {
            /* xs: T... packs the varargs as [...] does
               (docs/language/functions.md). */
            int nvar = (int)(ci->base - ci->func - 1) - cl->p->nparams, j;
            tki_Table *t;
            if (nvar < 0)
                nvar = 0;
            SAVEPC();
            t = tki_newtable(L, (uint32_t)nvar, 0);
            for (j = 0; j < nvar; j++) {
                t->array[j] = base[j - nvar];
                tki_barriert(g, t, &t->array[j]);
            }
            t->acount = (uint32_t)nvar;
            tki_settab(RA, t);
            VM_GCCHECK();
            VM_NEXT();
        }

        VM_CASE(THROW) {
            tk_Value v = *RA;
            SAVEPC();
            L->top = L->stack + ci->top;
            *L->top++ = v;
            tki_errorv(L);
        }

        VM_CASE(COVERAGE) {
            /* The opcode byte stays: it may be a BREAK over it. */
            uint32_t *w = (uint32_t *)(uintptr_t)(pc - 1);
            if (TK_E(*w) < TK_MAXE)
                *w = TK_EOP(TK_OP(*w), TK_E(*w) + 1);
            VM_NEXT();
        }

        VM_CASE(BREAK) {
            /* Over a breakpoint, or over every instruction while a thread
               single-steps (docs/embedding/c-api.md): the hook, then the
               instruction under it, whose operands are still in the word.
               At a breakpoint only debugbreak runs. */
            int d = cl->p->dbg->ops[pc - 1 - cl->p->code], op = d & TKI_OPMASK, st;
            tk_Hook h = d & TKI_BREAKBIT ? g->cb.debugbreak : L->singlestep ? g->cb.debugstep : NULL;
            if (h) {
                VM_PROTECT(st = runhook(L, h));
                if (st != TK_OK)
                    return RUN_YIELD;
            }
#ifdef VM_GOTO
            pc--;
            goto *disp[op];
#else
            i = TK_SETOP(i, op);
            goto redispatch;
#endif
        }


#ifndef VM_GOTO
        default:
            tki_assert(0);
            VM_NEXT();
#endif
        }
    }
}

void tki_executefrom(tk_State *L, uint32_t entry)
{
    uint16_t nccalls = L->nccalls, baseccalls = L->baseccalls;
    tki_Jmp j;
    if (!(L->frames[entry].flags & TKI_FR_ARMED)) {
        if (run(L, entry) != RUN_ARM)
            return;
        /* A TRY ran: from now on errors in these frames come back here. */
        L->frames[entry].flags |= TKI_FR_ARMED;
    }
    j.prev = L->jmp;
    L->jmp = &j;
    for (;;) {
        j.status = TK_OK;
        if (TKI_SETJMP(j.buf) == 0) {
            run(L, entry);
            break;
        }
        if (!catcherror(L, entry, j.status, nccalls, baseccalls)) {
            L->jmp = j.prev;
            tki_throw(L, j.status);
        }
    }
    L->jmp = j.prev;
}

void tki_execute(tk_State *L)
{
    tki_executefrom(L, (uint32_t)(L->ci - L->frames));
}
