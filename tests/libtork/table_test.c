/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** docs/internals/tables.md: random operations on tables, mirrored on a simple reference
** model and compared after every step: lookups, `next` traversal (also while
** deleting), the border property of `#t`, integer-versus-number keys, -0
** aliases, and dead keys whose objects the collector has freed.
*/
#include "util.h"
#include "tk_gc.h"
#include "tk_string.h"
#include "tk_table.h"

#define NSTR 300
#define NTAB 16
#define MAXKEYS 1024
#define STEPS 300000

/* A distinct key, and an equal key with different bits (or the same). */
typedef struct PoolKey {
    tk_Value key, alias;
} PoolKey;

static PoolKey pool[MAXKEYS];
static int npool;

/* Model: whether key i is present, and its value's version. */
static int present[MAXKEYS];
static uint32_t version[MAXKEYS];
static int seen[MAXKEYS];

static void addkey(const tk_Value *k, const tk_Value *alias)
{
    CHECK(npool < MAXKEYS);
    pool[npool].key = *k;
    pool[npool].alias = alias ? *alias : *k;
    npool++;
}

static int rawequal(const tk_Value *a, const tk_Value *b)
{
    if (a->tag != b->tag)
        return 0;
    switch (a->tag) {
    case TKI_TNUMBER:
        return a->u.num == b->u.num;
    case TKI_TINTEGER:
        return a->u.i64 == b->u.i64;
    case TKI_TBOOLEAN:
        return a->u.b == b->u.b;
    case TKI_TVECTOR:
        return a->u.vec[0] == b->u.vec[0] && a->u.vec[1] == b->u.vec[1] && a->x.vz == b->x.vz;
    case TKI_TLIGHTUD:
        return a->u.ptr == b->u.ptr && a->x.ltag == b->x.ltag;
    default:
        return a->u.obj == b->u.obj;
    }
}

static void buildpool(tk_State *L, tki_Table *anchor)
{
    tk_Value k, a;
    char buf[32];
    int i;
    static int lud[2];
    for (i = 0; i < 200; i++) { /* array range, and beyond it */
        tki_setnum(&k, i);
        addkey(&k, NULL);
    }
    tki_setnum(&k, 0.0);
    tki_setnum(&a, -0.0);
    pool[0].alias = a;
    {
        static const double odd[] = {-1, -2.5, 0.5, 2.5, 1e10, 4294967296.0, 2147483648.0, 1e300, -1e-300};
        for (i = 0; i < (int)(sizeof odd / sizeof odd[0]); i++) {
            tki_setnum(&k, odd[i]);
            addkey(&k, NULL);
        }
    }
    for (i = -5; i < 40; i++) { /* integers: distinct from the numbers 0, 1, ... */
        tki_setint(&k, i);
        addkey(&k, NULL);
    }
    for (i = 0; i < NSTR; i++) {
        snprintf(buf, sizeof buf, "key%d", i);
        tki_setstr(&k, tki_newstr(L, buf));
        tki_setobj(tki_tsetnum(L, anchor, (double)i), k.u.obj, TKI_TSTRING);
        addkey(&k, NULL);
    }
    tki_setbool(&k, 0);
    addkey(&k, NULL);
    tki_setbool(&k, 1);
    addkey(&k, NULL);
    for (i = 0; i < 4; i++) { /* same pointer with another tag is another key */
        tki_setlud(&k, &lud[i & 1], (uint32_t)(i >> 1));
        addkey(&k, NULL);
    }
    tki_setvec(&k, 0, 0, 0);
    tki_setvec(&a, -0.0f, 0, -0.0f);
    addkey(&k, &a);
    tki_setvec(&k, 1, 2, 3);
    addkey(&k, NULL);
    for (i = 0; i < NTAB; i++) {
        tki_settab(&k, tki_newtable(L, 0, 0));
        *tki_tsetnum(L, anchor, (double)(NSTR + i)) = k;
        addkey(&k, NULL);
    }
}

static int pick(void)
{
    /* Bias towards the array range so the array part fills and appends. */
    return rndbelow(3) == 0 ? (int)rndbelow(64) : (int)rndbelow(npool);
}

static const tk_Value *keyof(int i)
{
    return rndbelow(2) ? &pool[i].key : &pool[i].alias;
}

static void modelset(tk_State *L, tki_Table *t, int i, int on)
{
    tk_Value *slot = tki_tset(L, t, keyof(i));
    if (on) {
        version[i]++;
        tki_setnum(slot, (double)i * 65536 + version[i]);
    } else {
        tki_setnil(slot);
    }
    present[i] = on;
}

/* The value of key i encodes i, so a traversal maps entries to the model. */
static void checkentry(const tk_Value *k, const tk_Value *v)
{
    int i;
    CHECK(v->tag == TKI_TNUMBER);
    i = (int)(v->u.num / 65536);
    CHECK(i >= 0 && i < npool && present[i]);
    CHECK(v->u.num == (double)i * 65536 + version[i]);
    CHECK(rawequal(k, &pool[i].key));
    CHECK(!seen[i]);
    seen[i] = 1;
}

static void verify(tki_Table *t)
{
    tk_Value k, v;
    size_t n;
    int i, r, count = 0, expected = 0;
    for (i = 0; i < npool; i++) {
        const tk_Value *got = tki_tget(t, keyof(i));
        if (present[i]) {
            CHECK(got->tag == TKI_TNUMBER && got->u.num == (double)i * 65536 + version[i]);
            expected++;
        } else {
            CHECK(tki_isnil(got));
        }
    }
    memset(seen, 0, sizeof seen);
    tki_setnil(&k);
    while ((r = tki_next(t, &k, &v)) == 1) {
        checkentry(&k, &v);
        count++;
    }
    CHECK(r == 0 && count == expected);
    n = tki_len(t);
    CHECK(n == 0 || !tki_isnil(tki_tgetnum(t, (double)n)));
    CHECK(tki_isnil(tki_tgetnum(t, (double)n + 1)));
}

/* Deleting entries while traversing: every entry present at the start and
   not deleted before it is reached is visited once. */
static void traversedeleting(tk_State *L, tki_Table *t)
{
    tk_Value k, v;
    int r, i, start[MAXKEYS];
    memcpy(start, present, sizeof start);
    memset(seen, 0, sizeof seen);
    tki_setnil(&k);
    while ((r = tki_next(t, &k, &v)) == 1) {
        checkentry(&k, &v);
        if (rndbelow(2)) {
            i = (int)(v.u.num / 65536);
            *tki_tset(L, t, &k) = tki_nilvalue;
            present[i] = 0;
        }
    }
    CHECK(r == 0);
    for (i = 0; i < npool; i++)
        CHECK(seen[i] == start[i]);
}

/* A key object that dies while its entry is a dead key: the collector must
   never touch it again (AddressSanitizer catches it if it does). */
static void deadkey(tk_State *L, tki_Table *t)
{
    tk_Value k;
    tki_settab(&k, tki_newtable(L, 0, 0));
    tki_setnum(tki_tset(L, t, &k), 1);
    tki_setnil(tki_tset(L, t, &k));
}

static void metamethods(tk_State *L)
{
    tki_Global *g = L->g;
    tki_Table *mt = tki_newtable(L, 0, 0);
    tki_settab(tki_tsetstr(L, REGISTRY(L), tki_newstr(L, "mt")), mt);
    CHECK(tki_fasttm(g, mt, TKI_TM_INDEX) == NULL);
    CHECK(mt->flags & (1u << (TKI_TM_INDEX + 2)));
    CHECK(tki_fasttm(g, mt, TKI_TM_INDEX) == NULL);
    tki_setnum(tki_tsetstr(L, mt, g->tmname[TKI_TM_INDEX]), 42);
    CHECK((mt->flags & TKI_TF_ABSENT) == 0);
    CHECK(tki_fasttm(g, mt, TKI_TM_INDEX)->u.num == 42);
    CHECK(tki_fasttm(g, mt, TKI_TM_CALL) == NULL);
}

/* A hash part past 2^TKI_SMALLLG nodes keeps its free cursor in a prefix of
   the node array (docs/internals/tables.md): grow into it, delete and grow again. */
static void largehash(tk_State *L, tki_Table *anchor)
{
    tki_Table *t = tki_newtable(L, 0, 0);
    int64_t i, n = 40000;
    tki_settab(tki_tsetstr(L, anchor, tki_newstr(L, "large")), t);
    for (i = 0; i < n; i++)
        tki_setnum(tki_tsetint(L, t, i), (double)i);
    CHECK(t->lgcap > TKI_SMALLLG);
    for (i = 0; i < n; i += 2)
        tki_setnil((tk_Value *)tki_tgetint(t, i));
    for (i = n; i < 2 * n; i++)
        tki_setnum(tki_tsetint(L, t, i), (double)i);
    for (i = 0; i < 2 * n; i++) {
        const tk_Value *v = tki_tgetint(t, i);
        CHECK(i < n && i % 2 == 0 ? tki_isnil(v) : (v->tag == TKI_TNUMBER && v->u.num == (double)i));
    }
}

int main(void)
{
    Heap h = {0, 0};
    tk_State *L = tk_newstate(test_alloc, &h, NULL);
    tki_Table *anchor, *t = NULL;
    int step;
    CHECK(L != NULL);
    anchor = tki_newtable(L, 0, 0);
    tki_settab(tki_tsetstr(L, REGISTRY(L), tki_newstr(L, "anchor")), anchor);
    buildpool(L, anchor);

    for (step = 0; step < STEPS; step++) {
        uint32_t op;
        if (step % 20000 == 0) {
            /* A fresh table, sometimes presized. */
            uint32_t na = rndbelow(2) ? 0 : rndbelow(40), nh = rndbelow(2) ? 0 : rndbelow(40);
            t = tki_newtable(L, na, nh);
            tki_settab(tki_tsetstr(L, REGISTRY(L), tki_newstr(L, "t")), t);
            memset(present, 0, sizeof present);
        }
        op = rndbelow(100);
        if (op < 60)
            modelset(L, t, pick(), 1);
        else if (op < 92)
            modelset(L, t, pick(), 0);
        else if (op < 97)
            deadkey(L, t);
        else if (op < 98)
            tki_fullgc(L);
        else if (op < 99)
            traversedeleting(L, t);
        else
            verify(t);
        if (step % 97 == 0)
            verify(t);
    }
    verify(t);

    metamethods(L);
    largehash(L, REGISTRY(L));
    tk_close(L);
    CHECK(h.live == 0 && h.blocks == 0);
    return 0;
}
