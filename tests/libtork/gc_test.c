/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** docs/internals/gc.md: a random object graph with cycles is collected; exactly the
** objects reachable from the roots survive, intact. docs/internals/gc.md: the same
** graph built while the collector runs in small steps, through the runtime's
** store paths, so a store that skips a barrier frees a reachable object.
** Then weak tables in every mode: strings are never
** cleared, values of weak-key tables are strong, and mode "s" shrinks the
** hash part.
*/
#include "util.h"
#include "tk_gc.h"
#include "tk_mem.h"
#include "tk_string.h"
#include "tk_table.h"
#include "tk_vm.h"

#define GCAT 7
#define NOBJ 3000
#define MAXEDGE 4
#define NFIELD 8

typedef struct Edge {
    int kind; /* 0 array slot, 1 string field, 2 key, 3 metatable, 4 userdata with metatable */
    int to;
    int slot;
} Edge;

static tki_Table *obj[NOBJ];
static tki_Udata *uds[NOBJ][MAXEDGE];
static Edge edges[NOBJ][MAXEDGE];
static int nedges[NOBJ];
static int reach[NOBJ];
static tki_String *field[NFIELD];

static size_t slotbytes(size_t size)
{
    return size <= TKI_MAXSMALL ? tki_classsize[tki_classof[(size + 7) >> 3]] : size;
}

static size_t tablebytes(const tki_Table *t)
{
    size_t n = slotbytes(sizeof(tki_Table)) + tki_blockbytes(t->array, t->asize * sizeof(tk_Value));
    if (!tki_isdummy(t))
        n += tki_blockbytes((const char *)t->nodes - TKI_NODEPREFIX(t->lgcap),
                            TKI_NODEPREFIX(t->lgcap) + ((size_t)sizeof(tki_Node) << t->lgcap));
    return n;
}

static void mark(int i)
{
    int e;
    if (reach[i])
        return;
    reach[i] = 1;
    for (e = 0; e < nedges[i]; e++)
        mark(edges[i][e].to);
}

static int hasedge(tk_State *L, int i, const Edge *e)
{
    tki_Table *t = obj[i], *to = obj[e->to];
    const tk_Value *v;
    tk_Value k;
    (void)L;
    switch (e->kind) {
    case 0:
        v = tki_tgetnum(t, e->slot + 1);
        return v->tag == TKI_TTABLE && v->u.obj == &to->h;
    case 1:
        v = tki_tgetstr(t, field[e->slot]);
        return v->tag == TKI_TTABLE && v->u.obj == &to->h;
    case 2:
        tki_settab(&k, to);
        return tki_tget(t, &k)->tag == TKI_TBOOLEAN;
    case 3:
        return t->meta == to;
    default:
        v = tki_tgetnum(t, 100 + e->slot);
        return v->tag == TKI_TUSERDATA && ((tki_Udata *)v->u.obj)->meta == to;
    }
}

static tki_Table *weaktable(tk_State *L, const char *mode)
{
    tki_Global *g = L->g;
    tki_Table *t = tki_newtable(L, 0, 0), *mt = tki_newtable(L, 0, 0);
    tki_setstr(tki_tsetstr(L, mt, g->tmname[TKI_TM_MODE]), tki_newstr(L, mode));
    t->meta = mt;
    tki_settab(tki_tsetstr(L, REGISTRY(L), tki_newstr(L, mode)), t);
    return t;
}

static int count(const tki_Table *t)
{
    tk_Value k, v;
    int n = 0;
    tki_setnil(&k);
    while (tki_next(t, &k, &v) == 1)
        n++;
    return n;
}

static void weak(tk_State *L)
{
    tki_Table *keep = tki_newtable(L, 0, 0);
    tki_Table *wk = weaktable(L, "k"), *wv = weaktable(L, "v"), *wkv = weaktable(L, "kv");
    tki_Table *ws = weaktable(L, "vs");
    tki_Table *alive = tki_newtable(L, 0, 0), *cyc;
    tki_String *str = tki_newstr(L, "a string");
    tk_Value k, v;
    uint32_t i, before;
    char buf[32];
    tki_settab(tki_tsetstr(L, REGISTRY(L), tki_newstr(L, "alive")), alive);
    (void)keep;

    /* Weak keys: an unreachable key drops its entry; a string key never
       does; a value is strong, even when it refers back to its key. */
    tki_settab(&k, tki_newtable(L, 0, 0));
    tki_setstr(tki_tset(L, wk, &k), str);
    tki_settab(&k, alive);
    tki_setnum(tki_tset(L, wk, &k), 1);
    tki_settab(tki_tsetstr(L, wk, str), tki_newtable(L, 0, 0));
    cyc = tki_newtable(L, 0, 0);
    tki_settab(&k, cyc);
    v = k;
    {
        tki_Table *back = tki_newtable(L, 0, 0);
        *tki_tsetnum(L, back, 1) = v;
        tki_settab(tki_tset(L, wk, &k), back);
    }

    /* Weak values: unreachable tables go; strings, numbers and reachable
       tables stay. Array slots are cleared too. */
    tki_settab(tki_tsetnum(L, wv, 1), tki_newtable(L, 0, 0));
    tki_setstr(tki_tsetnum(L, wv, 2), str);
    tki_settab(tki_tsetnum(L, wv, 3), alive);
    tki_settab(tki_tsetstr(L, wv, str), tki_newtable(L, 0, 0));
    tki_setnum(tki_tsetstr(L, wv, tki_newstr(L, "n")), 5);

    /* Weak keys and values. */
    tki_settab(&k, tki_newtable(L, 0, 0));
    tki_settab(tki_tset(L, wkv, &k), alive);
    tki_settab(&k, alive);
    tki_settab(tki_tset(L, wkv, &k), tki_newtable(L, 0, 0));
    tki_settab(&k, alive);
    tki_settab(tki_tsetstr(L, wkv, str), alive);

    /* Mode "s": a mostly cleared table shrinks. */
    for (i = 0; i < 1000; i++) {
        snprintf(buf, sizeof buf, "w%u", i);
        if (i < 10)
            tki_settab(tki_tsetstr(L, ws, tki_newstr(L, buf)), alive);
        else
            tki_settab(tki_tsetstr(L, ws, tki_newstr(L, buf)), tki_newtable(L, 0, 0));
    }
    before = tki_nodecap(ws);

    tki_fullgc(L);

    CHECK(count(wk) == 3);
    tki_settab(&k, alive);
    CHECK(tki_tget(wk, &k)->u.num == 1);
    CHECK(tki_tgetstr(wk, str)->tag == TKI_TTABLE);
    tki_settab(&k, cyc);
    CHECK(tki_tget(wk, &k)->tag == TKI_TTABLE);

    CHECK(count(wv) == 3);
    CHECK(tki_isnil(tki_tgetnum(wv, 1)));
    CHECK(tki_tgetnum(wv, 2)->u.obj == &str->h);
    CHECK(tki_tgetnum(wv, 3)->u.obj == &alive->h);
    CHECK(tki_isnil(tki_tgetstr(wv, str)));

    CHECK(count(wkv) == 1);
    CHECK(tki_tgetstr(wkv, str)->u.obj == &alive->h);

    CHECK(count(ws) == 10);
    CHECK(tki_nodecap(ws) < before / 4);
    for (i = 0; i < 10; i++) {
        snprintf(buf, sizeof buf, "w%u", i);
        CHECK(tki_tgetstr(ws, tki_newstr(L, buf))->u.obj == &alive->h);
    }

    /* Collected entries leave dead keys that later inserts and traversals
       step over safely. */
    for (i = 0; i < 100; i++) {
        tki_settab(&k, tki_newtable(L, 0, 0));
        tki_setnum(tki_tset(L, wk, &k), i);
    }
    tki_fullgc(L);
    CHECK(count(wk) == 3);
}

/* ---- Incremental (docs/internals/gc.md). ---- */

static int attached[NOBJ], hubbed[NOBJ], rooted[NOBJ];

static void store(tk_State *L, tki_Table *t, const tk_Value *k, const tk_Value *v)
{
    tki_rawset(L, t, k, v);
}

/* Sets the metatable of the value through the API, as a host does. */
static void setmeta(tk_State *L, const tk_Value *v, tki_Table *mt)
{
    L->top[0] = *v;
    tki_settab(L->top + 1, mt);
    L->top += 2;
    tk_setmetatable(L, -2);
    L->top--;
}

/* Adds an edge from to to with the runtime's own stores. */
static void addedge(tk_State *L, int from, int to)
{
    int e = nedges[from]++;
    Edge *ed = &edges[from][e];
    tki_Table *t = obj[from];
    tk_Value k, v;
    ed->kind = (int)rndbelow(5);
    ed->to = to;
    ed->slot = e;
    tki_settab(&v, obj[to]);
    if (ed->kind == 3 && t->meta != NULL)
        ed->kind = 0;
    switch (ed->kind) {
    case 0:
        tki_setnum(&k, e + 1);
        store(L, t, &k, &v);
        break;
    case 1:
        tki_setstr(&k, field[e]);
        store(L, t, &k, &v);
        break;
    case 2:
        k = v;
        tki_setbool(&v, 1);
        store(L, t, &k, &v);
        break;
    case 3:
        tki_settab(&k, t);
        setmeta(L, &k, obj[to]);
        break;
    default:
        uds[from][e] = tki_newudata(L, rndbelow(64), 0);
        tki_setobj(&k, uds[from][e], TKI_TUSERDATA);
        setmeta(L, &k, obj[to]);
        v = k;
        tki_setnum(&k, 100 + e);
        store(L, t, &k, &v);
        break;
    }
}

static int pickattached(int below)
{
    int j;
    do
        j = (int)rndbelow(below);
    while (!attached[j]);
    return j;
}

/* Each object is attached when made: to the roots or to an attached object
   that may already be black. A quarter stay unattached, as garbage. Half of
   the attached ones are also keys of a hub table that grows past the size
   traversed piece by piece, so insertions move its nodes behind the
   traversal. */
static void incremental(tk_State *L)
{
    tki_Table *roots = tki_newtable(L, 0, 0), *hub = tki_newtable(L, 0, 0);
    tk_Value k, v;
    size_t expected = 0;
    int i, e, nhub = 0;
    tki_settab(&v, roots);
    tki_setstr(&k, tki_newstr(L, "roots"));
    store(L, REGISTRY(L), &k, &v);
    tki_settab(&v, hub);
    tki_setstr(&k, tki_newstr(L, "hub"));
    store(L, REGISTRY(L), &k, &v);
    tk_setmemcat(L, GCAT);
    for (i = 0; i < NOBJ; i++) {
        obj[i] = tki_newtable(L, 0, 0);
        nedges[i] = 0;
        hubbed[i] = rooted[i] = 0;
        attached[i] = i < 20 || rndbelow(4) != 0;
        if (attached[i]) {
            int j = i < 20 ? 0 : pickattached(i);
            if (i >= 20 && nedges[j] < MAXEDGE) {
                addedge(L, j, i);
            } else {
                tki_setnum(&k, i);
                tki_settab(&v, obj[i]);
                store(L, roots, &k, &v);
                rooted[i] = 1;
            }
        }
        if (attached[i] && rndbelow(2)) {
            tki_settab(&k, obj[i]);
            tki_setbool(&v, 1);
            store(L, hub, &k, &v);
            hubbed[i] = 1;
            nhub++;
        }
        if (attached[i]) {
            int from = pickattached(i + 1);
            if (nedges[from] < MAXEDGE)
                addedge(L, from, pickattached(i + 1));
        }
        tki_gcstepn(L, 256);
    }
    tk_setmemcat(L, 0);

    memset(reach, 0, sizeof reach);
    for (i = 0; i < NOBJ; i++)
        if (rooted[i] || hubbed[i])
            mark(i);
    /* The cycle in progress ends by steps (a full collection would abandon
       its marking); the full one then frees the garbage it left. */
    while (!tki_gcstepn(L, 4096))
        ;
    tki_fullgc(L);
    for (i = 0; i < NOBJ; i++) {
        if (!reach[i])
            continue;
        expected += tablebytes(obj[i]);
        for (e = 0; e < nedges[i]; e++) {
            CHECK(hasedge(L, i, &edges[i][e]));
            if (edges[i][e].kind == 4)
                expected += slotbytes(tki_udsize(tki_udlen(uds[i][e])));
        }
        if (hubbed[i]) {
            tki_settab(&k, obj[i]);
            CHECK(tki_tget(hub, &k)->tag == TKI_TBOOLEAN);
        }
    }
    CHECK(count(hub) == nhub && tki_nodecap(hub) > 1024);
    CHECK(tk_totalbytes(L, GCAT) == expected);
}

/* Keys inserted into a large table while its traversal is past most of the
   hash part: an insertion that moves an unvisited node into the visited
   part must mark it. */
#define NKEYS 3500
#define NMORE 500
static tki_Table *keys[NKEYS + NMORE];

static void movedkeys(tk_State *L)
{
    tki_Global *g = L->g;
    tki_Table *big = tki_newtable(L, 0, 4096);
    tk_Value k, v;
    int i, steps = 0;
    tki_settab(&v, big);
    tki_setstr(&k, tki_newstr(L, "big"));
    store(L, REGISTRY(L), &k, &v);
    tki_setbool(&v, 1);
    for (i = 0; i < NKEYS; i++) {
        keys[i] = tki_newtable(L, 0, 0);
        tki_settab(&k, keys[i]);
        store(L, big, &k, &v);
    }
    while (!(g->gcpartial == &big->h && g->gcpartialpos >= 3 * 1024)) {
        tki_gcstepn(L, 1);
        CHECK(++steps < 1000000);
    }
    for (; i < NKEYS + NMORE; i++) {
        keys[i] = tki_newtable(L, 0, 0);
        tki_settab(&k, keys[i]);
        store(L, big, &k, &v);
    }
    CHECK(tki_nodecap(big) == 4096);
    /* Finish this cycle by steps: a full collection would abandon it. */
    while (!tki_gcstepn(L, 4096))
        ;
    for (i = 0; i < NKEYS + NMORE; i++) {
        CHECK(keys[i]->h.kind == TKI_TTABLE);
        tki_settab(&k, keys[i]);
        CHECK(tki_tget(big, &k)->tag == TKI_TBOOLEAN);
    }
}

/* An old string the major sweep has already kept, interned again before
   the sweep ends (as tk_getfield does with its key): it must stay old, or
   the next minor cycle frees it while the old registry still holds it. */
static void sweptlookup(tk_State *L)
{
    tki_Global *g = L->g;
    tki_String *key = tki_newstr(L, "swept-key");
    tk_Value k, v;
    int steps = 0;
    tki_setstr(&k, key);
    tki_setbool(&v, 1);
    store(L, REGISTRY(L), &k, &v);
    tki_fullgc(L);
    CHECK(tki_isold(&key->h));
    /* A major cycle by steps, until its sweep has passed the key. */
    g->gcminor = 0;
    while (!(g->gcstate == TKI_GCSWEEP && !g->gcminor && !tki_isblack(&key->h))) {
        CHECK(!tki_gcstepn(L, 1) && ++steps < 1000000);
    }
    CHECK(tki_newstr(L, "swept-key") == key && tki_isold(&key->h));
    while (!tki_gcstepn(L, 4096))
        ;
    /* A minor cycle, which never frees an old object. */
    g->gcminor = 1;
    tki_gcstepn(L, 1);
    while (!tki_gcstepn(L, 4096))
        ;
    CHECK(tki_newstr(L, "swept-key") == key);
    CHECK(tki_tget(REGISTRY(L), &k)->tag == TKI_TBOOLEAN);
}

/* A table made during a major sweep and stored into an old one is grayed
   by the barrier and carried, gray, into the next cycle (as tk_openlibs's
   functions are when a cycle sweeps meanwhile). Made old (tenure), on a
   full page with no young objects, it is traversed by the next minor
   cycle, whose sweep skips its page. It must not stay black there: the
   next major cycle would never traverse it and would free the old child
   only it holds. */
static void minorblack(tk_State *L)
{
    tki_Global *g = L->g;
    tki_Table *anchor, *t, *child;
    tk_Value k, v;
    int i, steps = 0;
    anchor = tki_newtable(L, 0, 0);
    tki_settab(tki_tsetstr(L, REGISTRY(L), tki_newstr(L, "minorblack")), anchor);
    tki_fullgc(L);
    CHECK(tki_isold(&anchor->h));
    g->gcminor = 0;
    tki_gcstepn(L, 1);
    while (g->gcstate != TKI_GCSWEEP)
        CHECK(!tki_gcstepn(L, 1) && ++steps < 1000000);
    /* In the sweep: t, its child, and tables enough after them to fill
       t's page. */
    t = tki_newtable(L, 0, 0);
    child = tki_newtable(L, 0, 0);
    tki_setnum(&k, 1);
    tki_setnum(&v, 42);
    store(L, child, &k, &v);
    tki_settab(&v, child);
    store(L, t, &k, &v);
    tki_settab(&v, t);
    store(L, anchor, &k, &v);
    for (i = 2; i <= 400; i++) {
        tki_setnum(&k, i);
        tki_settab(&v, tki_newtable(L, 0, 0));
        store(L, anchor, &k, &v);
    }
    CHECK(g->gcstate == TKI_GCSWEEP);
    while (!tki_gcstepn(L, 4096))
        ;
    tki_gctenure(L);
    CHECK(tki_isold(&t->h) && tki_isold(&child->h));
    /* A whole minor cycle, then a whole major one. */
    g->gcminor = 1;
    tki_gcstepn(L, 1);
    while (!tki_gcstepn(L, 4096))
        ;
    g->gcminor = 0;
    tki_gcstepn(L, 1);
    while (!tki_gcstepn(L, 4096))
        ;
    CHECK(child->h.kind == TKI_TTABLE && tki_tgetnum(child, 1)->u.num == 42);
}

int main(void)
{
    Heap h = {0, 0};
    tk_State *L = tk_newstate(test_alloc, &h, NULL);
    tki_Table *roots;
    size_t expected;
    int i, e, round;
    char buf[16];
    CHECK(L != NULL);
    for (i = 0; i < NFIELD; i++) {
        snprintf(buf, sizeof buf, "f%d", i);
        field[i] = tki_newstr(L, buf);
        tki_fix(&field[i]->h);
    }

    for (round = 0; round < 5; round++) {
        roots = tki_newtable(L, 0, 0);
        tki_settab(tki_tsetstr(L, REGISTRY(L), tki_newstr(L, "roots")), roots);
        tk_setmemcat(L, GCAT);
        for (i = 0; i < NOBJ; i++)
            obj[i] = tki_newtable(L, 0, 0);
        for (i = 0; i < NOBJ; i++) {
            nedges[i] = (int)rndbelow(MAXEDGE + 1);
            for (e = 0; e < nedges[i]; e++) {
                Edge *ed = &edges[i][e];
                tk_Value k;
                ed->kind = (int)rndbelow(5);
                ed->to = (int)rndbelow(NOBJ);
                ed->slot = e;
                switch (ed->kind) {
                case 0:
                    tki_settab(tki_tsetnum(L, obj[i], e + 1), obj[ed->to]);
                    break;
                case 1:
                    tki_settab(tki_tsetstr(L, obj[i], field[e]), obj[ed->to]);
                    break;
                case 2:
                    tki_settab(&k, obj[ed->to]);
                    tki_setbool(tki_tset(L, obj[i], &k), 1);
                    break;
                case 3:
                    if (obj[i]->meta) {
                        ed->kind = 0;
                        tki_settab(tki_tsetnum(L, obj[i], e + 1), obj[ed->to]);
                    } else {
                        obj[i]->meta = obj[ed->to];
                    }
                    break;
                default:
                    uds[i][e] = tki_newudata(L, rndbelow(64), 0);
                    uds[i][e]->meta = obj[ed->to];
                    tki_setobj(tki_tsetnum(L, obj[i], 100 + e), uds[i][e], TKI_TUSERDATA);
                    break;
                }
            }
        }
        tk_setmemcat(L, 0);
        memset(reach, 0, sizeof reach);
        for (i = 0; i < 20; i++) {
            int r = (int)rndbelow(NOBJ);
            tki_settab(tki_tsetnum(L, roots, i + 1), obj[r]);
            mark(r);
        }

        tki_fullgc(L);
        tki_fullgc(L);

        expected = 0;
        for (i = 0; i < NOBJ; i++) {
            if (!reach[i])
                continue;
            expected += tablebytes(obj[i]);
            for (e = 0; e < nedges[i]; e++) {
                CHECK(hasedge(L, i, &edges[i][e]));
                if (edges[i][e].kind == 4)
                    expected += slotbytes(tki_udsize(tki_udlen(uds[i][e])));
            }
        }
        CHECK(tk_totalbytes(L, GCAT) == expected);
    }

    incremental(L);
    movedkeys(L);
    sweptlookup(L);
    minorblack(L);
    weak(L);
    tk_close(L);
    CHECK(h.live == 0 && h.blocks == 0);
    return 0;
}
