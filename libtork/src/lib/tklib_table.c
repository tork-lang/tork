/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The table methods (docs/language/values.md#table-methods), which method
** calls on tables fall back to, with 1-based positions, and the global
** Array(repeating:count:). The table is the method's first argument.
*/
#include <string.h>

#include "tork_lib.h"
#include "tk_gc.h"
#include "tk_string.h"
#include "tk_table.h"
#include "tk_vm.h"
#include "tklib_builtins.h"

#ifndef TORK_NO_LIB_TABLE

void tki_std_table_run(tk_State *L);

#define ARG(L, arg) ((L)->stack + (L)->ci->base + (arg) - 1)

static tki_Table *checktab(tk_State *L, int arg)
{
    tkL_checktype(L, arg, TK_TTABLE);
    return tki_tabv(ARG(L, arg));
}

/* Pushes a new table, as the result. */
static void pushtab(tk_State *L, tki_Table *t)
{
    tki_settab(L->top, t);
    L->top++;
}

static void notreadonly(tk_State *L, const tki_Table *t)
{
    if (t->flags & TKI_TF_READONLY)
        tkL_error(L, "attempt to modify a readonly table");
}

/* Shared by several methods. Out of line so each caller does not grow a copy. */
static TKI_NOINLINE void setnum(tk_State *L, tki_Table *t, double k, const tk_Value *v)
{
    if (tki_isnil(v)) {
        const tk_Value *old = tki_tgetnum(t, k);
        if (old != &tki_nilvalue)
            tki_setnil((tk_Value *)old);
        return;
    }
    *tki_tsetnum(L, t, k) = *v;
    tki_barriert(L->g, t, v);
}

/* Moves t[f..e] to t[d..] within one table, in the order that does not
   overwrite what is still to be moved. */
static TKI_NOINLINE void shift(tk_State *L, tki_Table *t, int f, int e, int d)
{
    int n = e - f + 1, i;
    if (n <= 0)
        return;
    if ((unsigned)(f - 1) < t->asize && (unsigned)(d - 1) < t->asize &&
        (unsigned)(f - 1) + (unsigned)n <= t->asize && (unsigned)(d - 1) + (unsigned)n <= t->asize) {
        memmove(&t->array[d - 1], &t->array[f - 1], (size_t)n * sizeof(tk_Value));
        return;
    }
    if (d <= f) {
        for (i = 0; i < n; i++) {
            tk_Value v = *tki_tgetnum(t, f + i);
            setnum(L, t, d + i, &v);
        }
    } else {
        for (i = n - 1; i >= 0; i--) {
            tk_Value v = *tki_tgetnum(t, f + i);
            setnum(L, t, d + i, &v);
        }
    }
}

static int t_append(tk_State *L)
{
    tki_Table *t = checktab(L, 1);
    tkL_checkany(L, 2);
    notreadonly(L, t);
    setnum(L, t, (double)tki_len(t) + 1, ARG(L, 2));
    return 0;
}

static int t_appendcontents(tk_State *L)
{
    tki_Table *t = checktab(L, 1), *o = checktab(L, 2);
    int n = (int)tki_len(t), m = (int)tki_len(o), i;
    notreadonly(L, t);
    if (m == 0)
        return 0;
    tkL_argcheck(L, m <= 0x7FFFFFFF - n, 2, "too many elements");
    if ((uint32_t)n <= t->asize && (uint32_t)(n + m) > t->asize)
        tki_resize(L, t, (uint32_t)(n + m), tki_nodecap(t));
    for (i = 0; i < m; i++) {
        tk_Value v = *tki_tgetnum(o, i + 1);
        if (tki_valisstruct(&v))
            tki_settab(&v, tki_copystruct(L, tki_tabv(&v)));
        setnum(L, t, n + 1 + i, &v);
    }
    return 0;
}

static int t_insert(tk_State *L)
{
    tki_Table *t = checktab(L, 1);
    int n = (int)tki_len(t), pos;
    tkL_checkany(L, 2);
    pos = tkL_checkint(L, 3);
    tkL_argcheck(L, 1 <= pos && pos <= n + 1, 3, "position out of bounds");
    notreadonly(L, t);
    shift(L, t, pos, n, pos + 1);
    setnum(L, t, pos, ARG(L, 2));
    return 0;
}

/* Removes t[pos] of t[1...n], shifting the rest down, and pushes it. */
static int removeat(tk_State *L, tki_Table *t, int pos, int n)
{
    notreadonly(L, t);
    *L->top++ = *tki_tgetnum(t, pos);
    shift(L, t, pos + 1, n, pos);
    setnum(L, t, n, &tki_nilvalue);
    return 1;
}

static int t_remove(tk_State *L)
{
    tki_Table *t = checktab(L, 1);
    int n = (int)tki_len(t), pos = tkL_checkint(L, 2);
    tkL_argcheck(L, 1 <= pos && pos <= n, 2, "position out of bounds");
    return removeat(L, t, pos, n);
}

static int t_removefirst(tk_State *L)
{
    tki_Table *t = checktab(L, 1);
    int n = (int)tki_len(t);
    if (n == 0)
        tkL_error(L, "'removeFirst' on an empty table");
    return removeat(L, t, 1, n);
}

static int t_removelast(tk_State *L)
{
    tki_Table *t = checktab(L, 1);
    int n = (int)tki_len(t);
    if (n == 0)
        tkL_error(L, "'removeLast' on an empty table");
    return removeat(L, t, n, n);
}

/* The text of t[i], a string or a number (num holds the number's). */
static TKI_NOINLINE const char *fieldtext(tk_State *L, const tki_Table *t, int i, char *num, size_t *len)
{
    const tk_Value *v = tki_tgetnum(t, i);
    if (v->tag == TKI_TSTRING) {
        *len = tki_strv(v)->len;
        return tki_strdata(tki_strv(v));
    }
    if (v->tag == TKI_TNUMBER) {
        *len = (size_t)tki_num2str(num, v->u.num);
        return num;
    }
    if (v->tag == TKI_TINTEGER) {
        *len = (size_t)tki_int2str(num, v->u.i64);
        return num;
    }
    tkL_error(L, "invalid value (%s) at index %d in table for 'joined'", tki_objtypename(L, v), i);
    return NULL;
}

/* Two passes: the length, then the text, written straight into the result
   when it is long. */
static int t_joined(tk_State *L)
{
    size_t lsep, total = 0, len;
    tki_Table *t = checktab(L, 1);
    const char *sep = tkL_optlstring(L, 2, "", &lsep);
    int first = 1, last = (int)tki_len(t), i;
    char num[TKI_MAXNUM2STR], *p;
    tki_String *r = NULL;
    for (i = first; i <= last; i++) {
        (void)fieldtext(L, t, i, num, &len);
        total += len + (i < last ? lsep : 0);
        if (total >= 0x7FFFFFFFu)
            tki_throw(L, TK_ERRMEM);
        if (i == last)
            break; /* last may be the largest int */
    }
    if (total == 0) {
        tk_pushlstring(L, "", 0);
        return 1;
    }
    tki_gccheck(L);
    if (total > TKI_MAXSMALL) {
        r = tki_strbegin(L, total);
        p = tki_strdata(r);
    } else {
        p = tki_sbreserve(L, total);
    }
    for (i = first; i <= last; i++) {
        const char *s = fieldtext(L, t, i, num, &len);
        memcpy(p, s, len);
        p += len;
        if (i == last)
            break;
        memcpy(p, sep, lsep);
        p += lsep;
    }
    if (r) {
        r = tki_strend(L, r);
    } else {
        tki_sbadvance(L->g, total);
        r = tki_sbfinish(L);
    }
    tki_setstr(L->top, r);
    L->top++;
    return 1;
}

static int t_unpack(tk_State *L)
{
    tki_Table *t = checktab(L, 1);
    int i = tkL_optint(L, 2, 1);
    int e = tk_type(L, 3) > TK_TNIL ? tkL_checkint(L, 3) : (int)tki_len(t);
    unsigned n;
    if (i > e)
        return 0;
    n = (unsigned)e - (unsigned)i;
    if (n >= 0x7FFFFFFFu || !tk_checkstack(L, (int)++n))
        tkL_error(L, "too many results to unpack");
    if (i == 1 && n <= t->asize) {
        memcpy(L->top, t->array, n * sizeof(tk_Value));
        L->top += n;
    } else {
        for (; i <= e; i++)
            *L->top++ = *tki_tgetnum(t, i);
    }
    for (i = 1; i <= (int)n; i++) {
        tk_Value *v = L->top - i;
        if (tki_valisstruct(v))
            tki_settab(v, tki_copystruct(L, tki_tabv(v)));
    }
    return (int)n;
}

/* ---- sort: quicksort on the array part with a median of three, a heap
   sort when the partitions keep coming out uneven, and an error for an
   order function that is not a strict order. ---- */

typedef struct Sorter {
    tk_State *L;
    tki_Table *t;
    uint32_t n;          /* the array part's size when sorting started */
    int hascmp;
    int kind;            /* how LESS compares */
    tk_Value cmp;        /* the order function, when hascmp */
} Sorter;

/* Out of line, like strless below: inlined at every comparison in the sort
   they push the runtime past the size gate (benchmarks/). */
static TKI_NOINLINE int sortless(Sorter *s, uint32_t i, uint32_t j)
{
    tk_State *L = s->L;
    tk_Value a = s->t->array[i], b = s->t->array[j];
    int r;
    if (!s->hascmp) {
        if (a.tag == TKI_TNUMBER && b.tag == TKI_TNUMBER)
            return a.u.num < b.u.num;
        r = tki_lessthan(L, &a, &b);
    } else {
        tk_Value *top = L->top;
        top[0] = s->cmp;
        top[1] = a;
        top[2] = b;
        L->top = top + 3;
        tki_call(L, top, 1);
        L->top--;
        r = !tki_isfalse(L->top);
    }
    if (s->t->asize != s->n || (s->t->flags & TKI_TF_READONLY))
        tkL_error(L, "table modified during sorting");
    return r;
}

static void sortswap(Sorter *s, uint32_t i, uint32_t j)
{
    tk_Value v = s->t->array[i];
    s->t->array[i] = s->t->array[j];
    s->t->array[j] = v;
}

/* A string's order, as the < operator's. */
static TKI_NOINLINE int strless(const tk_Value *a, const tk_Value *b)
{
    const tki_String *x = tki_strv(a), *y = tki_strv(b);
    size_t n = x->len < y->len ? x->len : y->len;
    int r;
    if (x == y)
        return 0;
    r = memcmp(tki_strdata(x), tki_strdata(y), n);
    return r != 0 ? r < 0 : x->len < y->len;
}

/* The heap sort and the quicksort, comparing with LESS(s, i, j). */
#define SORTFUNCS(NAME, LESS) \
    /* Restores the heap below root in [lo, lo + count). */ \
    static void NAME##sift(Sorter *s, uint32_t lo, uint32_t count, uint32_t root) \
    { \
        for (;;) { \
            uint32_t child = 2 * root + 1, big = root; \
            if (child >= count) \
                return; \
            if (LESS(s, lo + big, lo + child)) \
                big = child; \
            if (child + 1 < count && LESS(s, lo + big, lo + child + 1)) \
                big = child + 1; \
            if (big == root) \
                return; \
            sortswap(s, lo + root, lo + big); \
            root = big; \
        } \
    } \
    static void NAME##heap(Sorter *s, uint32_t lo, uint32_t hi) \
    { \
        uint32_t count = hi - lo + 1, i; \
        for (i = count / 2; i-- > 0;) \
            NAME##sift(s, lo, count, i); \
        for (i = count - 1; i > 0; i--) { \
            sortswap(s, lo, lo + i); \
            NAME##sift(s, lo, i, 0); \
        } \
    } \
    /* Sorts [lo, hi]; budget bounds the depth before the heap sort. */ \
    static void NAME##quick(Sorter *s, uint32_t lo, uint32_t hi, uint32_t budget) \
    { \
        while (lo < hi) { \
            uint32_t mid, i, j, piv; \
            if (budget == 0) { \
                NAME##heap(s, lo, hi); \
                return; \
            } \
            /* Order lo, mid, hi: a small sort and the pivot choice. */ \
            if (LESS(s, hi, lo)) \
                sortswap(s, lo, hi); \
            if (hi - lo == 1) \
                return; \
            mid = lo + (hi - lo) / 2; \
            if (LESS(s, mid, lo)) \
                sortswap(s, mid, lo); \
            else if (LESS(s, hi, mid)) \
                sortswap(s, mid, hi); \
            if (hi - lo == 2) \
                return; \
            piv = hi - 1; \
            sortswap(s, mid, piv); \
            /* lo and hi bound the scans for a consistent order. */ \
            i = lo; \
            j = piv; \
            for (;;) { \
                while (LESS(s, ++i, piv)) \
                    if (i >= hi) \
                        tkL_error(s->L, "invalid order function for sorting"); \
                while (LESS(s, piv, --j)) \
                    if (j <= lo) \
                        tkL_error(s->L, "invalid order function for sorting"); \
                if (j < i) \
                    break; \
                sortswap(s, i, j); \
            } \
            sortswap(s, piv, i); \
            budget = budget / 2 + budget / 4; \
            /* Recurse into the smaller side; loop on the larger. */ \
            if (i - lo < hi - i) { \
                if (i > lo) \
                    NAME##quick(s, lo, i - 1, budget); \
                lo = i + 1; \
            } else { \
                NAME##quick(s, i + 1, hi, budget); \
                if (i == 0) \
                    return; \
                hi = i - 1; \
            } \
        } \
    }

/* kind 0 any values (sortless), 2 only strings; only numbers, the common
   case, get their own copy. Neither strings nor numbers run Tork code, so
   nothing can change the table. */
#define LESS(s, i, j) ((s)->kind == 2 ? strless(&(s)->t->array[i], &(s)->t->array[j]) : sortless(s, i, j))
#define NUMLESS(s, i, j) ((s)->t->array[i].u.num < (s)->t->array[j].u.num)
SORTFUNCS(, LESS)
SORTFUNCS(num, NUMLESS)

/* Sorts t[1...#t], with the order function at argument 2, if any. */
static void sortin(tk_State *L, tki_Table *t)
{
    uint32_t n = (uint32_t)tki_len(t);
    Sorter s;
    s.hascmp = 0;
    if (tk_type(L, 2) > TK_TNIL) {
        tkL_checktype(L, 2, TK_TFUNCTION);
        s.hascmp = 1;
        s.cmp = L->stack[L->ci->base + 1];
    }
    tk_settop(L, 2);
    if (!tk_checkstack(L, 3))
        tkL_error(L, "stack overflow");
    if (n > t->asize)
        tki_resize(L, t, n, tki_nodecap(t));
    s.L = L;
    s.t = t;
    s.n = t->asize;
    if (n > 1) {
        /* Without an order function, all numbers or all strings compare
           in place. */
        uint32_t j;
        int tag = s.hascmp ? -1 : t->array[0].tag;
        for (j = 1; j < n && (tag == TKI_TNUMBER || tag == TKI_TSTRING); j++)
            if (t->array[j].tag != tag)
                tag = -1;
        s.kind = tag == TKI_TSTRING ? 2 : 0;
        if (tag == TKI_TNUMBER)
            numquick(&s, 0, n - 1, n);
        else
            quick(&s, 0, n - 1, n);
    }
}

static int t_sort(tk_State *L)
{
    tki_Table *t = checktab(L, 1);
    notreadonly(L, t);
    sortin(L, t);
    return 0;
}

/* A new array of t[first...last], or an empty one. */
static TKI_NOINLINE tki_Table *slice(tk_State *L, tki_Table *t, int first, int last)
{
    uint32_t m = last >= first ? (uint32_t)(last - first) + 1 : 0, j;
    tki_Table *c;
    tki_gccheck(L);
    c = tki_newtable(L, m, 0);
    for (j = 0; j < m; j++) {
        c->array[j] = *tki_tgetnum(t, first + (int)j);
        tki_barriert(L->g, c, &c->array[j]);
    }
    c->acount = m;
    tki_ownstructs(L, c);
    return c;
}

static int t_sorted(tk_State *L)
{
    tki_Table *t = checktab(L, 1), *c = slice(L, t, 1, (int)tki_len(t));
    /* The copy takes the table's place, which keeps it alive. */
    tki_settab(ARG(L, 1), c);
    sortin(L, c);
    tk_settop(L, 1);
    return 1;
}

/* How many elements to drop: argument 2, 1 when omitted, at most n. */
static int dropcount(tk_State *L, int n)
{
    int k = tkL_optint(L, 2, 1);
    tkL_argcheck(L, k >= 0, 2, "count out of range");
    return k < n ? k : n;
}

static int t_dropfirst(tk_State *L)
{
    tki_Table *t = checktab(L, 1);
    int n = (int)tki_len(t);
    pushtab(L, slice(L, t, dropcount(L, n) + 1, n));
    return 1;
}

static int t_droplast(tk_State *L)
{
    tki_Table *t = checktab(L, 1);
    int n = (int)tki_len(t);
    pushtab(L, slice(L, t, 1, n - dropcount(L, n)));
    return 1;
}

static int t_array(tk_State *L)
{
    int n = tkL_checkint(L, 2), i;
    tk_Value v = *ARG(L, 1);
    tki_Table *t;
    tkL_argcheck(L, n >= 0, 2, "count out of range");
    tki_gccheck(L);
    t = tki_newtable(L, (uint32_t)n, 0);
    if (!tki_isnil(&v)) {
        for (i = 0; i < n; i++)
            t->array[i] = v;
        t->acount = (uint32_t)n;
        tki_barriert(L->g, t, &v);
        if (tki_valisstruct(&v))
            tki_ownstructs(L, t);
    }
    pushtab(L, t);
    return 1;
}

/* The first i with t[i] == x (argument 2), or 0. */
static TKI_NOINLINE int findindex(tk_State *L, tki_Table *t)
{
    int i;
    tkL_checkany(L, 2);
    for (i = 1;; i++) {
        tk_Value v = *tki_tgetnum(t, i);
        if (tki_isnil(&v))
            return 0;
        if (tki_equal(L, ARG(L, 2), &v))
            return i;
    }
}

static int t_firstindex(tk_State *L)
{
    int i = findindex(L, checktab(L, 1));
    if (i)
        tk_pushnumber(L, i);
    else
        tk_pushnil(L);
    return 1;
}

static int t_contains(tk_State *L)
{
    tk_pushboolean(L, findindex(L, checktab(L, 1)) != 0);
    return 1;
}

static int t_removeall(tk_State *L)
{
    tki_Table *t = checktab(L, 1);
    notreadonly(L, t);
    tki_cleartable(t);
    return 0;
}

static int t_isempty(tk_State *L)
{
    checktab(L, 1);
    tk_settop(L, 1);
    tk_pushnil(L);
    tk_pushboolean(L, !tk_next(L, 1));
    return 1;
}

static int t_count(tk_State *L)
{
    tki_Table *t = checktab(L, 1);
    uint32_t i, n = 0, cap = tki_nodecap(t);
    for (i = 0; i < t->asize; i++)
        n += !tki_isnil(&t->array[i]);
    for (i = 0; i < cap; i++)
        n += !tki_isnil(&t->nodes[i].val);
    tk_pushnumber(L, n);
    return 1;
}

static int protectedmt(tk_State *L)
{
    int r = 0;
    if (tk_getmetatable(L, 1)) {
        tk_pushstring(L, "__metatable");
        r = tk_rawget(L, -2) != TK_TNIL;
        tk_pop(L, 2);
    }
    return r;
}

static int t_copy(tk_State *L)
{
    tki_Table *t = checktab(L, 1), *c;
    tkL_argcheck(L, !protectedmt(L), 1, "table has a protected metatable");
    tki_gccheck(L);
    c = tki_clonetable(L, t);
    c->meta = t->meta;
    if (t->meta)
        tki_barrierobj(L->g, &c->h, &t->meta->h);
    c->flags = t->flags & TKI_TF_ABSENT;
    if (tki_isstruct(t)) {
        c->h.gcbits |= TKI_TYPEDOBJ;
        c->flags |= TKI_TF_STRUCT;
    }
    tki_ownstructs(L, c);
    pushtab(L, c);
    return 1;
}

/* Private primitives for the embedded algorithms. They work without Base,
   bypass user iteration/index hooks and never cross a yielding callback. */
static int t_validate(tk_State *L)
{
    tki_Table *t = checktab(L, 1);
    if (tk_toboolean(L, 2)) notreadonly(L, t);
    return 0;
}
static int t_lookup(tk_State *L)
{
    int type;
    tkL_checktype(L, 1, TK_TTABLE);
    tk_settop(L, 2);
    type = tk_rawget(L, 1);
    if (tki_valisstruct(L->top - 1))
        tki_settab(L->top - 1, tki_copystruct(L, tki_tabv(L->top - 1)));
    tk_pushboolean(L, type != TK_TNIL);
    return 2;
}
static int t_rawnext(tk_State *L)
{
    tkL_checktype(L, 1, TK_TTABLE);
    tk_settop(L, 2);
    if (!tk_next(L, 1))
        return 0;
    if (tki_valisstruct(L->top - 1))
        tki_settab(L->top - 1, tki_copystruct(L, tki_tabv(L->top - 1)));
    return 2;
}
static int t_entries(tk_State *L)
{
    tkL_checktype(L, 1, TK_TTABLE);
    tk_pushcfunction(L, t_rawnext, "next");
    tk_pushvalue(L, 1); tk_pushnil(L);
    return 3;
}
static int t_store(tk_State *L)
{
    tkL_checktype(L, 1, TK_TTABLE);
    tk_settop(L, 3); tk_rawset(L, 1);
    return 0;
}


static const tkL_Reg tablemethods[] = {
    {"append", t_append},
    {"appendContents", t_appendcontents},
    {"contains", t_contains},
    {"copy", t_copy},
    {"count", t_count},
    {"dropFirst", t_dropfirst},
    {"dropLast", t_droplast},
    {"firstIndex", t_firstindex},
    {"insert", t_insert},
    {"isEmpty", t_isempty},
    {"joined", t_joined},
    {"remove", t_remove},
    {"removeAll", t_removeall},
    {"removeFirst", t_removefirst},
    {"removeLast", t_removelast},
    {"sort", t_sort},
    {"sorted", t_sorted},
    {"unpack", t_unpack},
    {NULL, NULL}
};

int tk_opentable(tk_State *L)
{
    static const tkL_Reg primitives[] = {
        {"validate", t_validate}, {"lookup", t_lookup}, {"entries", t_entries},
        {"count", t_count}, {"store", t_store}, {NULL, NULL}
    };
    tk_createtable(L, 0, 44);
    tkL_register(L, NULL, tablemethods);
    tk_createtable(L, 0, 5);
    tkL_register(L, NULL, primitives);
    tki_std_table_run(L);
    tk_pop(L, 1);
    tk_settablemethods(L);
    tk_pushcfunction(L, t_array, "Array");
    tk_setglobal(L, "Array");
    return 0;
}

#endif
