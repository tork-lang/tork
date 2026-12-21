/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Type functions (docs/toolchain/check.md): a type func's
** body runs in a sandboxed libtork state with the `types` library, on type
** objects that stand for the checker's types. Only the public API is used.
*/
#include <stdio.h>
#include <stdlib.h>

#include "tork.h"
#include "tork_compile.h"
#include "tork_lib.h"
#include "tkt_check.h"

#define TYPEOBJ "tork.type"

typedef struct Box {
    Ty *t;
    int owned;                  /* made by this call: may be changed in place */
} Box;

typedef struct TfState {
    tk_State *L;
    PMap refs;                  /* TypeDef -> the function's ref + 1 */
} TfState;

static K *tfchecker(tk_State *L)
{
    return (K *)tk_callbacks(L)->userdata;
}

static void pushty(tk_State *L, Ty *t, int owned)
{
    Box *b = (Box *)tk_newuserdata(L, sizeof(Box));
    b->t = t;
    b->owned = owned;
    tkL_newmetatable(L, TYPEOBJ);
    tk_setmetatable(L, -2);
}

static Box *checkbox(tk_State *L, int idx)
{
    return (Box *)tkL_checkudata(L, idx, TYPEOBJ);
}

static Ty *checkty(tk_State *L, int idx)
{
    return tresolve(tfchecker(L), checkbox(L, idx)->t);
}

static Ty *optty(tk_State *L, int idx)
{
    return tk_isnoneornil(L, idx) ? NULL : checkty(L, idx);
}

static const char *tagof(Ty *t)
{
    switch (t->k) {
    case K_ANY: return "any";
    case K_UNKNOWN: return "unknown";
    case K_NEVER: return "never";
    case K_NIL: return "nil";
    case K_BOOL: return "boolean";
    case K_NUMBER: return "number";
    case K_INT: return "integer";
    case K_STRING: return "string";
    case K_VECTOR: return "vector";
    case K_BUFFER: return "buffer";
    case K_THREAD: return "thread";
    case K_USERDATA: return "userdata";
    case K_SINGLE: return "singleton";
    case K_UNION: return "union";
    case K_INTER: return "intersection";
    case K_TABLE: case K_TABLEANY: return "table";
    case K_FUNC: case K_FUNCANY: return "function";
    case K_CLASS: case K_TYPEOBJ: return "class";
    default: return "generic";
    }
}

/* ---- The types library. ---- */

static void droplib(tk_State *L)
{
    if (tk_gettop(L) > 0 && tk_rawequal(L, 1, tk_upvalueindex(1)))
        tk_remove(L, 1);
}

static int tsingleton(tk_State *L)
{
    droplib(L);
    switch (tk_type(L, 1)) {
    case TK_TSTRING: {
        size_t len;
        const char *s = tk_tolstring(L, 1, &len);
        pushty(L, tsingle(tfchecker(L), atom(tfchecker(L), s, len), 0), 1);
        return 1;
    }
    case TK_TBOOLEAN:
        pushty(L, tsingle(tfchecker(L), NULL, tk_toboolean(L, 1)), 1);
        return 1;
    case TK_TNIL:
        pushty(L, TY_NIL, 0);
        return 1;
    default:
        tkL_argerror(L, 1, "a string, a boolean or nil");
        return 0;
    }
}

static int tset(tk_State *L, int inter)
{
    droplib(L);
    int n = tk_gettop(L), i;
    Ty **v = (Ty **)karena(tfchecker(L), (size_t)(n ? n : 1) * sizeof(Ty *));
    for (i = 0; i < n; i++)
        v[i] = checkty(L, i + 1);
    pushty(L, inter ? tinter(tfchecker(L), v, (uint32_t)n) : tunion(tfchecker(L), v, (uint32_t)n), 1);
    return 1;
}

static int tunionof(tk_State *L) { return tset(L, 0); }
static int tinterof(tk_State *L) { return tset(L, 1); }

static int toptional_(tk_State *L)
{
    droplib(L);
    pushty(L, toptional(tfchecker(L), checkty(L, 1)), 1);
    return 1;
}

static void setprop(K *k, Shape *s, Atom *name, Ty *t, int acc)
{
    Field *f = sfield(s, name);
    if (t == NULL) {
        if (f) {
            uint32_t i = (uint32_t)(f - s->f);
            memmove(s->f + i, s->f + i + 1, (s->n - i - 1) * sizeof(Field));
            s->n--;
        }
        return;
    }
    f = saddfield(k, s, name, t);
    f->t = t;
    f->acc = (uint8_t)acc;
}

/* [read: t, write: t] or a type. */
static void propfrom(tk_State *L, int idx, Shape *s, Atom *name)
{
    if (tk_type(L, idx) == TK_TTABLE) {
        Ty *r, *w;
        tk_getfield(L, idx, "read");
        r = optty(L, -1);
        tk_getfield(L, idx, "write");
        w = optty(L, -1);
        tk_pop(L, 2);
        setprop(tfchecker(L), s, name, r ? r : w, r && w ? ACC_VAR : r ? ACC_LET : ACC_SET);
    } else {
        setprop(tfchecker(L), s, name, checkty(L, idx), ACC_VAR);
    }
}

static int tnewtable(tk_State *L)
{
    droplib(L);
    Ty *t = ttable(tfchecker(L), 0);
    if (!tk_isnoneornil(L, 1)) {
        tkL_checktype(L, 1, TK_TTABLE);
        tk_pushnil(L);
        while (tk_next(L, 1)) {
            if (tk_type(L, -2) == TK_TSTRING) {
                size_t len;
                const char *s = tk_tolstring(L, -2, &len);
                propfrom(L, tk_gettop(L), t->u.tab, atom(tfchecker(L), s, len));
            }
            tk_pop(L, 1);
        }
    }
    if (!tk_isnoneornil(L, 2)) {
        tkL_checktype(L, 2, TK_TTABLE);
        tk_getfield(L, 2, "index");
        t->u.tab->key = checkty(L, -1);
        tk_getfield(L, 2, "readResult");
        t->u.tab->val = checkty(L, -1);
        tk_pop(L, 2);
    }
    pushty(L, t, 1);
    return 1;
}

/* [head: [t...], tail: t?] */
static TList listfrom(tk_State *L, int idx)
{
    TList l;
    memset(&l, 0, sizeof l);
    l.v = (Ty **)karena(tfchecker(L), sizeof(Ty *));
    if (tk_isnoneornil(L, idx))
        return l;
    tkL_checktype(L, idx, TK_TTABLE);
    tk_getfield(L, idx, "head");
    if (tk_type(L, -1) == TK_TTABLE) {
        size_t n = tk_objlen(L, -1), i;
        l.v = (Ty **)karena(tfchecker(L), (n ? n : 1) * sizeof(Ty *));
        for (i = 0; i < n; i++) {
            tk_rawgeti(L, -1, (int64_t)i + 1);
            l.v[l.n++] = checkty(L, -1);
            tk_pop(L, 1);
        }
    }
    tk_getfield(L, idx, "tail");
    l.tail = optty(L, -1);
    tk_pop(L, 2);
    return l;
}

static void pushlist(tk_State *L, const TList *l)
{
    uint32_t i;
    tk_createtable(L, 0, 2);
    tk_createtable(L, (int)l->n, 0);
    for (i = 0; i < l->n; i++) {
        pushty(L, l->v[i], 0);
        tk_rawseti(L, -2, (int64_t)i + 1);
    }
    tk_setfield(L, -2, "head");
    if (l->tail) {
        pushty(L, l->tail, 0);
        tk_setfield(L, -2, "tail");
    }
}

static int tnewfunction(tk_State *L)
{
    droplib(L);
    Fn *f = KNEW(tfchecker(L), Fn);
    f->par = listfrom(L, 1);
    f->ret = listfrom(L, 2);
    f->nreq = f->par.n;
    pushty(L, tfunc(tfchecker(L), f), 1);
    return 1;
}

static Ty *copyty(K *k, Ty *t)
{
    if (t->k == K_TABLE) {
        Ty *c = ttable(k, t->u.tab->open);
        uint32_t i;
        c->u.tab->dictionary = t->u.tab->dictionary;
        c->u.tab->key = t->u.tab->key;
        c->u.tab->val = t->u.tab->val;
        for (i = 0; i < t->u.tab->n; i++) {
            Field *f = saddfield(k, c->u.tab, t->u.tab->f[i].name, t->u.tab->f[i].t);
            *f = t->u.tab->f[i];
        }
        return c;
    }
    return t;
}

static int tcopy(tk_State *L)
{
    droplib(L);
    pushty(L, copyty(tfchecker(L), checkty(L, 1)), 1);
    return 1;
}

/* ---- Type objects. ---- */

/* The table of a box, copied first when this call does not own it. */
static Shape *mutable_(tk_State *L, int idx)
{
    Box *b = checkbox(L, idx);
    Ty *t = tresolve(tfchecker(L), b->t);
    if (t->k != K_TABLE)
        tkL_error(L, "only a table type can be changed, not a %s", tagof(t));
    if (!b->owned) {
        b->t = copyty(tfchecker(L), t);
        b->owned = 1;
    }
    return b->t->u.tab;
}

static Atom *keyatom(tk_State *L, int idx)
{
    size_t len;
    const char *s;
    if (tk_type(L, idx) == TK_TUSERDATA) {
        Ty *t = checkty(L, idx);
        if (t->k == K_SINGLE && t->u.lit.s)
            return t->u.lit.s;
        tkL_argerror(L, idx, "a string or a string singleton");
    }
    s = tkL_checklstring(L, idx, &len);
    return atom(tfchecker(L), s, len);
}

static int mis(tk_State *L)
{
    tk_pushboolean(L, strcmp(tagof(checkty(L, 1)), tkL_checkstring(L, 2)) == 0);
    return 1;
}

static int mvalue(tk_State *L)
{
    Ty *t = checkty(L, 1);
    if (t->k != K_SINGLE) {
        tkL_error(L, "value() is for singleton types, not %s", tagof(t));
        return 0;
    }
    if (t->u.lit.s)
        tk_pushlstring(L, t->u.lit.s->s, t->u.lit.s->len);
    else
        tk_pushboolean(L, t->u.lit.b);
    return 1;
}

static int mcomponents(tk_State *L)
{
    Ty *t = checkty(L, 1);
    uint32_t i;
    if (t->k != K_UNION && t->k != K_INTER) {
        tkL_error(L, "components() is for unions and intersections, not %s", tagof(t));
        return 0;
    }
    tk_createtable(L, (int)t->u.set.n, 0);
    for (i = 0; i < t->u.set.n; i++) {
        pushty(L, t->u.set.v[i], 0);
        tk_rawseti(L, -2, (int64_t)i + 1);
    }
    return 1;
}

static void pushprop(tk_State *L, Ty *t, int acc)
{
    tk_createtable(L, 0, 2);
    if (acc != ACC_SET) {
        pushty(L, t, 0);
        tk_setfield(L, -2, "read");
    }
    if (acc != ACC_LET) {
        pushty(L, t, 0);
        tk_setfield(L, -2, "write");
    }
}

/* Enumerate in cmember's lookup order. A VM-owned visited set bounds protocol
   diamonds and cycles; the result itself retains only each first winning name.
   The ordinary non-inheriting case below needs no traversal set. */
static void classproperties(tk_State *L, K *k, Class *c, int out, int seen, unsigned depth)
{
    Class *x;
    uint32_t i;
    kwork(k, KWORK_TYPES, 1);
    if (tk_rawgetp(L, seen, c) != TK_TNIL) {
        tk_pop(L, 1);
        return;
    }
    tk_pop(L, 1);
    if (depth >= TKC_MAXDEPTH)
        kabort(k, TKT_OP_TYPES);
    tk_pushboolean(L, 1);
    tk_rawsetp(L, seen, c);
    /* All concrete/superclass members precede protocol requirements, even a
       requirement introduced by the most-derived class. */
    for (x = c; x; x = x->parent) {
        kwork(k, KWORK_TYPES, 1);
        cfill(k, x);
        for (i = 0; i < x->nmem; i++) {
            Mem *m = &x->mems[i];
            kwork(k, KWORK_TYPES, 1);
            if (m->kind != M_PROP && m->kind != M_METHOD)
                continue;
            if (tk_rawgetfield(L, out, m->name->s) != TK_TNIL) {
                tk_pop(L, 1);
                continue;
            }
            tk_pop(L, 1);
            pushprop(L, m->t, m->let ? ACC_LET : ACC_VAR);
            tk_rawsetfield(L, out, m->name->s);
        }
    }
    for (x = c; x; x = x->parent)
        for (i = 0; i < x->nproto; i++)
            classproperties(L, k, x->protos[i], out, seen, depth + 1);
}

static int mproperties(tk_State *L)
{
    Ty *t = checkty(L, 1);
    uint32_t i;
    tk_createtable(L, 0, 4);
    if (t->k == K_TABLE) {
        for (i = 0; i < t->u.tab->n; i++) {
            pushprop(L, t->u.tab->f[i].t, t->u.tab->f[i].acc);
            tk_setfield(L, -2, t->u.tab->f[i].name->s);
        }
    } else if (t->k == K_CLASS) {
        K *k = tfchecker(L);
        Class *c = t->u.cls.c;
        cfill(k, c);
        if (c->parent == NULL && c->nproto == 0) {
            /* Reverse stores preserve the first declaration's lookup precedence
               without an extra lookup or visited allocation per member. */
            for (i = c->nmem; i > 0; i--) {
                Mem *m = &c->mems[i - 1];
                kwork(k, KWORK_TYPES, 1);
                if (m->kind == M_PROP || m->kind == M_METHOD) {
                    pushprop(L, m->t, m->let ? ACC_LET : ACC_VAR);
                    tk_setfield(L, -2, m->name->s);
                }
            }
        } else {
            int out = tk_absindex(L, -1);
            tk_createtable(L, 0, 4);
            classproperties(L, k, c, out, tk_absindex(L, -1), 0);
            tk_pop(L, 1);
        }
    } else {
        tkL_error(L, "properties() is for table and class types, not %s", tagof(t));
        return 0;
    }
    return 1;
}

static int mreadprop(tk_State *L, int write)
{
    Ty *t = checkty(L, 1);
    Atom *name = keyatom(L, 2);
    if (t->k == K_TABLE) {
        Field *f = sfield(t->u.tab, name);
        if (f && (write ? f->acc != ACC_LET : f->acc != ACC_SET)) {
            pushty(L, f->t, 0);
            return 1;
        }
    } else if (t->k == K_CLASS) {
        Mem *m = cmember(tfchecker(L), t->u.cls.c, name, 0);
        if (m && !(write && m->let)) {
            pushty(L, m->t, 0);
            return 1;
        }
    }
    tk_pushnil(L);
    return 1;
}

static int mreadproperty(tk_State *L) { return mreadprop(L, 0); }
static int mwriteproperty(tk_State *L) { return mreadprop(L, 1); }

static int msetprop(tk_State *L, int acc)
{
    Shape *s = mutable_(L, 1);
    Atom *name = keyatom(L, 2);
    Ty *v = optty(L, 3);
    Field *f = sfield(s, name);
    if (acc != ACC_VAR && f && v) {
        /* set one side of an existing property */
        if (f->acc != acc)
            acc = ACC_VAR;
    }
    setprop(tfchecker(L), s, name, v, acc);
    return 0;
}

static int msetproperty(tk_State *L) { return msetprop(L, ACC_VAR); }
static int msetreadproperty(tk_State *L) { return msetprop(L, ACC_LET); }
static int msetwriteproperty(tk_State *L) { return msetprop(L, ACC_SET); }

static int mindexer(tk_State *L)
{
    Ty *t = checkty(L, 1);
    if (t->k != K_TABLE || t->u.tab->key == NULL) {
        tk_pushnil(L);
        return 1;
    }
    tk_createtable(L, 0, 3);
    pushty(L, t->u.tab->key, 0);
    tk_setfield(L, -2, "index");
    pushty(L, t->u.tab->val, 0);
    tk_setfield(L, -2, "readResult");
    pushty(L, t->u.tab->val, 0);
    tk_setfield(L, -2, "writeResult");
    return 1;
}

static int msetindexer(tk_State *L)
{
    Shape *s = mutable_(L, 1);
    s->key = checkty(L, 2);
    s->val = checkty(L, 3);
    return 0;
}

static int mparameters(tk_State *L)
{
    Ty *t = checkty(L, 1);
    if (t->k != K_FUNC) {
        tkL_error(L, "parameters() is for function types, not %s", tagof(t));
        return 0;
    }
    pushlist(L, &t->u.fn->par);
    return 1;
}

static int mreturns(tk_State *L)
{
    Ty *t = checkty(L, 1);
    if (t->k != K_FUNC) {
        tkL_error(L, "returns() is for function types, not %s", tagof(t));
        return 0;
    }
    pushlist(L, &t->u.fn->ret);
    return 1;
}

static int mname(tk_State *L)
{
    Ty *t = checkty(L, 1);
    if (t->k != K_CLASS && t->k != K_TYPEOBJ) {
        tkL_error(L, "name() is for class types, not %s", tagof(t));
        return 0;
    }
    tk_pushstring(L, t->u.cls.c->name->s);
    return 1;
}

static const tkL_Reg methods[] = {
    {"is", mis},
    {"value", mvalue},
    {"components", mcomponents},
    {"properties", mproperties},
    {"readProperty", mreadproperty},
    {"writeProperty", mwriteproperty},
    {"setProperty", msetproperty},
    {"setReadProperty", msetreadproperty},
    {"setWriteProperty", msetwriteproperty},
    {"indexer", mindexer},
    {"setIndexer", msetindexer},
    {"parameters", mparameters},
    {"returns", mreturns},
    {"name", mname},
    {NULL, NULL}
};

static int mindex(tk_State *L)
{
    const char *key = tkL_checkstring(L, 2);
    checkbox(L, 1);
    if (strcmp(key, "tag") == 0) {
        tk_pushstring(L, tagof(checkty(L, 1)));
        return 1;
    }
    tk_getfield(L, tk_upvalueindex(1), key);
    if (tk_isnil(L, -1)) {
        tkL_error(L, "'%s' is not a member of a type", key);
        return 0;
    }
    return 1;
}

/* An equality assumption closes only after a table/function/type constructor
   makes structural progress. Alias/set cycles alone cannot prove a match. */
typedef struct TypeEqual {
    const struct TypeEqual *previous;
    Ty *a, *b;
    unsigned guard;
} TypeEqual;

/* Compare complete structure, not mutual assignability: Any, optional extra
   arguments and field access permissions must never erase schema information. */
static int typeequal(K *k, Ty *a, Ty *b, const TypeEqual *previous, unsigned guard, unsigned depth);

/* Packs retain both the fixed positions and their exact optional tail. */
static int listequal(K *k, const TList *a, const TList *b, const TypeEqual *previous,
                     unsigned guard, unsigned depth)
{
    uint32_t i;
    if (a->n != b->n) return 0;
    for (i = 0; i < a->n; i++)
        if (!typeequal(k, a->v[i], b->v[i], previous, guard, depth)) return 0;
    return typeequal(k, a->tail, b->tail, previous, guard, depth);
}

/* Every set component needs an equal counterpart; ordering and redundant
   alternatives carry no type information. Work is charged for each candidate. */
static int setequal(K *k, Ty *a, Ty *b, const TypeEqual *previous, unsigned guard, unsigned depth)
{
    uint32_t i, j;
    for (i = 0; i < a->u.set.n; i++) {
        for (j = 0; j < b->u.set.n; j++)
            if (typeequal(k, a->u.set.v[i], b->u.set.v[j], previous, guard, depth)) break;
        if (j == b->u.set.n) return 0;
    }
    return 1;
}

/* Bounded graph equality keeps nominal and generic declaration identity while
   allowing structurally equal aliases and copies, including recursive tables. */
static int typeequal(K *k, Ty *a, Ty *b, const TypeEqual *previous, unsigned guard, unsigned depth)
{
    const TypeEqual *seen;
    TypeEqual pair;
    uint32_t i, j;
    kwork(k, KWORK_TYPES, 1);
    if (a == b) return 1;
    if (!a || !b) return 0;
    if (depth >= TKC_MAXDEPTH) kabort(k, TKT_OP_TYPES);
    for (seen = previous; seen; seen = seen->previous)
        if (seen->a == a && seen->b == b) {
            if (guard > seen->guard) return 1;
            kabort(k, TKT_OP_TYPES);
        }
    pair.previous = previous; pair.a = a; pair.b = b; pair.guard = guard;
    if (a->k == K_LAZY || b->k == K_LAZY)
        return typeequal(k, a->k == K_LAZY ? tdefresolve(k, a->u.lazy.def) : a,
                         b->k == K_LAZY ? tdefresolve(k, b->u.lazy.def) : b,
                         &pair, guard, depth + 1);
    if (a->k != b->k) return 0;
    switch (a->k) {
    case K_SINGLE:
        return a->u.lit.s == b->u.lit.s && (a->u.lit.s || a->u.lit.b == b->u.lit.b);
    case K_GENERIC: case K_GPACK:
        return a->u.gen.id == b->u.gen.id;
    case K_CLASS: case K_TYPEOBJ:
        if (a->u.cls.c != b->u.cls.c || a->u.cls.nargs != b->u.cls.nargs) return 0;
        for (i = 0; i < a->u.cls.nargs; i++)
            if (!typeequal(k, a->u.cls.args[i], b->u.cls.args[i], &pair, guard + 1, depth + 1)) return 0;
        return 1;
    case K_META:
        return typeequal(k, a->u.meta.of, b->u.meta.of, &pair, guard + 1, depth + 1);
    case K_TABLE: {
        const Shape *x = a->u.tab, *y = b->u.tab;
        if (x->n != y->n || x->open != y->open || x->dictionary != y->dictionary ||
            !typeequal(k, x->key, y->key, &pair, guard + 1, depth + 1) ||
            !typeequal(k, x->val, y->val, &pair, guard + 1, depth + 1)) return 0;
        for (i = 0; i < x->n; i++) {
            const Field *right = &y->f[i];
            if (x->f[i].name != right->name) {
                for (j = 0; j < y->n; j++) {
                    kwork(k, KWORK_TYPES, 1);
                    if (x->f[i].name == y->f[j].name) break;
                }
                if (j == y->n) return 0;
                right = &y->f[j];
            }
            if (x->f[i].acc != right->acc ||
                !typeequal(k, x->f[i].t, right->t, &pair, guard + 1, depth + 1)) return 0;
        }
        return 1;
    }
    case K_FUNC: {
        const Fn *x = a->u.fn, *y = b->u.fn;
        if (x->nreq != y->nreq || x->ngen != y->ngen || x->async != y->async || x->throws != y->throws ||
            x->method != y->method || x->discardable != y->discardable ||
            !listequal(k, &x->par, &y->par, &pair, guard + 1, depth + 1) ||
            !listequal(k, &x->ret, &y->ret, &pair, guard + 1, depth + 1)) return 0;
        for (i = 0; i < x->ngen; i++)
            if (!typeequal(k, x->gen[i], y->gen[i], &pair, guard + 1, depth + 1)) return 0;
        for (i = 0; i < x->par.n; i++) {
            kwork(k, KWORK_TYPES, 1);
            if ((x->labels ? x->labels[i] : NULL) != (y->labels ? y->labels[i] : NULL)) return 0;
            if ((x->skip ? x->skip[i] : 0) != (y->skip ? y->skip[i] : 0)) return 0;
        }
        return 1;
    }
    case K_UNION: case K_INTER:
        return setequal(k, a, b, &pair, guard, depth + 1) &&
               setequal(k, b, a, &pair, guard, depth + 1);
    default:
        return 1;
    }
}

/* Public Type equality preserves structure; subtyping remains a separate rule. */
static int meq(tk_State *L)
{
    Ty *a = checkty(L, 1), *b = checkty(L, 2);
    tk_pushboolean(L, typeequal(tfchecker(L), a, b, NULL, 0, 0));
    return 1;
}

static int mtostring(tk_State *L)
{
    char buf[600];
    tk_pushstring(L, tstr(tfchecker(L), checkty(L, 1), buf, sizeof buf));
    return 1;
}

static const tkL_Reg lib[] = {
    {"singleton", tsingleton},
    {"unionOf", tunionof},
    {"intersectionOf", tinterof},
    {"optional", toptional_},
    {"newTable", tnewtable},
    {"newFunction", tnewfunction},
    {"copy", tcopy},
    {NULL, NULL}
};

static int initializestate(tk_State *L)
{
    static const struct { const char *name; Ty *t; } prims[] = {
        { "any", (Ty *)(const void *)&TY_ANY_ }, { "unknown", (Ty *)(const void *)&TY_UNKNOWN_ }, { "never", (Ty *)(const void *)&TY_NEVER_ }, { "nil", (Ty *)(const void *)&TY_NIL_ },
        { "boolean", (Ty *)(const void *)&TY_BOOL_ }, { "number", (Ty *)(const void *)&TY_NUMBER_ }, { "integer", (Ty *)(const void *)&TY_INT_ }, { "string", (Ty *)(const void *)&TY_STRING_ },
        { "vector", (Ty *)(const void *)&TY_VECTOR_ }, { "buffer", (Ty *)(const void *)&TY_BUFFER_ }, { "thread", (Ty *)(const void *)&TY_THREAD_ },
        { "userdata", (Ty *)(const void *)&TY_USERDATA_ }
    };
    size_t i;
    tk_openlibs(L);
    tkL_newmetatable(L, TYPEOBJ);
    tk_createtable(L, 0, 16);
    tkL_register(L, NULL, methods);
    tk_pushcclosure(L, mindex, "type.__index", 1);
    tk_setfield(L, -2, "__index");
    tk_pushcfunction(L, meq, "type.__eq");
    tk_setfield(L, -2, "__eq");
    tk_pushcfunction(L, mtostring, "type.__tostring");
    tk_setfield(L, -2, "__tostring");
    tk_pop(L, 1);
    tk_createtable(L, 0, 20);
    for (i = 0; lib[i].name; i++) {
        /* types.f(x) is a method call (docs/language/types.md): the library comes
           first, and is dropped. */
        tk_pushvalue(L, -1);
        tk_pushcclosure(L, lib[i].func, lib[i].name, 1);
        tk_setfield(L, -2, lib[i].name);
    }
    for (i = 0; i < sizeof prims / sizeof prims[0]; i++) {
        pushty(L, prims[i].t, 0);
        tk_setfield(L, -2, prims[i].name);
    }
    tk_setfield(L, TK_GLOBALSINDEX, "types");
    tk_sandbox(L);
    return 0;
}

static void instruction(tk_State *L, tk_Debug *ar)
{
    K *k = tfchecker(L);
    (void)ar;
    if (k->usage.instructions == k->limits.instructions)
        k->operationerror = TKT_OP_TYPEFUNC;
    else if (k->cancelled && k->cancelled(k->cancelud))
        k->operationerror = TKT_OP_CANCELLED;
    if (k->operationerror) {
        tkL_error(L, "%s", tkt_operationmessage(k->operationerror));
        return;
    }
    k->usage.instructions++;
}

static tk_State *newstate(K *k)
{
    tk_State *L = tk_newstate(kvmalloc, k, NULL);
    int status;
    if (L == NULL) {
        kabort(k, k->operationerror ? k->operationerror : TKT_OP_ALLOCATION);
        return NULL;
    }
    tk_callbacks(L)->userdata = k;
    status = tk_cpcall(L, initializestate, NULL);
    if (status != TK_OK) {
        tk_close(L);
        kabort(k, k->operationerror ? k->operationerror : TKT_OP_ALLOCATION);
        return NULL;
    }
    tk_callbacks(L)->debugstep = instruction;
    tk_singlestep(L, 1);
    return L;
}

/* ---- Applying. ---- */

typedef struct TFCall {
    Ty **args;
    uint32_t n;
    uintptr_t ref;
    int save;
    Ty *result;
} TFCall;

static int tfcall_c(tk_State *L)
{
    TFCall *c = (TFCall *)tk_touserdata(L, 1);
    uint32_t i;
    if (c->save) {
        /* Saved function is at slot 1 of the caller's stack? No: pass via registry. */
        tk_getfield(L, TK_REGISTRYINDEX, "_tffn");
        c->ref = (uintptr_t)tk_ref(L, -1) + 1;
        tk_pushnil(L);
        tk_setfield(L, TK_REGISTRYINDEX, "_tffn");
        return 0;
    }
    tkL_checkstack(L, (int)c->n + 6, "too many type arguments");
    tk_getref(L, (int)(c->ref - 1));
    for (i = 0; i < c->n; i++)
        pushty(L, c->args[i], 0);
    tk_call(L, (int)c->n, 1);
    {
        Box *b = (Box *)tk_touserdata(L, -1);
        if (b && tk_getmetatable(L, -1)) {
            tkL_newmetatable(L, TYPEOBJ);
            if (tk_rawequal(L, -1, -2))
                c->result = b->t;
            tk_pop(L, 2);
        }
    }
    return 0;
}

Ty *tfapply(K *k, TypeDef *d, Ty **args, uint32_t n, uint32_t pos)
{
    TfState *st = (TfState *)k->tfstate;
    const tkc_TypeFunc *tf = d->tfunc;
    tk_State *L;
    uintptr_t ref;
    Ty *r = TY_ERR;
    TFCall call;
    if (st) ktouch(k, st);
    if (st == NULL) {
        st = (TfState *)kcalloc(k, 1, sizeof *st);
        if (st == NULL)
            return TY_ERR;
        st->L = newstate(k);
        k->tfstate = st;
    }
    L = st->L;
    if (L == NULL)
        return TY_ERR;
    if (n != tf->f->nparams) {
        kerror(k, E1047, pos, "type function '%s' takes %u types, but %u are given", d->name->s,
               (unsigned)tf->f->nparams, (unsigned)n);
        return TY_ERR;
    }
    ref = (uintptr_t)pget(&st->refs, d);
    if (ref == 0) {
        /* Its source, as a chunk returning the function. */
        const char *src = d->file->src + tf->start;
        size_t len = tf->end - tf->start, cl;
        char *chunk = (char *)kalloc(k, len + strlen(tf->name->data) + 16);
        char name[300];
        int status;
        if (chunk == NULL) {
            return TY_ERR;
        }
        memcpy(chunk, src, len);
        cl = len + (size_t)snprintf(chunk + len, strlen(tf->name->data) + 16, "\nreturn %s\n", tf->name->data);
        snprintf(name, sizeof name, "=type func %s", tf->name->data);
        {
            tkc_Options options;
            char *bytecode;
            size_t size;
            memset(&options, 0, sizeof options);
            options.optimize = options.debuginfo = 1;
            options.alloc = kvmalloc;
            options.ud = k;
            bytecode = tkc_compile(chunk, cl, name, &options, &size);
            if (bytecode == NULL)
                kabort(k, k->operationerror ? k->operationerror : TKT_OP_ALLOCATION);
            status = tk_load(L, name, bytecode, size, TK_GLOBALSINDEX);
            tkc_free(bytecode);
        }
        kfree(k, chunk);
        if (status == TK_OK)
            status = tk_pcall(L, 0, 1, TK_NOHANDLER);
        if (status == TK_ERRMEM || k->operationerror)
            kabort(k, k->operationerror ? k->operationerror : TKT_OP_ALLOCATION);
        if (status != TK_OK || tk_type(L, -1) != TK_TFUNCTION) {
            kerror(k, E1048, pos, "type function '%s': %s", d->name->s,
                   tk_type(L, -1) == TK_TSTRING ? tk_tostring(L, -1) : "it does not compile");
            tk_settop(L, 0);
            return TY_ERR;
        }
        tk_setfield(L, TK_REGISTRYINDEX, "_tffn");
        memset(&call, 0, sizeof call);
        call.save = 1;
        status = tk_cpcall(L, tfcall_c, &call);
        tk_settop(L, 0);
        if (status == TK_ERRMEM || k->operationerror)
            kabort(k, k->operationerror ? k->operationerror : TKT_OP_ALLOCATION);
        if (status != TK_OK || call.ref == 0)
            return TY_ERR;
        ref = call.ref;
        pset(k, &st->refs, d, (void *)ref);
    }
    memset(&call, 0, sizeof call);
    call.args = args;
    call.n = n;
    call.ref = ref;
    call.result = TY_ERR;
    {
        int status = tk_cpcall(L, tfcall_c, &call);
        if (status == TK_ERRMEM || k->operationerror) {
            tk_settop(L, 0);
            kabort(k, k->operationerror ? k->operationerror : TKT_OP_ALLOCATION);
        }
        if (status != TK_OK) {
            kerror(k, E1049, pos, "type function '%s' failed: %s", d->name->s,
                   tk_type(L, -1) == TK_TSTRING ? tk_tostring(L, -1) : "an error");
        } else {
            r = call.result;
            if (r == TY_ERR)
                kerror(k, E1050, pos, "type function '%s' must return a type", d->name->s);
        }
    }
    tk_settop(L, 0);
    return r;
}

void tffree(K *k)
{
    TfState *st = (TfState *)k->tfstate;
    if (st == NULL)
        return;
    ktouch(k, st);
    if (st->L)
        tk_close(st->L);
    pfree(k, &st->refs);
    kfree(k, st);
    k->tfstate = NULL;
}
