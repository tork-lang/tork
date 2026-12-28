/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Incremental tri-color mark and sweep over allocator pages (docs/internals/gc.md).
**
** A cycle grays the roots, then traverses gray objects in steps paced by
** allocation, large tables a piece at a time. A white value stored into a
** black object is marked at once (tk_gc.h), so nothing is traversed twice
** except threads, which change without barriers: one resumed while marking
** goes on the gray-again list. When the gray list empties the roots are
** marked once more, still in steps; the atomic phase then marks them again
** with the gray-again threads and the weak tables, clears weak entries and
** flips the current white. The sweep walks the object pages, one per unit of
** work, freeing objects of the old white and making survivors white again.
** Objects made while marking are white and live only if reached; objects
** made while sweeping have the new white and live through the cycle.
**
** Generational (docs/internals/gc.md): a survivor of a cycle is
** old. A minor cycle neither traverses old objects nor frees them, and
** sweeps only pages that received objects since the last cycle; the
** barrier marks a young value stored into an old object, so what old
** objects point to is reached. A major cycle traverses and sweeps
** everything, as a plain incremental cycle.
*/
#include <stdarg.h>
#include <stdio.h>

#include "tk_gc.h"
#include "tk_func.h"
#include "tk_mem.h"
#include "tk_string.h"
#include "tk_table.h"
#include "tk_vm.h"

#define STRTMIN 128     /* the intern table never shrinks below this many buckets */
#define SHRINKCHUNK 256 /* intern table buckets moved down per unit of work */
#define SWEEPKEEP (320 * 1024) /* emptied object pages a sweep keeps for reuse (docs/internals/values.md) */
#define WHITENCHUNK 64  /* gray objects made white per unit of work */
#define WHITENWORK 16   /* work counted per object made white: each is a cache miss */
#define MAXREMARK 1          /* remarks before the atomic phase, at most */
#define REMARKWORK (64 * 1024) /* ...each after the last led to this much marking */

#define setblack(o) ((o)->gcbits = (uint8_t)(((o)->gcbits & ~TKI_WHITES) | TKI_BLACK))
#define makewhite(g, o) ((o)->gcbits = (uint8_t)(((o)->gcbits & ~(TKI_WHITES | TKI_BLACK)) | (g)->currentwhite))
/* An object just traversed: black, except an old one a minor cycle
   traversed (from the gray-again list a barrier put it on), which stays
   old and white, as an old thread does. A minor sweep skips a page with no
   young objects, so a black one there would stay black into the next major
   cycle, which would then never traverse it and free what only it holds. */
#define traversed(g, o) \
    do { \
        if ((g)->gcminor && tki_isold(o)) \
            makewhite(g, o); \
        else \
            setblack(o); \
    } while (0)

/* Work is counted in bytes: bytes traversed while marking, and a quarter of
   the bytes of each page or large block swept, since sweeping a slot costs
   less than traversing one. */
#define SWEEPDIV 4

static size_t objsize(const tki_Obj *o)
{
    switch (o->kind) {
    case TKI_TSTRING:
        return tki_strsize(((const tki_String *)o)->len);
    case TKI_TTABLE:
        return sizeof(tki_Table);
    case TKI_TUSERDATA:
        return tki_udsize(tki_udlen((const tki_Udata *)o));
    case TKI_TBUFFER:
        return tki_bufsize(((const tki_Buffer *)o)->len);
    case TKI_TFUNCTION: {
        const tki_Closure *cl = (const tki_Closure *)o;
        return cl->isc ? tki_cclsize(cl->nupvals) : tki_lclsize(cl->nupvals);
    }
    case TKI_TPROTO:
        return sizeof(tki_Proto);
    case TKI_TUPVAL:
        return sizeof(tki_Upval);
    case TKI_TTHREAD:
        return sizeof(tk_State);
    default:
        tki_assert(0);
        return 0;
    }
}

/* Removes a dead string from the intern table before its slot is freed. */
static void unlinkstr(tki_Global *g, tki_String *s)
{
    tki_String **p = tki_strbucket(&g->strt, s->hash);
    while (*p != s)
        p = &(*p)->chain;
    *p = s->chain;
    g->strt.count--;
}

/* Frees what an object owns outside its slot, and runs userdata
   destructors (docs/internals/gc.md). */
static void freeparts(tki_Global *g, tki_Obj *o, int all)
{
    switch (o->kind) {
    case TKI_TSTRING:
        if (!all && !(((tki_String *)o)->flags & TKI_SF_ORPHAN))
            unlinkstr(g, (tki_String *)o);
        break;
    case TKI_TTABLE:
        tki_freetable(g, (tki_Table *)o);
        break;
    case TKI_TPROTO:
        tki_freeproto(g, (tki_Proto *)o);
        break;
    case TKI_TTHREAD:
        /* Its open boxes are dead too: a live one keeps its thread. A
           thread that was single-stepping no longer is. */
        if (((tk_State *)o)->singlestep && !all && --g->nstepping == 0)
            tki_stepall(&g->mainthread, 0);
        if (g->cb.userthread)
            g->cb.userthread(NULL, (tk_State *)o);
        tki_freestack((tk_State *)o);
        break;
    case TKI_TUSERDATA: {
        tki_Udata *u = (tki_Udata *)o;
        tk_Destructor dtor = tki_udtag(u) < TK_UTAG_LIMIT ? g->udtor[tki_udtag(u)] : NULL;
        if (tki_udtag(u) == TKI_UTAG_IDTOR)
            memcpy(&dtor, (char *)tki_uddata(u) + tki_udlen(u) - sizeof dtor, sizeof dtor);
        if (dtor)
            dtor(tki_uddata(u));
        break;
    }
    default:
        break;
    }
}

/* ---- Mark. Tables, closures and prototypes go on the gray list through
   their gclist field; everything else is marked at once. ---- */

static void gray(tki_Global *g, tki_Obj *o, tki_Obj **link)
{
    o->gcbits &= (uint8_t)~TKI_WHITES;
    *link = g->gray;
    g->gray = o;
}

/* Marks o: gray for objects traversed later, black for the rest. Outside
   marking (a barrier between or after cycles), an object of the second
   kind is made old and kept instead, white: a black one would never be
   traversed by the next major cycle, and its references would be lost. */
static void leafmark(const tki_Global *g, tki_Obj *o)
{
    if (g->gcstate == TKI_GCMARK)
        setblack(o);
    else if (g->gcstate == TKI_GCSWEEP && !g->gcminor)
        o->gcbits |= (uint8_t)(TKI_OLD | g->gckeep); /* old and white would be dead in this sweep */
    else
        o->gcbits |= TKI_OLD;            /* no minor cycle frees it; the next major judges it */
}

static void markobj(tki_Global *g, tki_Obj *o)
{
    /* Old objects are traced only by a major cycle's marking. */
    if (!tki_iswhite(o) || (tki_isold(o) && !g->gcmajormark))
        return;
    switch (o->kind) {
    case TKI_TTABLE:
        gray(g, o, &((tki_Table *)o)->gclist);
        break;
    case TKI_TFUNCTION:
        gray(g, o, &((tki_Closure *)o)->gclist);
        break;
    case TKI_TPROTO:
        gray(g, o, &((tki_Proto *)o)->gclist);
        break;
    case TKI_TTHREAD:
        gray(g, o, &((tk_State *)o)->gclist);
        break;
    case TKI_TUSERDATA: {
        tki_Udata *u = (tki_Udata *)o;
        leafmark(g, o);
        if (u->meta)
            markobj(g, &u->meta->h);
        if (tki_unlikely(g->tags != NULL) && tki_udtag(u) < TK_UTAG_LIMIT && g->tags->udmark[tki_udtag(u)])
            g->tags->udmark[tki_udtag(u)](&g->mainthread, tki_uddata(u));
        break;
    }
    case TKI_TUPVAL: {
        tki_Upval *uv = (tki_Upval *)o;
        leafmark(g, o);
        /* An open box's value is on its thread's stack, which the box keeps
           alive. */
        if (tki_upisopen(uv))
            markobj(g, &uv->u.open.thread->h);
        else if (tki_iscollectable(&uv->u.value))
            markobj(g, uv->u.value.u.obj);
        break;
    }
    default:
        leafmark(g, o);
        break;
    }
}

/* The test comes first, inline: most references a traversal meets are to
   objects already marked, or old ones a minor cycle does not trace. */
#define markvalue(g, v) \
    do { \
        if (tki_iscollectable(v) && tki_needsmark(g, (v)->u.obj)) \
            markobj(g, (v)->u.obj); \
    } while (0)

static int keycollectable(const tki_Key *k)
{
    int tag = tki_keytag(k);
    return tag >= TKI_TSTRING && tag != TKI_TDEADKEY;
}

/* A key whose value is nil may outlive its object: tag it dead so nothing
   touches the object again (docs/internals/tables.md). */
static void killkey(tki_Node *n)
{
    if (keycollectable(&n->key))
        n->key.tl = (n->key.tl & ~TKI_KEYTAGMASK) | TKI_TDEADKEY;
}

/* A nil value's key: dead, except in a frozen table, which keeps it, and
   its object, alive. A construction template (TOBJ) is frozen so the nil
   fields of its copies keep their nodes. A struct keeps its keys too: it
   cannot gain them again. */
static void nilkey(tki_Global *g, const tki_Table *t, tki_Node *n)
{
    if (!(t->flags & TKI_TF_READONLY) && !tki_isstruct(t))
        killkey(n);
    else if (keycollectable(&n->key) && tki_needsmark(g, n->key.u.obj))
        markobj(g, n->key.u.obj);
}

static void tablemode(tki_Global *g, tki_Table *t, int *wk, int *wv, int *shrink)
{
    const tk_Value *mode;
    *wk = *wv = *shrink = 0;
    if (t->meta == NULL)
        return;
    mode = tki_tgetstr(t->meta, g->tmname[TKI_TM_MODE]);
    if (mode->tag == TKI_TSTRING) {
        const char *m = tki_strdata(tki_strv(mode));
        *wk = strchr(m, 'k') != NULL;
        *wv = strchr(m, 'v') != NULL;
        *shrink = strchr(m, 's') != NULL;
    }
}

/* Slots from..<to of a strong table: the array part, then the nodes. */
static void markslots(tki_Global *g, tki_Table *t, uint32_t from, uint32_t to)
{
    uint32_t i, as = tki_arrayslots(t);
    for (i = from; i < to && i < as; i++)
        markvalue(g, &t->array[i]);
    for (; i < to; i++) {
        tki_Node *n = &t->nodes[i - as];
        if (tki_isnil(&n->val)) {
            nilkey(g, t, n);
            continue;
        }
        if (keycollectable(&n->key) && tki_needsmark(g, n->key.u.obj))
            markobj(g, n->key.u.obj);
        markvalue(g, &n->val);
    }
}

/* The nodes of a table with no array part, as markslots does: an
   instance's fields. Values are tested first, keys only when they are
   collectable; the field names of a type's instances are usually old. */
static void marknodes(tki_Global *g, tki_Table *t)
{
    tki_Node *n = t->nodes, *end = n + ((size_t)1 << t->lgcap);
    for (; n < end; n++) {
        int vt = n->val.tag;
        if (vt == TKI_TNIL) {
            nilkey(g, t, n);
            continue;
        }
        if (vt >= TKI_TSTRING && tki_needsmark(g, n->val.u.obj))
            markobj(g, n->val.u.obj);
        if (keycollectable(&n->key) && tki_needsmark(g, n->key.u.obj))
            markobj(g, n->key.u.obj);
    }
}

/* A table with more slots than this is traversed in pieces of this size,
   so no single unit of work is long (docs/internals/gc.md). It is black
   meanwhile, so stores into it go through the barrier. */
#define CHUNK 1024

/* The next piece of the table in g->gcpartial. */
static size_t traversepart(tki_Global *g)
{
    tki_Table *t = (tki_Table *)g->gcpartial;
    uint32_t pos = g->gcpartialpos, n = tki_arrayslots(t) + tki_nodecap(t);
    uint32_t end = n - pos > CHUNK ? pos + CHUNK : n;
    markslots(g, t, pos, end);
    if (end == n)
        g->gcpartial = NULL;
    else
        g->gcpartialpos = end;
    return (end - pos) * sizeof(tk_Value);
}

/* A weak table stays gray, on the weak list, so stores into it need no
   barrier: the atomic phase traverses it again. */
static size_t traversetable(tki_Global *g, tki_Table *t)
{
    int wk, wv, shrink;
    uint32_t i, as = tki_arrayslots(t), cap = tki_nodecap(t);
    if (t->meta)
        markobj(g, &t->meta->h);
    tablemode(g, t, &wk, &wv, &shrink);
    if (wk || wv) {
        t->gclist = g->weak;
        g->weak = &t->h;
        if (wk && wv)
            return sizeof(tki_Table);
    } else {
        traversed(g, &t->h);
        if (as + cap > CHUNK) {
            g->gcpartial = &t->h;
            g->gcpartialpos = 0;
            return sizeof(tki_Table) + traversepart(g);
        }
        markslots(g, t, 0, as + cap);
        return sizeof(tki_Table) + as * sizeof(tk_Value) + cap * sizeof(tki_Node);
    }
    if (!wv)
        for (i = 0; i < as; i++)
            markvalue(g, &t->array[i]);
    for (i = 0; i < cap; i++) {
        tki_Node *n = &t->nodes[i];
        if (tki_isnil(&n->val)) {
            nilkey(g, t, n);
            continue;
        }
        if (!wk && keycollectable(&n->key))
            markobj(g, n->key.u.obj);
        if (!wv)
            markvalue(g, &n->val);
    }
    return sizeof(tki_Table) + as * sizeof(tk_Value) + cap * sizeof(tki_Node);
}

static size_t traverseclosure(tki_Global *g, tki_Closure *cl)
{
    const tk_Value *up;
    int i;
    traversed(g, &cl->h);
    if (cl->env)
        markobj(g, &cl->env->h);
    if (cl->isc) {
        up = ((tki_CClosure *)cl)->up;
    } else {
        markobj(g, &((tki_LClosure *)cl)->p->h);
        up = ((tki_LClosure *)cl)->up;
    }
    for (i = 0; i < cl->nupvals; i++)
        markvalue(g, &up[i]);
    return objsize(&cl->h);
}

static size_t traverseproto(tki_Global *g, tki_Proto *p)
{
    uint32_t i;
    traversed(g, &p->h);
    for (i = 0; i < p->nk; i++)
        markvalue(g, &p->k[i]);
    for (i = 0; i < p->nchild; i++)
        markobj(g, &p->child[i]->h);
    if (p->name)
        markobj(g, &p->name->h);
    if (p->source)
        markobj(g, &p->source->h);
    if (p->dbg) {
        const tki_ProtoDebug *d = p->dbg;
        for (i = 0; i < d->nlocvars; i++)
            if (d->locvars[i].name) /* a load that failed may leave some unset */
                markobj(g, &d->locvars[i].name->h);
        if (d->upnames)
            for (i = 0; i < p->nupvals; i++)
                if (d->upnames[i])
                    markobj(g, &d->upnames[i]->h);
    }
    for (i = 0; i < p->nimports; i++) {
        tki_Import *im = &p->imports[i];
        int j;
        for (j = 0; j < im->n; j++)
            markobj(g, &im->name[j]->h);
        markvalue(g, &im->value);
        if (im->env)
            markobj(g, &im->env->h);
    }
    {
        const uint8_t *q = p->jumps;
        for (i = 0; i < p->njumps; i++) {
            const tki_JumpMap *m = (const tki_JumpMap *)(const void *)q;
            uint32_t j;
            for (j = 0; j < m->n; j++)
                markvalue(g, &m->e[j].key);
            q += TKI_JUMPMAPSIZE(m->n);
        }
    }
    return sizeof(tki_Proto) + p->blocksize;
}

static size_t markthread(tki_Global *g, tk_State *L);

/* Traverses the first gray object, or the next piece of a large table;
   returns its work. */
static size_t propagateone(tki_Global *g)
{
    tki_Obj *o = g->gray;
    if (g->gcpartial)
        return traversepart(g);
    switch (o->kind) {
    case TKI_TTABLE:
        g->gray = ((tki_Table *)o)->gclist;
        return traversetable(g, (tki_Table *)o);
    case TKI_TFUNCTION:
        g->gray = ((tki_Closure *)o)->gclist;
        return traverseclosure(g, (tki_Closure *)o);
    case TKI_TTHREAD: {
        tk_State *T = (tk_State *)o;
        g->gray = T->gclist;
        /* A thread being resumed changes its stack without barriers: it
           stays gray and is scanned again in the atomic phase. Any other
           turns gray again when resumed or written through the API. */
        if (T->active) {
            T->gclist = g->grayagain;
            g->grayagain = o;
        } else if (g->gcminor && tki_isold(o)) {
            /* An old thread scanned by a minor cycle stays old and white,
               so its next write takes the barrier again. */
            o->gcbits = (uint8_t)((o->gcbits & ~(TKI_WHITES | TKI_BLACK)) | g->currentwhite);
        } else {
            setblack(o);
        }
        return markthread(g, T);
    }
    default:
        tki_assert(o->kind == TKI_TPROTO);
        g->gray = ((tki_Proto *)o)->gclist;
        return traverseproto(g, (tki_Proto *)o);
    }
}

static size_t propagateall(tki_Global *g)
{
    size_t work = 0;
    while (g->gray || g->gcpartial)
        work += propagateone(g);
    return work;
}

/* A thread's stack up to the current frame's limit. The dead part above is
   cleared, so stale values never keep objects alive or outlive them. */
static size_t markthread(tki_Global *g, tk_State *L)
{
    tk_Value *v, *lim;
    tki_Upval *uv;
    if (L->stack == NULL)
        return 0;
    /* A Tork frame's registers are live up to its limit; in a C frame only
       the values below the top are. */
    lim = L->top;
    if (L->ci && (L->ci->flags & TKI_FR_TORK) && L->stack + L->ci->top > lim)
        lim = L->stack + L->ci->top;
    if (lim > L->stack + L->stacksize)
        lim = L->stack + L->stacksize;
    for (v = L->stack; v < lim; v++)
        markvalue(g, v);
    for (; v < L->stack + L->stacksize; v++)
        tki_setnil(v);
    for (uv = L->openupval; uv; uv = uv->u.open.next)
        markobj(g, &uv->h);
    if (L->gt)
        markobj(g, &L->gt->h);
    if (L->namecall)
        markobj(g, &L->namecall->h);
    return (size_t)(lim - L->stack) * sizeof(tk_Value);
}

/* Marks the roots. The main thread's stack is left out at the start of a
   cycle: it is scanned in the step before the atomic phase and again in
   it, and a value moved off it into an object meanwhile takes a barrier,
   so the first step of a cycle stays short. */
static size_t markroots(tki_Global *g, int stack)
{
    int i;
    markvalue(g, &g->registry);
    markvalue(g, &g->tasks);
    markvalue(g, &g->weakreg);
    /* Direct userdata access: field tables and replaced metamethods. */
    for (i = 0; g->udfields != tki_nofields && i < TKI_NUTAGS; i++)
        if (g->udfields[i])
            markobj(g, &g->udfields[i]->h);
    if (g->tags) {
        if (g->tags->udaccess)
            for (i = 0; i < TK_UTAG_LIMIT; i++) {
                markvalue(g, &g->tags->udaccess[i].gettm);
                markvalue(g, &g->tags->udaccess[i].settm);
                markvalue(g, &g->tags->udaccess[i].nctm);
            }
    }
    for (i = 0; i <= TKI_TTHREAD; i++)
        if (g->typemt[i])
            markobj(g, &g->typemt[i]->h);
    if (g->tablemethods)
        markobj(g, &g->tablemethods->h);
    for (i = 0; i < TK_UTAG_LIMIT; i++)
        if (g->udatamt[i])
            markobj(g, &g->udatamt[i]->h);
    if (g->interruptcl)
        markobj(g, &g->interruptcl->h);
    /* Instances waiting for their finalizer, and what runs them. */
    for (i = (int)g->pendhead; i < (int)g->npend; i++)
        markobj(g, g->pend[i]);
    if (g->finthread)
        markobj(g, &g->finthread->h);
    markvalue(g, &g->finerror);
    return stack ? markthread(g, &g->mainthread) : 0;
}

/* ---- Barrier (docs/internals/gc.md). During the sweep, a black object has
   not been reached by the sweep yet; making it white now is what the sweep
   would do. ---- */

/* The thread turns gray, keeping its age, and waits on the gray-again
   list, kept across cycles, for the next atomic phase. A gray thread is on
   the list already. */
void tki_barrierthread(tki_Global *g, tk_State *T)
{
    if (!(T->h.gcbits & (TKI_WHITES | TKI_BLACK)))
        return;
    T->h.gcbits &= (uint8_t)~(TKI_BLACK | TKI_WHITES);
    T->gclist = g->grayagain;
    g->grayagain = &T->h;
}

/* Outside a major cycle's marking, the stored value is marked whatever the
   object's color: a young value an old object points to must outlive the
   next minor cycle. */
void tki_barrierfwd(tki_Global *g, tki_Obj *o, tki_Obj *v)
{
    if (g->gcmajormark && !tki_isblack(o))
        return;
    /* Once only major cycles run (docs/internals/gc.md), nothing needs
       remembering between cycles: the next one traces from the roots. */
    if (g->gcbignursery && g->gcstate != TKI_GCMARK)
        return;
    markobj(g, v);
}

/* ---- Weak tables (docs/internals/gc.md): strings are values
   and are never cleared; mode "s" lets the hash part shrink. ---- */

static int objcleared(const tki_Global *g, tki_Obj *o)
{
    if (o->kind == TKI_TSTRING) {
        if (!(g->gcminor && tki_isold(o)))
            setblack(o);
        return 0;
    }
    return tki_iswhite(o) && !(g->gcminor && tki_isold(o));
}

typedef struct ShrinkArgs {
    tki_Table *t;
    uint32_t nhash;
} ShrinkArgs;

static void shrinkhash(tk_State *L, void *ud)
{
    ShrinkArgs *a = (ShrinkArgs *)ud;
    tki_resize(L, a->t, a->t->asize, a->nhash);
}

static void clearweak(tk_State *L)
{
    tki_Global *g = L->g;
    tki_Obj *o;
    for (o = g->weak; o != NULL; o = ((tki_Table *)o)->gclist) {
        tki_Table *t = (tki_Table *)o;
        uint32_t i, cap = tki_nodecap(t), active = 0;
        int wk, wv, shrink;
        for (i = 0; i < t->asize; i++) {
            tk_Value *v = &t->array[i];
            if (tki_iscollectable(v) && objcleared(g, v->u.obj))
                tki_setnil(v);
        }
        for (i = 0; i < cap; i++) {
            tki_Node *n = &t->nodes[i];
            if (!tki_isnil(&n->val)) {
                if ((keycollectable(&n->key) && objcleared(g, n->key.u.obj)) ||
                    (tki_iscollectable(&n->val) && objcleared(g, n->val.u.obj)))
                    tki_setnil(&n->val);
                else
                    active++;
            }
            if (tki_isnil(&n->val))
                killkey(n);
        }
        /* Traversed and cleared: black, so the sweep promotes it. */
        traversed(g, &t->h);
        tablemode(g, t, &wk, &wv, &shrink);
        if (shrink && !(t->flags & TKI_TF_READONLY) && active < cap * 3 / 8) {
            /* A failed resize keeps the old size. */
            ShrinkArgs a;
            a.t = t;
            a.nhash = active;
            (void)tki_protect(L, shrinkhash, &a);
        }
    }
    g->weak = NULL;
}

/* Finalizers, at the end of the file: they run rarely, and out of the way
   the code of a collector step stays together. */
static size_t separatefin(tki_Global *g, size_t *bytes);

/* The embedder's markref: marks the value of a weak reference. */
static void markweakref(tk_State *L, int ref)
{
    tki_Global *g = L->g;
    const tk_Value *v;
    if (ref <= 0 || g->weakreg.tag != TKI_TTABLE)
        return;
    v = tki_tgetnum(tki_tabv(&g->weakreg), (double)ref);
    if (tki_iscollectable(v))
        markobj(g, v->u.obj);
}

/* ---- Phases. ---- */

static size_t atomic(tk_State *L)
{
    tki_Global *g = L->g;
    size_t work = markroots(g, 1);
    if (g->gctiming) {
        g->gcatomictime = tk_clock(L);
        g->gcatomicbytes = g->totalbytes;
    }
    work += propagateall(g);
    g->gray = g->grayagain;
    g->grayagain = NULL;
    work += propagateall(g);
    /* The host marks what its marked native objects reach, until nothing
       new is marked. */
    if (g->embeddergc) {
        g->embeddergc(&g->mainthread, markweakref);
        while (g->gray) {
            work += propagateall(g);
            g->embeddergc(&g->mainthread, markweakref);
        }
    }
    g->gray = g->weak;
    g->weak = NULL;
    work += propagateall(g);
    {
        uint32_t first = g->npend, i;
        size_t finbytes = 0;
        if (g->nfin) {
            work += separatefin(g, &finbytes);
            work += propagateall(g);
        }
        clearweak(L);
        g->gcmajormark = 0;
        if (!g->gcminor)
            g->gckeep ^= TKI_KEEPS;
        g->currentwhite ^= TKI_WHITES;
        /* The instances queued now are young again, with the new white,
           as if just made: the pending list keeps them through this
           sweep, and once their finalizer has run a minor cycle can free
           them. Promoted, they would wait for a major one. */
        for (i = first; i < g->npend; i++) {
            tki_Obj *o = g->pend[i];
            o->gcbits = (uint8_t)((o->gcbits & ~(TKI_WHITES | TKI_BLACK | TKI_OLD | TKI_KEEPS)) | g->currentwhite);
        }
        g->gcfinbytes = finbytes;
    }
    /* Instances kept only for their finalizer are garbage for the pacing:
       counted live, they would make the heap look as if it grows. */
    g->gcestimate = g->totalbytes > g->gcfinbytes ? g->totalbytes - g->gcfinbytes : 0;
    g->gcstate = TKI_GCSWEEP;
    g->sweeppage = &g->allpages;
    g->sweeppos = 0;
    g->gcsweepkept = 0;
    g->sweeplarge = g->large;
    return work;
}

/* A marked object survives the sweep as old, white again
   (docs/internals/gc.md). */
#define promote(g, o) ((o)->gcbits = (uint8_t)(((o)->gcbits & ~(TKI_WHITES | TKI_BLACK)) | (g)->currentwhite | TKI_OLD))

/* A survivor of a major sweep carries the sweep's KEEP bit until the sweep
   ends, so tki_isdead does not take an old object the sweep has passed for
   one it will free (a lookup would revive it as young while old objects
   still refer to it). A minor sweep frees no old object; its bits clear. */
#define kept(g, o) ((o)->gcbits = (uint8_t)(((o)->gcbits & ~TKI_KEEPS) | ((g)->gcminor ? 0 : (g)->gckeep)))

/* Sweeps one page: frees the dead, promotes the marked and leaves the rest
   (old objects in a minor cycle, objects made or grayed since marking
   ended). A minor cycle skips a page with no young objects. An emptied page
   goes back to the host once the sweep has kept SWEEPKEEP bytes of them, and
   never if it is the only one of its class (docs/internals/values.md). */
/* What freeing an object's parts costs, beyond its slot: a thread frees
   its stack, frames and handlers; a table its array and nodes. */
static int partscost(const tki_Obj *o)
{
    switch (o->kind) {
    case TKI_TTHREAD:
        return 4;
    case TKI_TTABLE: case TKI_TPROTO:
        return 1;
    default:
        return 0;
    }
}

/* Parts freed in one step of a page's sweep, at most (counted by
   partscost): a page of threads frees hundreds of blocks, so its sweep is
   split over steps, the page's state kept in g. */
#define SWEEPPARTS 64

static size_t sweeppage(tki_Global *g, tki_Page *p)
{
    tki_PageList *pl = &g->pages[p->sclass];
    char *s, *end = (char *)p + p->top;
    uint32_t sz = p->slotsize, size = tki_pagesize(p);
    size_t before = g->totalbytes;
    int cost = 0, young, onfree = g->cb.onfree != NULL;
    if (g->sweeppos == 0) {
        if (g->gcminor && !(p->flags & TKI_PG_YOUNG) && p->live != 0) {
            g->sweeppage = &p->gcnext;
            return 1;
        }
        g->sweepwasfull = (uint8_t)tki_pagefull(p);
        g->sweepwasempty = (uint8_t)(p->live == 0);
        young = 0;
        s = (char *)p + TKI_PAGEDATA;
    } else {
        young = g->sweepyoung;
        s = (char *)p + g->sweeppos;
    }
    /* The loop keeps its state in locals; g holds it only between steps. */
    for (; s < end; s += sz) {
        tki_Obj *o = (tki_Obj *)(void *)s;
        if (o->kind == 0)
            continue;
        if (tki_isdead(g, o)) {
            cost += partscost(o);
            freeparts(g, o, 0);
            if (tki_unlikely(onfree))
                tki_freed(g, o);
            tki_freeslot(g, p, o);
            if (cost >= SWEEPPARTS && s + sz < end) {
                size_t freed = before - g->totalbytes;
                g->sweeppos = (uint32_t)(s + sz - (char *)p);
                g->sweepcur = p;
                g->sweepyoung = (uint8_t)young;
                g->gcestimate = g->gcestimate > freed ? g->gcestimate - freed : 0;
                return size / SWEEPDIV / 4;
            }
        } else {
            if (tki_isblack(o))
                promote(g, o);
            else
                young |= !tki_isold(o);
            kept(g, o);
        }
    }
    g->sweeppos = 0;
    /* Only a page with young objects, or with room for new ones, needs the
       next minor sweep. */
    if (!young && tki_pagefull(p))
        p->flags &= (uint8_t)~TKI_PG_YOUNG;
    else
        p->flags |= TKI_PG_YOUNG;
    {
        size_t freed = before - g->totalbytes;
        g->gcestimate = g->gcestimate > freed ? g->gcestimate - freed : 0;
    }
    if (p->live == 0 && pl->head != pl->tail && g->gcsweepkept + size > SWEEPKEEP) {
        *g->sweeppage = p->gcnext;
        tki_freepage(g, p);
    } else {
        if (p->live == 0 && !g->sweepwasempty)
            g->gcsweepkept += size;
        if (g->sweepwasfull && !tki_pagefull(p))
            tki_pagetofront(g, pl, p);
        g->sweeppage = &p->gcnext;
    }
    return size / SWEEPDIV;
}

static size_t sweeplarge(tki_Global *g, tki_Large *b)
{
    tki_Obj *o = (tki_Obj *)(b + 1);
    size_t sz;
    g->sweeplarge = b->next;
    if (g->gcminor && tki_isold(o) && !tki_isblack(o))
        return 1;
    sz = objsize(o);
    if (tki_isdead(g, o)) {
        size_t before = g->totalbytes, freed;
        freeparts(g, o, 0);
        tki_freelarge(g, o, sz);
        freed = before - g->totalbytes;
        g->gcestimate = g->gcestimate > freed ? g->gcestimate - freed : 0;
    } else {
        if (tki_isblack(o))
            promote(g, o);
        kept(g, o);
    }
    return sz / SWEEPDIV;
}

typedef struct StrtArgs {
    uint32_t n;
} StrtArgs;

static void strtshrink(tk_State *L, void *ud)
{
    tki_strtresize(L, ((StrtArgs *)ud)->n);
}

/* Shrinks a sparse intern table to fit after a full collection (a failed
   resize keeps the old one; after other cycles the sweep halves it in
   steps), and releases the
   scratch buffer when it is idle and large, or idle at all after a full
   collection. */
static void shrinkbuffers(tk_State *L, int full)
{
    tki_Global *g = L->g;
    tki_StrTab *st = &g->strt;
    uint32_t n = st->mask + 1;
    StrtArgs a;
    a.n = n;
    while (full && st->count < a.n / 4 && a.n > STRTMIN)
        a.n /= 2;
    if (a.n != n)
        (void)tki_protect(L, strtshrink, &a);
    if (g->sbuflen == 0 && g->sbufcap > (full ? 0u : 4096u)) {
        tki_free(g, g->sbuf, g->sbufcap, 0);
        g->sbuf = NULL;
        g->sbufcap = 0;
    }
}

#define percent(n, p) ((n) / 100 * (p) + (n) % 100 * (p) / 100)

/* Ends a cycle and chooses the next: a major one once the live heap has
   grown by the goal since the last major cycle, a minor one otherwise. */
static void endcycle(tk_State *L)
{
    tki_Global *g = L->g;
    shrinkbuffers(L, 0);
    tki_releaseidle(g);
    if (!g->gcminor) {
        g->gcmajorbase = g->gcestimate;
    } else {
        /* A minor cycle that kept most of its nursery: from then on only
           major cycles run, paced by the growth goal (docs/internals/gc.md),
           since minor cycles would mark what survives anyway. */
        size_t promoted = g->gcestimate > g->gcprevlive ? g->gcestimate - g->gcprevlive : 0;
        g->gcbignursery = promoted > g->gcnursery / 2;
    }
    g->gcprevlive = g->gcestimate;
    g->gcminor = g->gcestimate <= percent(g->gcmajorbase, g->gcgoal) && !g->gcbignursery;
    g->gcstate = TKI_GCPAUSE;
    if (g->hooksarmed && g->cb.onallocate == NULL && g->cb.onfree == NULL)
        tki_armhooks(g, 0);
    if (g->gctiming) {
        g->gcendtime = tk_clock(L);
        g->gcendbytes = g->totalbytes;
    }
}

/* The next object on a gray list. */
static tki_Obj *graynext(tki_Obj *o)
{
    switch (o->kind) {
    case TKI_TTABLE: return ((tki_Table *)o)->gclist;
    case TKI_TFUNCTION: return ((tki_Closure *)o)->gclist;
    case TKI_TTHREAD: return ((tk_State *)o)->gclist;
    default: return ((tki_Proto *)o)->gclist;
    }
}

/* Whitens a piece of the gray lists a major cycle starts with; marking
   starts from the roots once they are empty. Until then no object is
   black, so the barriers do nothing. */
static size_t whitenstep(tki_Global *g)
{
    size_t n;
    for (n = 0; n < WHITENCHUNK; n++) {
        tki_Obj **l = g->gray ? &g->gray : &g->grayagain, *o = *l;
        if (o == NULL) {
            g->gcwhitening = 0;
            return n * WHITENWORK + markroots(g, 0);
        }
        *l = graynext(o);
        o->gcbits = (uint8_t)((o->gcbits & ~(TKI_WHITES | TKI_BLACK)) | g->currentwhite);
    }
    return n * WHITENWORK;
}

#define MARKBATCH 1024

/* One unit of collector work; returns its size. */
static size_t singlestep(tk_State *L)
{
    tki_Global *g = L->g;
    switch (g->gcstate) {
    case TKI_GCPAUSE:
        /* The gray lists keep what the barriers marked since the last
           cycle. A major cycle traces from the roots alone: what the lists
           hold turns white again first, in steps, so only the reachable
           survives. */
        g->weak = g->gcpartial = NULL;
        g->gcstate = TKI_GCMARK;
        g->gcremarked = 0;
        if (g->gcnominor)
            g->gcminor = 0;
        if (g->embeddergc)
            g->embeddergc(&g->mainthread, NULL);
        g->gcmajormark = !g->gcminor;
        if (!g->gcminor) {
            g->gcwhitening = 1;
            return whitenstep(g);
        }
        return markroots(g, 0);
    case TKI_GCMARK:
        if (g->gcwhitening)
            return whitenstep(g);
        {
            size_t w = 0;
            if (g->gray || g->gcpartial) {
                /* Gray objects in a batch, so the step loop's overhead is
                   paid per kilobyte of marking, not per object. */
                do
                    w += propagateone(g);
                while ((g->gray || g->gcpartial) && w < MARKBATCH);
                g->gcremarkwork += w;
                /* A batch that empties the list goes on to what follows:
                   a program graying one object per step through a barrier
                   would otherwise keep every step from seeing it empty. */
                if (g->gray || g->gcpartial)
                    return w;
            }
            /* Objects made while marking and reachable only from the stack
               are marked here, in steps, so the atomic phase finds few. */
            if (!g->gcremarked || (g->gcremarked < MAXREMARK && g->gcremarkwork > REMARKWORK)) {
                /* Again while the last one led to much marking (objects
                   made during marking and kept from the stack), so the
                   atomic phase is short. */
                g->gcremarked++;
                g->gcremarkwork = 0;
                return w + markroots(g, 1);
            }
            return w + atomic(L);
        }
    default:
        if (g->sweeppos) {
            /* A page made since may have been linked in front of the one
               half swept; it holds only new objects. */
            while (*g->sweeppage != g->sweepcur)
                g->sweeppage = &(*g->sweeppage)->gcnext;
        }
        if (*g->sweeppage)
            return sweeppage(g, *g->sweeppage);
        if (g->sweeplarge)
            return sweeplarge(g, g->sweeplarge);
        /* A sparse intern table is halved, a piece per step, so no step
           rehashes it whole. */
        if (g->strt.merged || (g->strt.count < (g->strt.mask + 1) / 4 && g->strt.mask + 1 > STRTMIN)) {
            if (!tki_strtshrinkstep(g, SHRINKCHUNK))
                return SHRINKCHUNK * 64;
        }
        endcycle(L);
        return 0;
    }
}


/* After a cycle, the next one starts when a nursery's worth more is
   allocated (docs/internals/gc.md), and never below the floor of C89. Within a
   cycle, the next step comes after stepsize more bytes, less the debt this
   step left unpaid, so a step that hit its limit is followed by another at
   the next safe point. */
/* The step size: the configured one, or more on a large heap, so a large
   heap takes fewer steps (docs/internals/gc.md). */
static size_t stepsize(const tki_Global *g)
{
    size_t s = g->gcestimate / 1024;
    return s > g->gcstepsize ? s : g->gcstepsize;
}

static void setthreshold(tki_Global *g, size_t unpaid)
{
    if (g->gcstate == TKI_GCPAUSE) {
        size_t nursery = g->gcestimate / TKI_GCNURSERYDIV;
        if (nursery < TKI_GCNURSERY)
            nursery = TKI_GCNURSERY;
        /* A major cycle the old generation's growth made due starts at
           once; one that follows a minor cycle that kept most of its
           nursery (the live heap is growing, so minor cycles would mark
           what survives anyway) waits for the heap to grow by the
           growth goal, as an incremental cycle. */
        if (!g->gcminor)
            nursery = g->gcbignursery ? percent(g->gcestimate, TKI_GCGROWGOAL - 100) : g->gcstepsize;
        g->gcnursery = nursery;
        g->gcthreshold = g->totalbytes + nursery;
        if (g->gcthreshold < TKI_GCMINHEAP)
            g->gcthreshold = TKI_GCMINHEAP;
    } else {
        size_t t = g->totalbytes + stepsize(g);
        g->gcthreshold = t > unpaid ? t - unpaid : 0;
    }
}

/* Works until the budget is spent or the cycle ends (then returns 1). The
   work pays work * 100 / stepmul bytes of the debt. */
static int dostep(tk_State *L, size_t budget, size_t debt)
{
    tki_Global *g = L->g;
    size_t work = 0;
    int ended = 0;
    if (g->cb.interrupt)
        g->cb.interrupt(L, g->gcstate);
    do {
        int start = g->gcstate, remarked = g->gcremarked;
        work += singlestep(L);
        if (g->gcstate == TKI_GCPAUSE) {
            ended = 1;
            break;
        }
        /* Each phase ends its step: the first marks the roots, a remark
           scans the stack, and the atomic phase is the longest piece of
           work; each runs on a cold cache, and nothing added to it lengthens
           the pause. */
        if (start != g->gcstate || remarked != g->gcremarked)
            break;
    } while (work < budget);
    {
        size_t paid = g->gcstepmul ? work / g->gcstepmul * 100 : debt;
        setthreshold(g, debt > paid ? debt - paid : 0);
    }
    if (g->cb.interrupt)
        g->cb.interrupt(L, g->gcstate);
    return ended;
}

void tki_gcstep(tk_State *L)
{
    tki_Global *g = L->g;
    /* The debt: bytes allocated since the step was due, plus the step. */
    size_t debt = g->totalbytes - g->gcthreshold + stepsize(g);
    size_t budget = percent(debt, g->gcstepmul);
    /* A step does at most TKI_GCMAXSTEP steps' worth of work; the rest of
       the debt is paid by the following ones (docs/internals/gc.md). */
    size_t limit = percent(stepsize(g), TKI_GCSTEPCAP) * TKI_GCMAXSTEP;
#ifdef TORK_ASSERT
    if (g->gcstress) {
        tki_fullgc(L);
        return;
    }
#endif
    (void)dostep(L, budget < limit || limit == 0 ? budget : limit, debt);
}

int tki_gcstepn(tk_State *L, size_t work)
{
    return dostep(L, work, 0);
}

void tki_fullgc(tk_State *L)
{
    tki_Global *g = L->g;
    if (g->cb.interrupt)
        g->cb.interrupt(L, g->gcstate);
    /* The cycle in progress ends, then a major one runs. */
    while (g->gcstate != TKI_GCPAUSE)
        (void)singlestep(L);
    g->gcminor = 0;
    do
        (void)singlestep(L);
    while (g->gcstate != TKI_GCPAUSE);
    shrinkbuffers(L, 1);
    tki_releaseempty(g);
    setthreshold(g, 0);
    if (g->cb.interrupt)
        g->cb.interrupt(L, g->gcstate);
}

/* After tk_openlibs (docs/internals/gc.md): what exists is old, full pages
   leave the minor sweeps, and the next cycle is a minor one. */
void tki_gctenure(tk_State *L)
{
    tki_Global *g = L->g;
    tki_Page *p;
    tki_Large *b;
    if (g->gcstate != TKI_GCPAUSE)
        return;
    for (p = g->allpages; p; p = p->gcnext) {
        char *s = (char *)p + TKI_PAGEDATA, *end = (char *)p + p->top;
        for (; s < end; s += p->slotsize) {
            tki_Obj *o = (tki_Obj *)(void *)s;
            if (o->kind != 0)
                o->gcbits |= TKI_OLD;
        }
        if (tki_pagefull(p))
            p->flags &= (uint8_t)~TKI_PG_YOUNG;
    }
    for (b = g->large; b; b = b->next)
        ((tki_Obj *)(b + 1))->gcbits |= TKI_OLD;
    g->gcmajorbase = g->gcprevlive = g->totalbytes;
    g->gcnursery = TKI_GCNURSERY;
    g->gcminor = 1;
}

void tki_freeall(tki_Global *g)
{
    tki_Page *p = g->allpages;
    while (p) {
        tki_Page *next = p->gcnext;
        char *s = (char *)p + TKI_PAGEDATA, *end = (char *)p + p->top;
        for (; s < end; s += p->slotsize) {
            tki_Obj *o = (tki_Obj *)(void *)s;
            if (o->kind != 0) {
                freeparts(g, o, 1);
                if (g->cb.onfree)
                    tki_freed(g, o);
                tki_freeslot(g, p, o);
            }
        }
        tki_freepage(g, p);
        p = next;
    }
    g->allpages = NULL;
    while (g->large) {
        tki_Obj *o = (tki_Obj *)(g->large + 1);
        freeparts(g, o, 1);
        tki_freelarge(g, o, objsize(o));
    }
    tki_strtfree(g);
    tki_free(g, g->sbuf, g->sbufcap, 0);
    g->sbuf = NULL;
    g->sbufcap = g->sbuflen = 0;
    tki_freeblockpages(g);
}

/* ---- Finalizers (docs/internals/gc.md). ---- */

/* In the atomic phase: registered instances left unmarked move to the
   pending list and are marked, with all they reach, so they live until
   their finalizer has run. A minor cycle judges young ones only. The VM
   runs them at its next interrupt check (docs/internals/gc.md). */
TKI_NOINLINE static size_t separatefin(tki_Global *g, size_t *bytes)
{
    uint32_t i, j = 0, moved = 0;
    const tki_Table *strongmt = NULL; /* the last metatable found to have no __mode */
    for (i = 0; i < g->nfin; i++) {
        tki_Obj *o = g->fin[i];
        if (tki_iswhite(o) && !(g->gcminor && tki_isold(o))) {
            tki_Table *t = (tki_Table *)o;
            uint32_t n = t->asize + tki_nodecap(t);
            g->pend[g->npend++] = o;
            /* Its contents are marked here, without the gray list; the
               instances of a type usually share their metatable. */
            if (t->meta != strongmt) {
                int wk, wv, shrink;
                tablemode(g, t, &wk, &wv, &shrink);
                if (wk || wv || n > CHUNK) {
                    markobj(g, o);
                    goto next;
                }
                strongmt = t->meta;
            } else if (n > CHUNK) {
                markobj(g, o);
                goto next;
            }
            traversed(g, o);
            if (t->meta && tki_needsmark(g, &t->meta->h))
                markobj(g, &t->meta->h);
            if (t->asize == 0 && !tki_isdummy(t))
                marknodes(g, t);
            else
                markslots(g, t, 0, n);
        next:
            *bytes += sizeof(tki_Table) + t->asize * sizeof(tk_Value) + tki_nodecap(t) * sizeof(tki_Node);
            moved++;
        } else {
            g->fin[j++] = o;
        }
    }
    g->nfin = j;
    if (moved)
        tki_intset(g, TKI_INT_FIN);
    return moved * sizeof(tki_Obj *) + i * sizeof(tki_Obj *);
}

void tki_addfinalizer(tk_State *L, tki_Obj *o)
{
    tki_Global *g = L->g;
    uint32_t live = g->npend - g->pendhead;
    if (g->pendhead) {
        /* The pending list's finished part is reused. */
        memmove(g->pend, g->pend + g->pendhead, live * sizeof(tki_Obj *));
        g->npend = live;
        g->pendhead = 0;
    }
    if (g->nfin == g->capfin) {
        uint32_t n = g->capfin ? g->capfin * 2 : 16;
        g->fin = (tki_Obj **)tki_realloc(L, g->fin, g->capfin * sizeof(tki_Obj *), n * sizeof(tki_Obj *), 0);
        g->capfin = n;
    }
    if (g->nfin + 1 + g->npend > g->cappend) {
        uint32_t n = g->cappend ? g->cappend * 2 : 16;
        while (n < g->nfin + 1 + g->npend)
            n *= 2;
        g->pend = (tki_Obj **)tki_realloc(L, g->pend, g->cappend * sizeof(tki_Obj *), n * sizeof(tki_Obj *), 0);
        g->cappend = n;
    }
    g->fin[g->nfin++] = o;
}

typedef struct FinBatch {
    double t0, budget;
} FinBatch;

/* Calls the pending finalizers in turn on the finalizer thread, in one
   protected region: an error ends the batch at the instance that raised
   it, and the caller starts the next. Each instance is on the thread's
   stack, a root, while its finalizer runs. */
static void finbatch(tk_State *F, void *ud)
{
    FinBatch *b = (FinBatch *)ud;
    tki_Global *g = F->g;
    while (g->pendhead < g->npend) {
        tki_Obj *o = g->pend[g->pendhead];
        tki_Table *mt = ((tki_Table *)o)->meta;
        const tk_Value *fn = mt ? tki_tgetstr(mt, g->deinitname) : &tki_nilvalue;
        if (fn->tag == TKI_TFUNCTION) {
            tki_checkstack(F, 2);
            F->top[0] = *fn;
            tki_settab(F->top + 1, o);
            F->top += 2;
            g->pendhead++;
            tki_call(F, F->top - 2, 0);
            F->top = F->stack + F->ci->base;
        } else {
            g->pendhead++;
        }
        if (b->budget > 0 && tk_clock(F) - b->t0 >= b->budget)
            return;
    }
}

/* After an error in a finalizer: the thread back to its base frame. */
static void finreset(tk_State *F)
{
    tki_closeupvals(F, F->stack);
    F->ci = F->frames;
    F->top = F->stack + F->ci->base;
    F->nhandlers = 0;
    F->nccalls = F->baseccalls = 0;
    F->status = TK_OK;
}

TKI_NOINLINE TKI_COLD static void runfinerror(tk_State *F, void *ud)
{
    int status = *(int *)ud;
    tki_Global *g = F->g;
    tk_Value err = tki_errvalue(F, status);
    finreset(F);
    if (tki_isnil(&g->finerror)) {
        if (err.tag == TKI_TSTRING)
            fprintf(stderr, "finalizer error: %s\n", tki_strdata(tki_strv(&err)));
        else if (err.tag == TKI_TNUMBER)
            fprintf(stderr, "finalizer error: %.14g\n", err.u.num);
        else if (err.tag == TKI_TINTEGER)
            fprintf(stderr, "finalizer error: %lld\n", (long long)err.u.i64);
        else
            fprintf(stderr, "finalizer error: (error object is not a string)\n");
        fflush(stderr);
        return;
    }
    tki_checkstack(F, 2);
    *F->top++ = g->finerror;
    *F->top++ = err;
    tki_call(F, F->top - 2, 0);
}

/* The error to the handler, whose own errors are dropped; returns the
   handler's status, so an abort there stops the run (docs/internals/gc.md). */
TKI_COLD static int finerror(tk_State *F, int status)
{
    int hs = tki_protect(F, runfinerror, &status);
    finreset(F);
    return hs;
}

int tki_runfinalizers(tk_State *L, double budget)
{
    tki_Global *g = L->g;
    FinBatch b;
    b.budget = budget;
    b.t0 = budget > 0 ? tk_clock(L) : 0;
    if (g->finrunning)
        return (int)(g->npend - g->pendhead);
    if (g->npend == g->pendhead)
        return 0;
    if (g->finthread == NULL) {
        tki_checkstack(L, 1);
        g->finthread = tki_newthread(L);
        L->top--;
        if (g->cb.userfinalizer)
            g->cb.userfinalizer(L, g->finthread);
    }
    g->finrunning = 1;
    /* Called without a resume, it is marked running, so the atomic phase
       rescans its stack (docs/internals/gc.md). */
    g->finthread->active = 1;
    tki_threadbarrier(g->finthread);
    while (g->pendhead < g->npend) {
        int status = tki_protect(g->finthread, finbatch, &b);
        if (status == TK_ERRABORT) {
            finreset(g->finthread);
            break; /* the rest stay pending */
        }
        if (status != TK_OK && finerror(g->finthread, status) == TK_ERRABORT)
            break;
        if (budget > 0 && tk_clock(L) - b.t0 >= budget)
            break;
    }
    g->finthread->active = 0;
    if (g->pendhead == g->npend)
        g->npend = g->pendhead = 0;
    g->finrunning = 0;
    return (int)(g->npend - g->pendhead);
}

/* tk_close: the pending finalizers, then those of every registered
   instance, then whatever those registered (docs/internals/gc.md). */
static void runall(tk_State *L, void *ud)
{
    (void)ud;
    (void)tki_runfinalizers(L, 0);
}

void tki_closefinalizers(tk_State *L)
{
    tki_Global *g = L->g;
    int rounds;
    g->gcstopped = 1;
    for (rounds = 0; rounds < 100 && (g->nfin || g->npend > g->pendhead); rounds++) {
        uint32_t i;
        if (g->pendhead) {
            memmove(g->pend, g->pend + g->pendhead, (g->npend - g->pendhead) * sizeof(tki_Obj *));
            g->npend -= g->pendhead;
            g->pendhead = 0;
        }
        for (i = 0; i < g->nfin; i++)
            g->pend[g->npend++] = g->fin[i];
        g->nfin = 0;
        g->finrunning = 0;
        if (tki_protect(L, runall, NULL) != TK_OK)
            break;
    }
    tki_free(g, g->fin, g->capfin * sizeof(tki_Obj *), 0);
    tki_free(g, g->pend, g->cappend * sizeof(tki_Obj *), 0);
    g->fin = g->pend = NULL;
    g->nfin = g->capfin = g->npend = g->cappend = g->pendhead = 0;
}

/* ---- Heap dump (docs/embedding/c-api.md): JSON, written in pieces. Pointers go
   through tk_encodepointer. ---- */

typedef struct Dump {
    tk_State *L;
    void *ctx;
    tk_HeapWriter w;
    int first;      /* no reference written yet in the current list */
} Dump;

TKI_COLD static void dput(Dump *d, const char *fmt, ...)
{
    char buf[128];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > 0)
        d->w(d->ctx, buf, (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1);
}

TKI_NOINLINE TKI_COLD static void dstr(Dump *d, const char *s, size_t n)
{
    size_t i;
    d->w(d->ctx, "\"", 1);
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') {
            char esc[2];
            esc[0] = '\\';
            esc[1] = (char)c;
            d->w(d->ctx, esc, 2);
        } else if (c < 0x20) {
            dput(d, "\\u%04x", c);
        } else {
            d->w(d->ctx, (const char *)&s[i], 1);
        }
    }
    d->w(d->ctx, "\"", 1);
}

TKI_COLD static void dref(Dump *d, const void *o)
{
    if (o == NULL)
        return;
    dput(d, "%s\"%llx\"", d->first ? "" : ",", (unsigned long long)tk_encodepointer(d->L, (uintptr_t)o));
    d->first = 0;
}

static void drefv(Dump *d, const tk_Value *v)
{
    if (tki_iscollectable(v))
        dref(d, v->u.obj);
}

TKI_COLD static void dumpobj(Dump *d, const tki_Obj *o)
{
    size_t size = objsize(o);
    uint32_t i;
    switch (o->kind) {
    case TKI_TTABLE: {
        const tki_Table *t = (const tki_Table *)o;
        size += tki_arrayslots(t) * sizeof(tk_Value) + tki_nodecap(t) * sizeof(tki_Node);
        break;
    }
    case TKI_TPROTO: {
        const tki_Proto *p = (const tki_Proto *)o;
        size += p->blocksize;
        break;
    }
    case TKI_TTHREAD:
        size += ((const tk_State *)o)->stacksize * sizeof(tk_Value);
        break;
    default:
        break;
    }
    dput(d, "\"%llx\":{\"type\":\"%s\",\"cat\":%d,\"size\":%llu,\"refs\":[",
         (unsigned long long)tk_encodepointer(d->L, (uintptr_t)o), tki_typenames[o->kind], o->memcat,
         (unsigned long long)size);
    d->first = 1;
    switch (o->kind) {
    case TKI_TTABLE: {
        const tki_Table *t = (const tki_Table *)o;
        dref(d, t->meta);
        for (i = 0; i < tki_arrayslots(t); i++)
            drefv(d, &t->array[i]);
        for (i = 0; i < tki_nodecap(t); i++) {
            const tki_Node *n = &t->nodes[i];
            if (tki_isnil(&n->val))
                continue;
            if (tki_keytag(&n->key) >= TKI_TSTRING && tki_keytag(&n->key) < TKI_TPROTO)
                dref(d, n->key.u.obj);
            drefv(d, &n->val);
        }
        break;
    }
    case TKI_TFUNCTION: {
        const tki_Closure *cl = (const tki_Closure *)o;
        dref(d, cl->env);
        if (cl->isc) {
            for (i = 0; i < cl->nupvals; i++)
                drefv(d, &((const tki_CClosure *)cl)->up[i]);
        } else {
            dref(d, ((const tki_LClosure *)cl)->p);
            for (i = 0; i < cl->nupvals; i++)
                drefv(d, &((const tki_LClosure *)cl)->up[i]);
        }
        break;
    }
    case TKI_TPROTO: {
        const tki_Proto *p = (const tki_Proto *)o;
        for (i = 0; i < p->nk; i++)
            drefv(d, &p->k[i]);
        for (i = 0; i < p->nchild; i++)
            dref(d, p->child[i]);
        dref(d, p->name);
        dref(d, p->source);
        break;
    }
    case TKI_TTHREAD: {
        const tk_State *T = (const tk_State *)o;
        const tk_Value *v;
        for (v = T->stack; v < T->top; v++)
            drefv(d, v);
        dref(d, T->gt);
        break;
    }
    case TKI_TUSERDATA:
        dref(d, ((const tki_Udata *)o)->meta);
        break;
    case TKI_TUPVAL: {
        const tki_Upval *uv = (const tki_Upval *)o;
        if (tki_upisopen(uv))
            dref(d, uv->u.open.thread);
        else
            drefv(d, &uv->u.value);
        break;
    }
    default:
        break;
    }
    dput(d, "]}");
}

TKI_COLD void tk_heapdump(tk_State *L, void *ctx, tk_HeapWriter writer, const char *(*category)(tk_State *L, uint8_t memcat))
{
    tki_Global *g = L->g;
    const tki_Page *p;
    const tki_Large *lg;
    Dump d;
    int c, first = 1;
    d.L = L;
    d.ctx = ctx;
    d.w = writer;
    dput(&d, "{\"objects\":{");
    dumpobj(&d, &g->mainthread.h);
    for (p = g->allpages; p; p = p->gcnext) {
        const char *s = (const char *)p + TKI_PAGEDATA, *end = (const char *)p + p->top;
        for (; s < end; s += p->slotsize) {
            const tki_Obj *o = (const tki_Obj *)(const void *)s;
            if (o->kind != 0) {
                dput(&d, ",");
                dumpobj(&d, o);
            }
        }
    }
    for (lg = g->large; lg; lg = lg->next) {
        dput(&d, ",");
        dumpobj(&d, (const tki_Obj *)(const void *)(lg + 1));
    }
    dput(&d, "},\"roots\":{\"mainthread\":\"%llx\",\"registry\":\"%llx\",\"globals\":\"%llx\"},",
         (unsigned long long)tk_encodepointer(L, (uintptr_t)&g->mainthread),
         (unsigned long long)tk_encodepointer(L, (uintptr_t)g->registry.u.obj),
         (unsigned long long)tk_encodepointer(L, (uintptr_t)g->mainthread.gt));
    dput(&d, "\"stats\":{\"size\":%llu,\"categories\":{", (unsigned long long)g->totalbytes);
    for (c = 0; c < TK_MEMCATS; c++) {
        const char *name;
        if (g->memcatbytes[c] == 0)
            continue;
        name = category ? category(L, (uint8_t)c) : NULL;
        dput(&d, "%s\"%d\":{\"name\":", first ? "" : ",", c);
        dstr(&d, name ? name : "", name ? strlen(name) : 0);
        dput(&d, ",\"size\":%llu}", (unsigned long long)g->memcatbytes[c]);
        first = 0;
    }
    dput(&d, "}}}");
}

/* ---- Single-stepping (docs/embedding/c-api.md): BREAK over every prototype. ---- */

void tki_stepall(tk_State *L, int on)
{
    tki_Global *g = L->g;
    tki_Page *p;
    tki_Large *lg;
    for (p = g->allpages; p; p = p->gcnext) {
        char *s = (char *)p + TKI_PAGEDATA, *end = (char *)p + p->top;
        for (; s < end; s += p->slotsize)
            if (((tki_Obj *)(void *)s)->kind == TKI_TPROTO)
                tki_stepproto(L, (tki_Proto *)(void *)s, on);
    }
    for (lg = g->large; lg; lg = lg->next)
        if (((tki_Obj *)(void *)(lg + 1))->kind == TKI_TPROTO)
            tki_stepproto(L, (tki_Proto *)(void *)(lg + 1), on);
}
