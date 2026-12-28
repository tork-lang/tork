/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Tables (docs/internals/tables.md): a 1-based array part and a hash part that chains
** colliding keys inside the node array (docs/internals/tables.md).
*/
#include "tk_table.h"
#include "tk_mem.h"
#include "tk_gc.h"
#include "tk_vm.h"

/* The shared nil and empty node are read on hot paths; a cache line of their
   own keeps that independent of unrelated data (docs/internals/tables.md). */
#if defined(__GNUC__)
#define TKI_LINE __attribute__((aligned(64)))
#else
#define TKI_LINE
#endif
const tk_Value tki_nilvalue TKI_LINE = {{0}, {0}, TKI_TNIL, {0, 0, 0}};

/* The node array of every table without a hash part. Never written: every
   insertion checks tki_isdummy first. */
const tki_Node tki_dummynode TKI_LINE = {{{0}, {0}, TKI_TNIL, {0, 0, 0}}, {{0}, {0}, TKI_TNIL}};

#define MAXLGCAP 26              /* the chain link has 26 bits (docs/internals/tables.md) */
/* 2^30 slots, or fewer where their bytes would not fit a size_t (wasm32). */
#define MAXASIZE ((uint32_t)(SIZE_MAX / sizeof(tk_Value) < (1u << 30) ? SIZE_MAX / sizeof(tk_Value) : (1u << 30)))
/* The free-node cursor: in the table's pad for hash parts up to 2^15
   nodes, else in an 8-byte prefix of the node array (docs/internals/tables.md). */
#define NODEPREFIX(lg) TKI_NODEPREFIX(lg)
#define NOFREE 0xFFFFFFFFu

static inline uint32_t getcursor(const tki_Table *t)
{
    if (t->lgcap > TKI_SMALLLG)
        return *(const uint32_t *)(const void *)((const char *)t->nodes - 8);
    return t->pad;
}

static inline void setcursor(tki_Table *t, uint32_t c)
{
    if (t->lgcap > TKI_SMALLLG)
        *(uint32_t *)(void *)((char *)t->nodes - 8) = c;
    else
        t->pad = (uint16_t)c;
}
#define nodemask(t) ((1u << (t)->lgcap) - 1)
#define setlink(n, i, j, mask) \
    ((n)->key.tl = ((n)->key.tl & TKI_KEYTAGMASK) | ((((j) - (i)) & (mask)) << TKI_KEYTAGBITS))

/* ---- Hashing (docs/internals/tables.md). ---- */

static inline uint32_t mix64(uint64_t x)
{
    x ^= x >> 32;
    x *= 0xD6E8FEB86659FD93ull;
    x ^= x >> 32;
    return (uint32_t)x;
}

static inline uint32_t hashnum(double d)
{
    uint64_t b;
    d += 0.0; /* -0 and 0 are the same key */
    memcpy(&b, &d, sizeof b);
    return mix64(b);
}

static inline uint32_t hashfloat(float f)
{
    uint32_t b;
    f += 0.0f;
    memcpy(&b, &f, sizeof b);
    return b;
}

static uint32_t hashvalue(const tk_Value *k)
{
    switch (k->tag) {
    case TKI_TSTRING:
        return tki_strv(k)->hash;
    case TKI_TNUMBER:
        return hashnum(k->u.num);
    case TKI_TINTEGER:
        return mix64((uint64_t)k->u.i64);
    case TKI_TBOOLEAN:
        return (uint32_t)k->u.b;
    case TKI_TVECTOR:
        return mix64(((uint64_t)hashfloat(k->u.vec[0]) << 32 | hashfloat(k->u.vec[1])) ^
                     ((uint64_t)hashfloat(k->x.vz) * 0x9E3779B97F4A7C15ull));
    case TKI_TLIGHTUD:
        return mix64((uint64_t)(uintptr_t)k->u.ptr ^ ((uint64_t)k->x.ltag << 48));
    default:
        return mix64((uint64_t)(uintptr_t)k->u.obj);
    }
}

static inline void keytoval(const tki_Key *k, tk_Value *v)
{
    v->u = k->u;
    v->x = k->x;
    v->tag = (uint8_t)(k->tl & TKI_KEYTAGMASK);
    v->pad[0] = v->pad[1] = v->pad[2] = 0;
}

static inline uint32_t keyhash(const tki_Key *k)
{
    tk_Value v;
    keytoval(k, &v);
    return hashvalue(&v);
}

static int keyequal(const tki_Key *k, const tk_Value *v)
{
    if (tki_keytag(k) != v->tag)
        return 0;
    switch (v->tag) {
    case TKI_TNIL:
        return 0;
    case TKI_TBOOLEAN:
        return k->u.b == v->u.b;
    case TKI_TNUMBER:
        return k->u.num == v->u.num;
    case TKI_TINTEGER:
        return k->u.i64 == v->u.i64;
    case TKI_TVECTOR:
        return k->u.vec[0] == v->u.vec[0] && k->u.vec[1] == v->u.vec[1] && k->x.vz == v->x.vz;
    case TKI_TLIGHTUD:
        return k->u.ptr == v->u.ptr && k->x.ltag == v->x.ltag;
    default:
        return k->u.obj == v->u.obj;
    }
}

/* ---- Lookup. ---- */

/* Continues a string lookup from node i, the key's main position. */
const tk_Value *tki_tgetstrchain(const tki_Table *t, const tki_String *k, uint32_t i)
{
    const tki_Node *nodes = t->nodes;
    uint32_t mask = nodemask(t);
    for (;;) {
        const tki_Node *n = &nodes[i];
        uint32_t l;
        if (n->key.u.obj == (const tki_Obj *)k && tki_keytag(&n->key) == TKI_TSTRING)
            return &n->val;
        l = tki_keylink(&n->key);
        if (l == 0)
            return &tki_nilvalue;
        i = (i + l) & mask;
    }
}

const tk_Value *tki_tgetint(const tki_Table *t, int64_t k)
{
    const tki_Node *nodes = t->nodes;
    uint32_t mask = nodemask(t);
    uint32_t i = mix64((uint64_t)k) & mask;
    for (;;) {
        const tki_Node *n = &nodes[i];
        uint32_t l;
        if (n->key.u.i64 == k && tki_keytag(&n->key) == TKI_TINTEGER)
            return &n->val;
        l = tki_keylink(&n->key);
        if (l == 0)
            return &tki_nilvalue;
        i = (i + l) & mask;
    }
}

/* A number key in the hash part only. */
static const tk_Value *nodegetnum(const tki_Table *t, double k)
{
    const tki_Node *nodes = t->nodes;
    uint32_t mask = nodemask(t);
    uint32_t i = hashnum(k) & mask;
    for (;;) {
        const tki_Node *n = &nodes[i];
        uint32_t l;
        if (n->key.u.num == k && tki_keytag(&n->key) == TKI_TNUMBER)
            return &n->val;
        l = tki_keylink(&n->key);
        if (l == 0)
            return &tki_nilvalue;
        i = (i + l) & mask;
    }
}

const tk_Value *tki_tgetnumslow(const tki_Table *t, double k)
{
    return nodegetnum(t, k);
}

static const tk_Value *getgeneric(const tki_Table *t, const tk_Value *k)
{
    const tki_Node *nodes = t->nodes;
    uint32_t mask = nodemask(t);
    uint32_t i = hashvalue(k) & mask;
    for (;;) {
        const tki_Node *n = &nodes[i];
        uint32_t l;
        if (keyequal(&n->key, k))
            return &n->val;
        l = tki_keylink(&n->key);
        if (l == 0)
            return &tki_nilvalue;
        i = (i + l) & mask;
    }
}

const tk_Value *tki_tget(const tki_Table *t, const tk_Value *k)
{
    switch (k->tag) {
    case TKI_TNIL:
        return &tki_nilvalue;
    case TKI_TSTRING:
        return tki_tgetstr(t, tki_strv(k));
    case TKI_TNUMBER:
        return tki_tgetnum(t, k->u.num);
    case TKI_TINTEGER:
        return tki_tgetint(t, k->u.i64);
    default:
        return getgeneric(t, k);
    }
}

/* ---- Node blocks. ---- */

static uint8_t ceillog2(uint32_t n)
{
    uint8_t lg = 0;
    while ((1u << lg) < n)
        lg++;
    return lg;
}

static tki_Node *allocnodes(tk_State *L, uint32_t n, int memcat, uint8_t *lg)
{
    char *blk;
    size_t size;
    uint32_t cap;
    if (n == 0) {
        *lg = 0;
        return (tki_Node *)&tki_dummynode;
    }
    if (n > (1u << MAXLGCAP))
        tki_throw(L, TK_ERRMEM);
    *lg = ceillog2(n);
    cap = 1u << *lg;
    size = NODEPREFIX(*lg) + (size_t)cap * sizeof(tki_Node);
    blk = (char *)tki_alloc(L, size, memcat);
    memset(blk, 0, size); /* nil keys with no links, nil values */
    return (tki_Node *)(void *)(blk + NODEPREFIX(*lg));
}

static void freenodes(tki_Global *g, tki_Node *nodes, uint8_t lg, int memcat)
{
    if (nodes != (tki_Node *)&tki_dummynode)
        tki_free(g, (char *)nodes - NODEPREFIX(lg), NODEPREFIX(lg) + ((size_t)sizeof(tki_Node) << lg), memcat);
}

/* A never-used node, found by moving the cursor down, or NOFREE. */
static uint32_t getfree(tki_Table *t)
{
    uint32_t c = getcursor(t);
    while (c > 0) {
        c--;
        if (tki_keytag(&t->nodes[c].key) == TKI_TNIL) {
            setcursor(t, c);
            return c;
        }
    }
    setcursor(t, 0);
    return NOFREE;
}

/* Inserts a key known to be absent into the hash part (Brent's variation,
   docs/internals/tables.md). Returns the value slot, or NULL when there is no free
   node. A node whose value is nil (never used, or a dead key) at the key's
   main position is reused in place, keeping its link. g is NULL while
   resizing. */
static tk_Value *hashinsert(tki_Global *g, tki_Table *t, const tk_Value *k, uint32_t h)
{
    tki_Node *nodes = t->nodes;
    uint32_t mask = nodemask(t);
    uint32_t mpi = h & mask;
    tki_Node *mp = &nodes[mpi];
    if (!tki_isnil(&mp->val)) {
        uint32_t fi = getfree(t), oi;
        tki_Node *f;
        if (fi == NOFREE)
            return NULL;
        f = &nodes[fi];
        oi = keyhash(&mp->key) & mask;
        if (oi != mpi) {
            /* The colliding key is away from its main position: move it to
               the free node and take its place. */
            uint32_t pi = oi, l;
            for (;;) {
                uint32_t nx = (pi + tki_keylink(&nodes[pi].key)) & mask;
                tki_assert(tki_keylink(&nodes[pi].key) != 0);
                if (nx == mpi)
                    break;
                pi = nx;
            }
            setlink(&nodes[pi], pi, fi, mask);
            *f = *mp;
            /* A black table may still be traversed piece by piece, and the
               node may have moved behind the traversal. */
            if (g != NULL && tki_isblack(&t->h)) {
                tk_Value kv;
                keytoval(&f->key, &kv);
                tki_barriert(g, t, &kv);
                tki_barriert(g, t, &f->val);
            }
            l = tki_keylink(&mp->key);
            f->key.tl &= TKI_KEYTAGMASK;
            if (l != 0)
                setlink(f, fi, (mpi + l) & mask, mask);
            mp->key.tl = TKI_TNIL;
            tki_setnil(&mp->val);
        } else {
            /* The colliding key is in its main position: link the free node
               right after it. */
            uint32_t l = tki_keylink(&mp->key);
            f->key.tl &= TKI_KEYTAGMASK;
            if (l != 0)
                setlink(f, fi, (mpi + l) & mask, mask);
            setlink(mp, mpi, fi, mask);
            mp = f;
        }
    }
    mp->key.u = k->u;
    mp->key.x = k->x;
    mp->key.tl = (mp->key.tl & ~TKI_KEYTAGMASK) | k->tag;
    tki_setnil(&mp->val);
    return &mp->val;
}

/* ---- Resizing. ---- */

void tki_resize(tk_State *L, tki_Table *t, uint32_t nasize, uint32_t nhash)
{
    tki_Global *g = L->g;
    int mc = t->h.memcat;
    uint32_t oasize = t->asize, ocap = tki_nodecap(t), i;
    tki_Node *onodes = t->nodes, *nn;
    uint8_t olg = t->lgcap, nlg;
    uint32_t ncursor;

    if (nasize > MAXASIZE)
        tki_throw(L, TK_ERRMEM);
    tki_gcresized(g, t);
    nn = allocnodes(L, nhash, mc, &nlg);
    ncursor = nn == (tki_Node *)&tki_dummynode ? 0 : 1u << nlg;

    if (nasize != oasize) {
        tk_Value *na;
        if (nasize < oasize) {
            /* Move the array tail into the new hash part first; it stays
               detached until the array has shrunk. */
            uint16_t opad = t->pad;
            t->nodes = nn;
            t->lgcap = nlg;
            setcursor(t, ncursor);
            for (i = nasize; i < oasize; i++) {
                if (!tki_isnil(&t->array[i])) {
                    tk_Value key, *v;
                    tki_setnum(&key, (double)i + 1);
                    v = hashinsert(NULL, t, &key, hashnum((double)i + 1));
                    tki_assert(v != NULL);
                    *v = t->array[i];
                }
            }
            ncursor = getcursor(t);
            t->nodes = onodes;
            t->lgcap = olg;
            t->pad = opad;
        }
        na = (tk_Value *)tki_tryrealloc(g, t->array, (size_t)oasize * sizeof(tk_Value),
                                        (size_t)nasize * sizeof(tk_Value), mc);
        if (na == NULL && nasize > 0) {
            freenodes(g, nn, nlg, mc);
            tki_throw(L, TK_ERRMEM);
        }
        for (i = oasize; i < nasize; i++)
            tki_setnil(&na[i]);
        t->array = na;
        t->asize = nasize;
        if (t->acount > nasize)
            t->acount = nasize;
    }

    t->nodes = nn;
    t->lgcap = nlg;
    setcursor(t, ncursor);
    for (i = 0; i < ocap; i++) {
        tki_Node *n = &onodes[i];
        if (!tki_isnil(&n->val)) {
            tk_Value key;
            uint32_t ai;
            keytoval(&n->key, &key);
            if (key.tag == TKI_TNUMBER && tki_arrayindex(key.u.num, nasize, &ai)) {
                t->array[ai] = n->val;
            } else {
                tk_Value *v = hashinsert(NULL, t, &key, hashvalue(&key));
                tki_assert(v != NULL);
                *v = n->val;
            }
        }
    }
    freenodes(g, onodes, olg, mc);
}

/* Counts of whole-number keys k by ceil(log2(k)), as array slots s = k - 1
   by ceil(log2(s + 1)): bucket b holds the keys that fit an array of 2^b but
   not of 2^(b - 1). */
#define NBUCKETS 32

static int arraycandidate(const tk_Value *k, uint32_t *idx)
{
    if (k->tag == TKI_TNUMBER) {
        double d = k->u.num;
        if (d >= 1 && d <= (double)MAXASIZE) {
            uint32_t u = (uint32_t)d;
            if ((double)u == d) {
                *idx = u - 1;
                return 1;
            }
        }
    }
    return 0;
}

static void countkey(uint32_t k, uint32_t *nums)
{
    nums[ceillog2(k + 1)]++;
}

/* The hash part is full: choose new sizes from the keys present plus `extra`,
   and resize. Inserting a key that cannot go to the array part only resizes
   the hash part, so a large array is not rescanned. */
static void rehash(tk_State *L, tki_Table *t, const tk_Value *extra)
{
    uint32_t nums[NBUCKETS + 1];
    uint32_t total = 0, cand = 0, i, ocap = tki_nodecap(t), idx;
    uint32_t nasize, na, a, twotoi;
    int b;

    if (!arraycandidate(extra, &idx)) {
        for (i = 0; i < ocap; i++)
            if (!tki_isnil(&t->nodes[i].val))
                total++;
        tki_resize(L, t, t->asize, total + 1);
        return;
    }

    memset(nums, 0, sizeof nums);
    for (i = 0; i < t->asize; i++) {
        if (!tki_isnil(&t->array[i])) {
            countkey(i, nums);
            cand++;
        }
    }
    total = cand;
    for (i = 0; i < ocap; i++) {
        tki_Node *n = &t->nodes[i];
        if (!tki_isnil(&n->val)) {
            tk_Value key;
            total++;
            keytoval(&n->key, &key);
            if (arraycandidate(&key, &idx)) {
                countkey(idx, nums);
                cand++;
            }
        }
    }
    arraycandidate(extra, &idx);
    countkey(idx, nums);
    cand++;
    total++;

    /* The largest power of two n such that more than n/2 of keys 1...n are
       used. */
    nasize = 0;
    na = 0;
    a = 0;
    for (b = 0, twotoi = 1; b <= NBUCKETS && twotoi / 2 < cand; b++, twotoi *= 2) {
        a += nums[b];
        if (a > twotoi / 2) {
            nasize = twotoi;
            na = a;
        }
    }
    tki_resize(L, t, nasize, total - na);
}

/* Appending at t[asize + 1] doubles the array part (docs/internals/tables.md). Keys of
   the new range that were in the hash part move into it. */
static void growarray(tk_State *L, tki_Table *t)
{
    uint32_t old = t->asize, n = old ? (old < MAXASIZE / 2 ? old * 2 : MAXASIZE) : 1, i;
    tk_Value *na = (tk_Value *)tki_realloc(L, t->array, (size_t)old * sizeof(tk_Value),
                                           (size_t)n * sizeof(tk_Value), t->h.memcat);
    for (i = old; i < n; i++)
        tki_setnil(&na[i]);
    t->array = na;
    t->asize = n;
    tki_gcresized(L->g, t);
    if (!tki_isdummy(t)) {
        for (i = old; i < n; i++) {
            tk_Value *v = (tk_Value *)nodegetnum(t, (double)i + 1);
            if (!tki_isnil(v)) {
                na[i] = *v;
                tki_setnil(v);
            }
        }
    }
}

/* A safe environment stops being safe when a new key would shadow a value
   its __index chain reaches, or when that chain is not plain tables
   (docs/internals/tables.md). */
static void safeenvkey(tki_Global *g, tki_Table *t, const tk_Value *k)
{
    tki_Table *h = t;
    int depth;
    for (depth = 0; depth < 100; depth++) {
        const tk_Value *idx;
        if (h->meta == NULL)
            return;
        idx = tki_tgetstr(h->meta, g->tmname[TKI_TM_INDEX]);
        if (tki_isnil(idx))
            return;
        if (idx->tag != TKI_TTABLE)
            break;
        h = tki_tabv(idx);
        if (!tki_isnil(tki_tget(h, k)))
            break;
    }
    t->flags &= (uint8_t)~TKI_TF_SAFEENV;
}

static tk_Value *newkey(tk_State *L, tki_Table *t, const tk_Value *k)
{
    if (tki_unlikely(tki_valisstruct(k)))
        tki_runerror(L, "a struct cannot be a table key");
    if (tki_unlikely(t->flags & TKI_TF_SAFEENV)) { /* the same bit as TKI_TF_STRUCT */
        if (t->h.gcbits & TKI_TYPEDOBJ) {
            if (k->tag == TKI_TSTRING)
                tki_runerror(L, "a struct cannot gain a property ('%s')", tki_strdata(tki_strv(k)));
            tki_runerror(L, "a struct cannot gain a property");
        }
        safeenvkey(L->g, t, k);
    }
    if (!tki_isdummy(t)) {
        tk_Value *v = hashinsert(L->g, t, k, hashvalue(k));
        if (v != NULL)
            return v;
    }
    rehash(L, t, k);
    return tki_tset(L, t, k);
}

/* ---- Setters. ---- */

tk_Value *tki_tsetnum(tk_State *L, tki_Table *t, double k)
{
    uint32_t i;
    const tk_Value *p;
    tk_Value key;
    t->flags &= (uint8_t)~TKI_TF_ABSENT;
    if (tki_arrayindex(k, t->asize, &i))
        return &t->array[i];
    /* An existing key keeps its slot: growing here would move entries under
       a traversal that is clearing fields. */
    if (!tki_isdummy(t)) {
        p = nodegetnum(t, k);
        if (p != &tki_nilvalue)
            return (tk_Value *)p;
    }
    if (k == (double)t->asize + 1 && t->asize < MAXASIZE && !tki_isstruct(t)) {
        uint32_t s = t->asize;
        growarray(L, t);
        return &t->array[s];
    }
    tki_setnum(&key, k);
    return newkey(L, t, &key);
}

tk_Value *tki_tsetint(tk_State *L, tki_Table *t, int64_t k)
{
    const tk_Value *p = tki_tgetint(t, k);
    tk_Value key;
    t->flags &= (uint8_t)~TKI_TF_ABSENT;
    if (p != &tki_nilvalue)
        return (tk_Value *)p;
    tki_setint(&key, k);
    return newkey(L, t, &key);
}

tk_Value *tki_tsetstr(tk_State *L, tki_Table *t, tki_String *k)
{
    const tk_Value *p = tki_tgetstr(t, k);
    tk_Value key;
    t->flags &= (uint8_t)~TKI_TF_ABSENT;
    if (p != &tki_nilvalue)
        return (tk_Value *)p;
    tki_setstr(&key, k);
    return newkey(L, t, &key);
}

tk_Value *tki_tset(tk_State *L, tki_Table *t, const tk_Value *k)
{
    const tk_Value *p;
    switch (k->tag) {
    case TKI_TNUMBER:
        return tki_tsetnum(L, t, k->u.num);
    case TKI_TSTRING:
        return tki_tsetstr(L, t, tki_strv(k));
    case TKI_TINTEGER:
        return tki_tsetint(L, t, k->u.i64);
    default:
        break;
    }
    t->flags &= (uint8_t)~TKI_TF_ABSENT;
    p = getgeneric(t, k);
    if (p != &tki_nilvalue)
        return (tk_Value *)p;
    return newkey(L, t, k);
}

/* ---- Construction. ---- */

tki_Table *tki_newtable(tk_State *L, uint32_t narray, uint32_t nhash)
{
    tki_Table *t = (tki_Table *)tki_newobj(L, sizeof(tki_Table), TKI_TTABLE);
    t->flags = 0;
    t->lgcap = 0;
    t->pad = 0;
    t->asize = 0;
    t->acount = 0;
    t->array = NULL;
    t->nodes = (tki_Node *)&tki_dummynode;
    t->meta = NULL;
    t->gclist = NULL;
    if (tki_newblack(L->g))
        t->h.gcbits = (uint8_t)((t->h.gcbits & ~TKI_WHITES) | TKI_BLACK);
    if (narray != 0 || nhash != 0)
        tki_resize(L, t, narray, nhash);
    return t;
}

TKI_NOINLINE TKI_COLD static void clonebarriers(tki_Global *g, tki_Table *t)
{
    uint32_t i;
    for (i = 0; i < t->asize; i++)
        tki_barriert(g, t, &t->array[i]);
    if (!tki_isdummy(t)) {
        uint32_t cap = tki_nodecap(t);
        for (i = 0; i < cap; i++) {
            int kt = tki_keytag(&t->nodes[i].key);
            if (kt >= TKI_TSTRING && kt != TKI_TDEADKEY)
                tki_barrierobj(g, &t->h, t->nodes[i].key.u.obj);
            tki_barriert(g, t, &t->nodes[i].val);
        }
    }
}

/* A copy of a template (TCLONE): its parts copied, not rebuilt. */
tki_Table *tki_clonetable(tk_State *L, const tki_Table *src)
{
    tki_Table *t = tki_newtable(L, 0, 0);
    if (!tki_isdummy(src)) {
        size_t pre = NODEPREFIX(src->lgcap), size = pre + ((size_t)sizeof(tki_Node) << src->lgcap);
        char *blk = (char *)tki_alloc(L, size, t->h.memcat);
        tki_Node *n = (tki_Node *)(void *)(blk + pre);
        if (pre == 0 && src->lgcap <= 3) {
            /* A template's few nodes: copied in line, not through memcpy's
               call, since TCLONE makes many of them. */
            uint32_t i, cap = 1u << src->lgcap;
            for (i = 0; i < cap; i++)
                n[i] = src->nodes[i];
        } else {
            memcpy(blk, (const char *)src->nodes - pre, size);
        }
        t->nodes = n;
        t->lgcap = src->lgcap;
        t->pad = src->pad;
    }
    if (src->asize) {
        t->array = (tk_Value *)tki_alloc(L, src->asize * sizeof(tk_Value), t->h.memcat);
        memcpy(t->array, src->array, src->asize * sizeof(tk_Value));
        t->asize = src->asize;
        t->acount = src->acount;
    }
    if (tki_unlikely(t->h.gcbits & (TKI_BLACK | TKI_OLD)))
        clonebarriers(L->g, t);
    return t;
}

/* A copy of a struct instance; the structs in its properties are copied too.
   Nothing here runs a collection, so the new tables need no root. */
static tki_Table *copystruct(tk_State *L, const tki_Table *src, int depth)
{
    tki_Table *t = tki_clonetable(L, src);
    uint32_t i, cap = tki_nodecap(t);
    if (depth >= TKI_MAXSTRUCTDEPTH)
        tki_runerror(L, "structs are nested too deeply");
    t->h.gcbits |= TKI_TYPEDOBJ;
    t->flags |= TKI_TF_STRUCT;
    t->meta = src->meta;
    if (t->meta)
        tki_barrierobj(L->g, &t->h, &t->meta->h);
    for (i = 0; i < cap; i++) {
        tk_Value *v = &t->nodes[i].val;
        if (tki_valisstruct(v)) {
            tki_settab(v, copystruct(L, tki_tabv(v), depth + 1));
            tki_barriert(L->g, t, v);
        }
    }
    return t;
}

tki_Table *tki_copystruct(tk_State *L, const tki_Table *src)
{
    return copystruct(L, src, 0);
}

/* Gives the elements of t, copied from another table, structs of their own
   (docs/language/types.md#struct). t must be reachable by the collector or
   no collection may run. */
void tki_ownstructs(tk_State *L, tki_Table *t)
{
    uint32_t i, n = t->asize + tki_nodecap(t);
    for (i = 0; i < n; i++) {
        tk_Value *v = i < t->asize ? &t->array[i] : &t->nodes[i - t->asize].val;
        if (tki_unlikely(tki_valisstruct(v))) {
            tki_settab(v, tki_copystruct(L, tki_tabv(v)));
            tki_barriert(L->g, t, v);
        }
    }
}

/* Empties t, keeping its parts' sizes (removeAll). */
void tki_cleartable(tki_Table *t)
{
    uint32_t i;
    for (i = 0; i < t->asize; i++)
        tki_setnil(&t->array[i]);
    t->acount = 0;
    if (!tki_isdummy(t)) {
        memset(t->nodes, 0, sizeof(tki_Node) << t->lgcap);
        setcursor(t, 1u << t->lgcap);
    }
    t->flags |= TKI_TF_ABSENT;
}

void tki_freetable(tki_Global *g, tki_Table *t)
{
    tki_free(g, t->array, (size_t)tki_arrayslots(t) * sizeof(tk_Value), t->h.memcat);
    freenodes(g, t->nodes, t->lgcap, t->h.memcat);
}

/* ---- Traversal and length. ---- */

/* Node index of key k, also matching a dead key that still holds k's
   object, or NOFREE. */
static uint32_t findnode(const tki_Table *t, const tk_Value *k)
{
    const tki_Node *nodes = t->nodes;
    uint32_t mask = nodemask(t);
    uint32_t i = hashvalue(k) & mask;
    for (;;) {
        const tki_Node *n = &nodes[i];
        uint32_t l;
        if (keyequal(&n->key, k) ||
            (tki_keytag(&n->key) == TKI_TDEADKEY && tki_iscollectable(k) && n->key.u.obj == k->u.obj))
            return i;
        l = tki_keylink(&n->key);
        if (l == 0)
            return NOFREE;
        i = (i + l) & mask;
    }
}

int tki_next(const tki_Table *t, tk_Value *key, tk_Value *val)
{
    uint32_t i, cap;
    if (tki_isnil(key)) {
        i = 0;
    } else if (key->tag == TKI_TNUMBER && key->u.num >= 1 && key->u.num <= (double)t->asize &&
               (double)(uint32_t)key->u.num == key->u.num) {
        i = (uint32_t)key->u.num; /* key k is in slot k - 1; the next slot is k */
    } else {
        uint32_t ni = tki_isdummy(t) ? NOFREE : findnode(t, key);
        if (ni == NOFREE)
            return -1;
        i = t->asize + ni + 1;
    }
    for (; i < t->asize; i++) {
        if (!tki_isnil(&t->array[i])) {
            tki_setnum(key, (double)(i + 1));
            *val = t->array[i];
            return 1;
        }
    }
    cap = tki_nodecap(t);
    for (i -= t->asize; i < cap; i++) {
        const tki_Node *n = &t->nodes[i];
        if (!tki_isnil(&n->val)) {
            keytoval(&n->key, key);
            *val = n->val;
            return 1;
        }
    }
    return 0;
}

/* tk_rawiter: the entry at position i or after it (array slots, then
   nodes), into key and val; returns the position after it, or -1. */
int tki_rawiter(const tki_Table *t, uint32_t i, tk_Value *key, tk_Value *val)
{
    uint32_t cap;
    for (; i < t->asize; i++) {
        if (!tki_isnil(&t->array[i])) {
            tki_setnum(key, (double)(i + 1));
            *val = t->array[i];
            return (int)i + 1;
        }
    }
    cap = tki_nodecap(t);
    for (i -= t->asize; i < cap; i++) {
        if (!tki_isnil(&t->nodes[i].val)) {
            keytoval(&t->nodes[i].key, key);
            *val = t->nodes[i].val;
            return (int)(t->asize + i + 1);
        }
    }
    return -1;
}

/* Border beyond the array part: t[j] is non-nil (or j == 0). Doubles to
   find a nil, then bisects. */
static size_t hashborder(const tki_Table *t, size_t j)
{
    size_t i, hi;
    if (tki_isnil(tki_tgetnum(t, (double)j + 1)))
        return j;
    i = j + 1;
    hi = i * 2;
    while (!tki_isnil(tki_tgetnum(t, (double)hi))) {
        i = hi;
        if (hi > ((size_t)1 << 30)) {
            /* A pathological table: count linearly. */
            while (!tki_isnil(tki_tgetnum(t, (double)i + 1)))
                i++;
            return i;
        }
        hi *= 2;
    }
    while (hi - i > 1) {
        size_t m = i + (hi - i) / 2;
        if (tki_isnil(tki_tgetnum(t, (double)m)))
            hi = m;
        else
            i = m;
    }
    return i;
}

size_t tki_lenslow(tki_Table *t)
{
    uint32_t as = t->asize;
    if (as > 0) {
        const tk_Value *a = t->array;
        uint32_t n = t->acount, lo, hi;
        /* The hint is one short after an append. */
        if (n + 1 < as && !tki_isnil(&a[n]) && tki_isnil(&a[n + 1])) {
            t->acount = n + 1;
            return n + 1;
        }
        if (!tki_isnil(&a[as - 1])) {
            t->acount = as;
            return tki_isdummy(t) ? as : hashborder(t, as);
        }
        /* Bisect for a border below asize - 1, narrowed by the hint. */
        lo = 0;
        hi = as - 1;
        if (n > 0 && n < as) {
            if (!tki_isnil(&a[n - 1]))
                lo = n;
            else
                hi = n - 1;
        }
        while (lo < hi) {
            uint32_t m = lo + (hi - lo) / 2;
            if (tki_isnil(&a[m]))
                hi = m;
            else
                lo = m + 1;
        }
        t->acount = lo;
        return lo;
    }
    return tki_isdummy(t) ? 0 : hashborder(t, 0);
}

/* ---- Metamethods. ---- */

const tk_Value *tki_gettm(tki_Global *g, tki_Table *mt, int event)
{
    const tk_Value *v = tki_tgetstr(mt, g->tmname[event]);
    if (tki_isnil(v)) {
        if (event < TKI_TM_NFAST)
            mt->flags |= (uint8_t)(1u << (event + 2));
        return NULL;
    }
    return v;
}
