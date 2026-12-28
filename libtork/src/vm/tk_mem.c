/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Paged small-object allocator and host memory (docs/internals/values.md).
*/
#include "tk_mem.h"

/* Size classes: fine enough in every range that internal waste stays
   low (docs/internals/values.md). Tuning data, not a format. */
const uint16_t tki_classsize[TKI_NCLASSES] = {
    16, 24, 32, 40, 48, 56, 64, 72, 80, 88, 96, 104, 112, 120, 128,
    144, 160, 176, 192, 208, 224, 240, 256,
    288, 320, 352, 384, 416, 448, 480, 512,
    576, 640, 704, 768, 832, 896, 960, 1024
};

/* Class for a size, indexed by (size + 7) / 8. */
const uint8_t tki_classof[TKI_MAXSMALL / 8 + 1] = {
    0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 15, 16, 16,
    17, 17, 18, 18, 19, 19, 20, 20, 21, 21, 22, 22, 23, 23, 23, 23, 24, 24,
    24, 24, 25, 25, 25, 25, 26, 26, 26, 26, 27, 27, 27, 27, 28, 28, 28, 28,
    29, 29, 29, 29, 30, 30, 30, 30, 31, 31, 31, 31, 31, 31, 31, 31, 32, 32,
    32, 32, 32, 32, 32, 32, 33, 33, 33, 33, 33, 33, 33, 33, 34, 34, 34, 34,
    34, 34, 34, 34, 35, 35, 35, 35, 35, 35, 35, 35, 36, 36, 36, 36, 36, 36,
    36, 36, 37, 37, 37, 37, 37, 37, 37, 37, 38, 38, 38, 38, 38, 38, 38, 38
};

/* Every host call goes through here: it applies the heap limit and raises
   TK_ERRMEM on failure, leaving the old block untouched. */
static void *hosttry(tki_Global *g, void *p, size_t osize, size_t nsize)
{
    void *r;
    if (nsize > osize && g->heaplimit != 0) {
        size_t base = g->hostbytes - osize;
        if (base > g->heaplimit || nsize > g->heaplimit - base)
            return NULL;
    }
    r = g->alloc(g->ud, p, osize, nsize);
    if (r != NULL)
        g->hostbytes = g->hostbytes - osize + nsize;
    return r;
}

/* hosttry for memory holding objects: the cage's when one is set. */
static void *cagetry(tki_Global *g, size_t nsize, int type)
{
    void *r;
    if (g->cagealloc == NULL)
        return hosttry(g, NULL, 0, nsize);
    if (g->heaplimit != 0 && (g->hostbytes > g->heaplimit || nsize > g->heaplimit - g->hostbytes))
        return NULL;
    r = g->cagealloc(g->cageud, NULL, 0, nsize, type);
    if (r != NULL)
        g->hostbytes += nsize;
    return r;
}

static void cagefree(tki_Global *g, void *p, size_t size, int type)
{
    g->cagealloc(g->cageud, p, size, 0, type);
    g->hostbytes -= size;
}

void tk_setmemorycage(tk_State *L, tk_CageAlloc alloc, void *ud)
{
    tki_assert(L->g->large == NULL);
    L->g->cagealloc = alloc;
    L->g->cageud = ud;
}

static void *hostrealloc(tk_State *L, void *p, size_t osize, size_t nsize)
{
    void *r = hosttry(L->g, p, osize, nsize);
    if (tki_unlikely(r == NULL))
        tki_throw(L, TK_ERRMEM);
    return r;
}

static void hostfree(tki_Global *g, void *p, size_t size)
{
    g->alloc(g->ud, p, size, 0);
    g->hostbytes -= size;
}

/* The fast paths' head follows the list's head unless armed. */
static void syncfast(tki_Global *g, tki_PageList *pl)
{
    tki_Page *h = g->hooksarmed ? NULL : pl->head;
    if (pl >= g->pages && pl < g->pages + TKI_NCLASSES)
        g->fast[pl - g->pages] = h;
    else
        g->bfast[pl - g->bpages] = h;
}

static void unlinkpage(tki_Global *g, tki_PageList *pl, tki_Page *p)
{
    if (p->prev) p->prev->next = p->next; else pl->head = p->next;
    if (p->next) p->next->prev = p->prev; else pl->tail = p->prev;
    syncfast(g, pl);
}

static void pushfront(tki_Global *g, tki_PageList *pl, tki_Page *p)
{
    p->prev = NULL;
    p->next = pl->head;
    if (pl->head) pl->head->prev = p; else pl->tail = p;
    pl->head = p;
    syncfast(g, pl);
}

TKI_COLD void tki_armhooks(tki_Global *g, int on)
{
    int c;
    g->hooksarmed = (uint8_t)on;
    for (c = 0; c < TKI_NCLASSES; c++) {
        syncfast(g, &g->pages[c]);
        syncfast(g, &g->bpages[c]);
    }
}

/* A list keeps the pages with room first; only the head may be full (until
   the next allocation sends it to the tail). A page that gets room moves to
   the front, and a full head goes to the tail first, so it never ends up
   ahead of pages with room. */
void tki_pagetofront(tki_Global *g, tki_PageList *pl, tki_Page *p)
{
    tki_Page *h = pl->head;
    if (h == p)
        return;
    unlinkpage(g, pl, p);
    if (h != NULL && h != pl->tail && tki_pagefull(h)) {
        unlinkpage(g, pl, h);
        h->next = NULL;
        h->prev = pl->tail;
        pl->tail->next = h;
        pl->tail = h;
    }
    pushfront(g, pl, p);
}

/* A slot from a page list: the head's free list or top, else another page.
   A full head moves to the tail; if the next page is full too, every page
   is full and a new one is made; a new object page also goes on
   g->allpages for the sweep. extra is 0 for object pages. try: return NULL
   instead of raising. */
static char *takeslot(tk_State *L, tki_Global *g, tki_PageList *pl, int sclass, int extra, int try,
                      tki_Page **pp)
{
    tki_Page *p = pl->head;
    char *o;
    if (p != NULL && (p->freelist != NULL || p->top + p->slotsize <= tki_pagesize(p))) {
        /* The head has room: an armed list's fast path was skipped. */
        *pp = p;
        goto take;
    }
    if (p != NULL && p != pl->tail) {
        unlinkpage(g, pl, p);
        p->prev = pl->tail;
        p->next = NULL;
        pl->tail->next = p;
        pl->tail = p;
        p = pl->head;
    }
    if (p == NULL || tki_pagefull(p)) {
        uint32_t psize = (uint32_t)tki_pagesizeof(sclass);
        /* Only a class's first page ever is small (docs/internals/values.md). */
        uint64_t *used = extra ? &g->blkclassused : &g->objclassused;
        int small = pl->head == NULL && !(*used >> sclass & 1);
        *used |= (uint64_t)1 << sclass;
        if (small)
            psize = (uint32_t)tki_smallpage(psize);
        if (extra == 0 && g->cagealloc) {
            p = (tki_Page *)cagetry(g, psize, TK_TNONE);
            if (p == NULL && !try)
                tki_throw(L, TK_ERRMEM);
        } else {
            p = (tki_Page *)(try ? hosttry(g, NULL, 0, psize) : hostrealloc(L, NULL, 0, psize));
        }
        if (p == NULL)
            return NULL;
        p->prev = NULL;
        p->next = pl->head;
        if (pl->head) pl->head->prev = p; else pl->tail = p;
        pl->head = p;
        syncfast(g, pl);
        p->freelist = NULL;
        p->top = TKI_PAGEDATA;
        p->live = 0;
        p->slotsize = (uint16_t)(tki_classsize[sclass] + extra);
        p->sclass = (uint8_t)sclass;
        /* A new object page may receive young objects (docs/internals/gc.md). */
        p->flags = (uint8_t)((small ? TKI_PG_SMALL : 0) | (extra == 0 ? TKI_PG_YOUNG : 0) |
                             (extra == 0 && g->cagealloc ? TKI_PG_CAGED : 0));
        if (extra == 0) {
            p->gcnext = g->allpages;
            g->allpages = p;
        } else {
            p->gcnext = NULL;
        }
        tki_poison((char *)p + TKI_PAGEDATA, psize - TKI_PAGEDATA);
    }
take:
    if (p->freelist != NULL) {
        o = p->freelist;
        memcpy(&p->freelist, o + TKI_LINKOFF, sizeof(char *));
    } else {
        o = (char *)p + p->top;
        p->top += p->slotsize;
    }
    tki_unpoison(o, p->slotsize);
    p->live++;
    *pp = p;
    return o;
}

/* Slow path of tki_newobj. */
tki_Obj *tki_newslot(tk_State *L, int sclass, int kind)
{
    tki_Global *g = L->g;
    tki_Page *p;
    tki_Obj *o = (tki_Obj *)(void *)takeslot(L, g, &g->pages[sclass], sclass, 0, 0, &p);
    size_t sz = tki_classsize[sclass];
    g->totalbytes += sz;
    g->memcatbytes[L->memcat] += sz;
    o->kind = (uint8_t)kind;
    o->gcbits = g->currentwhite;
    o->sclass = (uint8_t)sclass;
    o->memcat = L->memcat;
    /* A userdata reports once its tag is set (tki_newudata). */
    if (tki_unlikely(g->cb.onallocate != NULL) && kind != TKI_TUSERDATA)
        tki_allocated(L, o, 0, sz, L->memcat, kind, 0);
    return o;
}

tki_Obj *tki_newlarge(tk_State *L, size_t size, int kind)
{
    tki_Global *g = L->g;
    tki_Large *b;
    tki_Obj *o;
    if (size > SIZE_MAX - sizeof(tki_Large))
        tki_throw(L, TK_ERRMEM);
    b = (tki_Large *)(g->cagealloc ? cagetry(g, sizeof(tki_Large) + size, kind)
                                   : hostrealloc(L, NULL, 0, sizeof(tki_Large) + size));
    if (b == NULL)
        tki_throw(L, TK_ERRMEM);
    o = (tki_Obj *)(b + 1);
    b->prev = NULL;
    b->next = g->large;
    if (g->large) g->large->prev = b;
    g->large = b;
    g->totalbytes += size;
    g->memcatbytes[L->memcat] += size;
    o->kind = (uint8_t)kind;
    o->gcbits = g->currentwhite;
    o->sclass = TKI_LARGE;
    o->memcat = L->memcat;
    if (tki_unlikely(g->cb.onallocate != NULL) && kind != TKI_TUSERDATA)
        tki_allocated(L, o, 0, size, L->memcat, kind, 0);
    return o;
}

void tki_allocated(tk_State *L, void *block, size_t osize, size_t nsize, int memcat, int type, int tag)
{
    L->g->cb.onallocate(L, block, osize, nsize, (uint8_t)memcat, type, tag);
}

void tki_freed(tki_Global *g, void *block)
{
    g->cb.onfree(&g->mainthread, block);
}

void tki_freelarge(tki_Global *g, tki_Obj *o, size_t size)
{
    tki_Large *b = tki_largeof(o);
    if (tki_unlikely(g->cb.onfree != NULL))
        tki_freed(g, o);
    if (b->prev) b->prev->next = b->next; else g->large = b->next;
    if (b->next) b->next->prev = b->prev;
    g->totalbytes -= size;
    g->memcatbytes[o->memcat] -= size;
    if (g->cagealloc) /* every large object is caged once a cage is set */
        cagefree(g, b, sizeof(tki_Large) + size, o->kind);
    else
        hostfree(g, b, sizeof(tki_Large) + size);
}

static void releasepage(tki_Global *g, tki_PageList *pl, tki_Page *p)
{
    tki_unpoison(p, tki_pagesize(p));
    unlinkpage(g, pl, p);
    if (p->flags & TKI_PG_CAGED)
        cagefree(g, p, tki_pagesize(p), TK_TNONE);
    else
        hostfree(g, p, tki_pagesize(p));
}

void tki_freepage(tki_Global *g, tki_Page *p)
{
    releasepage(g, &g->pages[p->sclass], p);
}

/* ---- Non-GC memory (docs/internals/values.md): up to TKI_MAXSMALL bytes in block
   pages, each block after a pointer to its page; larger ones from the
   host. ---- */

#define BLOCKHDR TKI_BLOCKHDR
#define isblock(size) tki_isblock(size)
#define blockclass(size) (tki_classof[((size) + 7) >> 3])

/* A class with no page yet, or whose one page is full, takes a free slot
   of a larger class, up to twice its size, so its first block, and the
   first after its first page, costs no page (docs/internals/values.md). The
   block records its page, so it is freed there. */
static char *borrowslot(tki_Global *g, int c, tki_Page **pp)
{
    int b;
    for (b = c + 1; b < TKI_NCLASSES && tki_classsize[b] <= 2 * tki_classsize[c]; b++) {
        tki_Page *p = g->bpages[b].head;
        char *s;
        if (p == NULL)
            continue;
        if (p->freelist != NULL) {
            s = p->freelist;
            memcpy(&p->freelist, s + TKI_LINKOFF, sizeof(char *));
        } else if (p->top + p->slotsize <= tki_pagesize(p)) {
            s = (char *)p + p->top;
            p->top += p->slotsize;
        } else {
            continue;
        }
        tki_unpoison(s, p->slotsize);
        p->live++;
        *pp = p;
        return s;
    }
    return NULL;
}

static void *newblock(tk_State *L, tki_Global *g, size_t size, int memcat, int try)
{
    int c = blockclass(size);
    tki_PageList *pl = &g->bpages[c];
    tki_Page *p = g->bfast[c];
    char *s;
    if (tki_likely(p != NULL && p->freelist != NULL)) {
        s = p->freelist;
        memcpy(&p->freelist, s + TKI_LINKOFF, sizeof(char *));
        tki_unpoison(s, p->slotsize);
        p->live++;
    } else if (tki_likely(p != NULL && p->top + p->slotsize <= tki_pagesize(p))) {
        s = (char *)p + p->top;
        tki_unpoison(s, p->slotsize);
        p->top += p->slotsize;
        p->live++;
    } else {
        p = pl->head;
        /* A class with no page, or whose one page is full, takes a free
           slot of a larger class before a page (docs/internals/values.md). */
        if ((p != NULL && (p->next != NULL || !tki_pagefull(p))) || (s = borrowslot(g, c, &p)) == NULL) {
            s = takeslot(L, g, pl, c, BLOCKHDR, try, &p);
            if (s == NULL)
                return NULL;
        }
        memcpy(s, &p, sizeof p);
        g->totalbytes += p->slotsize;
        g->memcatbytes[memcat] += p->slotsize;
        /* Only the slow path reports (docs/embedding/c-api.md). */
        if (tki_unlikely(g->cb.onallocate != NULL))
            tki_allocated(L ? L : &g->mainthread, s + BLOCKHDR, 0, size, memcat, TK_TNONE, 0);
        return s + BLOCKHDR;
    }
    memcpy(s, &p, sizeof p);
    g->totalbytes += p->slotsize;
    g->memcatbytes[memcat] += p->slotsize;
    return s + BLOCKHDR;
}

static void freeblock(tki_Global *g, void *ptr, int memcat)
{
    char *s = (char *)ptr - BLOCKHDR;
    tki_Page *p;
    tki_PageList *pl;
    int wasfull;
    memcpy(&p, s, sizeof p);
    pl = &g->bpages[p->sclass];
    wasfull = tki_pagefull(p);
    memcpy(s + TKI_LINKOFF, &p->freelist, sizeof(char *));
    p->freelist = s;
    p->live--;
    tki_poison(s + TKI_SLOTKEEP, p->slotsize - TKI_SLOTKEEP);
    g->totalbytes -= p->slotsize;
    g->memcatbytes[memcat] -= p->slotsize;
    /* An emptied page stays for reuse; the collector returns it if it is
       still empty a cycle later (tki_releaseidle). */
    if (wasfull)
        tki_pagetofront(g, pl, p);
}

void *tki_alloc(tk_State *L, size_t size, int memcat)
{
    tki_Global *g = L->g;
    void *p;
    if (size == 0)
        return NULL;
    if (isblock(size))
        return newblock(L, g, size, memcat, 0);
    p = hostrealloc(L, NULL, 0, size);
    g->totalbytes += size;
    g->memcatbytes[memcat] += size;
    if (tki_unlikely(g->cb.onallocate != NULL))
        tki_allocated(L, p, 0, size, memcat, TK_TNONE, 0);
    return p;
}

static void freenow(tki_Global *g, void *p, size_t size, int memcat)
{
    if (isblock(size)) {
        freeblock(g, p, memcat);
        return;
    }
    hostfree(g, p, size);
    g->totalbytes -= size;
    g->memcatbytes[memcat] -= size;
}

/* tki_free while the allocation callbacks may be set (docs/embedding/c-api.md):
   apart, so tki_free itself makes no call on its usual path. */
static TKI_NOINLINE void freehooked(tki_Global *g, void *p, size_t size, int memcat)
{
    if (g->cb.onfree != NULL)
        tki_freed(g, p);
    freenow(g, p, size, memcat);
}

void tki_free(tki_Global *g, void *p, size_t size, int memcat)
{
    if (p == NULL)
        return;
    if (tki_unlikely(g->hooksarmed)) {
        freehooked(g, p, size, memcat);
        return;
    }
    freenow(g, p, size, memcat);
}

/* Moves a block: a new one, a copy, the old one freed. NULL when the new
   one cannot be had (try). */
static void *moveblock(tk_State *L, tki_Global *g, void *p, size_t osize, size_t nsize, int memcat, int try)
{
    void *n;
    if (isblock(nsize)) {
        n = newblock(L, g, nsize, memcat, try);
    } else {
        n = try ? hosttry(g, NULL, 0, nsize) : hostrealloc(L, NULL, 0, nsize);
        if (n) {
            g->totalbytes += nsize;
            g->memcatbytes[memcat] += nsize;
            if (tki_unlikely(g->cb.onallocate != NULL))
                tki_allocated(L ? L : &g->mainthread, n, 0, nsize, memcat, TK_TNONE, 0);
        }
    }
    if (n == NULL)
        return NULL;
    if (p)
        memcpy(n, p, osize < nsize ? osize : nsize);
    tki_free(g, p, osize, memcat);
    return n;
}

static void *resize(tk_State *L, tki_Global *g, void *p, size_t osize, size_t nsize, int memcat, int try)
{
    void *r;
    if (nsize == 0) {
        tki_free(g, p, osize, memcat);
        return NULL;
    }
    if (p == NULL || osize == 0)
        return moveblock(L, g, NULL, 0, nsize, memcat, try);
    if (isblock(osize) || isblock(nsize)) {
        if (isblock(osize) && isblock(nsize) && blockclass(osize) == blockclass(nsize)) {
            if (tki_unlikely(g->cb.onallocate != NULL))
                tki_allocated(L ? L : &g->mainthread, p, osize, nsize, memcat, TK_TNONE, 0);
            return p; /* the same slot fits */
        }
        return moveblock(L, g, p, osize, nsize, memcat, try);
    }
    r = try ? hosttry(g, p, osize, nsize) : hostrealloc(L, p, osize, nsize);
    if (r != NULL) {
        g->totalbytes = g->totalbytes - osize + nsize;
        g->memcatbytes[memcat] = g->memcatbytes[memcat] - osize + nsize;
        if (tki_unlikely(g->cb.onfree != NULL) && r != p)
            tki_freed(g, p); /* the host moved it */
        if (tki_unlikely(g->cb.onallocate != NULL))
            tki_allocated(L ? L : &g->mainthread, r, r == p ? osize : 0, nsize, memcat, TK_TNONE, 0);
    }
    return r;
}

void *tki_realloc(tk_State *L, void *p, size_t osize, size_t nsize, int memcat)
{
    return resize(L, L->g, p, osize, nsize, memcat, 0);
}

void *tki_tryrealloc(tki_Global *g, void *p, size_t osize, size_t nsize, int memcat)
{
    return resize(NULL, g, p, osize, nsize, memcat, 1);
}

/* The empty page a full collection keeps in a class: none when the class
   still holds something, else one of its full-size pages if it has one. */
static tki_Page *keeper(tki_PageList *pl)
{
    tki_Page *p, *k = NULL;
    for (p = pl->head; p; p = p->next) {
        if (p->live != 0)
            return NULL;
        if (k == NULL || ((k->flags & TKI_PG_SMALL) && !(p->flags & TKI_PG_SMALL)))
            k = p;
    }
    return k;
}

/* Empty pages a full collection keeps, at most (docs/internals/values.md). */
#define KEEPBUDGET (128 * 1024)

/* For a full collection, outside any sweep: returns the empty pages, but
   keeps one per class that holds nothing, so a class used again soon does
   not start over (docs/internals/values.md), within a budget, block classes and
   then smallest classes first (docs/internals/values.md). */
void tki_releaseempty(tki_Global *g)
{
    tki_Page *keep[TKI_NCLASSES], *bkeep[TKI_NCLASSES], **pp = &g->allpages, *p;
    size_t kept = 0;
    int c;
    /* Block classes first: table parts are what a class used again soonest
       needs. */
    for (c = 0; c < TKI_NCLASSES; c++) {
        bkeep[c] = keeper(&g->bpages[c]);
        if (bkeep[c] && kept + tki_pagesize(bkeep[c]) > KEEPBUDGET)
            bkeep[c] = NULL;
        else if (bkeep[c])
            kept += tki_pagesize(bkeep[c]);
    }
    for (c = 0; c < TKI_NCLASSES; c++) {
        keep[c] = keeper(&g->pages[c]);
        if (keep[c] && kept + tki_pagesize(keep[c]) > KEEPBUDGET)
            keep[c] = NULL;
        else if (keep[c])
            kept += tki_pagesize(keep[c]);
    }
    while ((p = *pp) != NULL) {
        if (p->live == 0 && p != keep[p->sclass]) {
            *pp = p->gcnext;
            releasepage(g, &g->pages[p->sclass], p);
        } else {
            pp = &p->gcnext;
        }
    }
    for (c = 0; c < TKI_NCLASSES; c++) {
        tki_PageList *pl = &g->bpages[c];
        tki_Page *next;
        for (p = pl->head; p; p = next) {
            next = p->next;
            if (p->live == 0 && p != bkeep[c])
                releasepage(g, pl, p);
        }
    }
}

/* At the end of a collection cycle: returns the block pages that were
   already empty at the end of the previous one, except the only page of a
   class, and marks the empty ones. */
void tki_releaseidle(tki_Global *g)
{
    int c;
    for (c = 0; c < TKI_NCLASSES; c++) {
        tki_PageList *pl = &g->bpages[c];
        tki_Page *p, *next;
        for (p = pl->head; p; p = next) {
            next = p->next;
            if (p->live != 0)
                p->flags &= (uint8_t)~TKI_PG_IDLE;
            else if ((p->flags & TKI_PG_IDLE) && pl->head != pl->tail)
                releasepage(g, pl, p);
            else
                p->flags |= TKI_PG_IDLE;
        }
    }
}

/* Returns the empty block pages kept for reuse; for tk_close. */
void tki_freeblockpages(tki_Global *g)
{
    int c;
    for (c = 0; c < TKI_NCLASSES; c++) {
        tki_PageList *pl = &g->bpages[c];
        while (pl->head) {
            tki_assert(pl->head->live == 0);
            releasepage(g, pl, pl->head);
        }
    }
}
