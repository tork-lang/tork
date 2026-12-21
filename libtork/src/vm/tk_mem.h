/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Paged small-object allocator, large blocks, accounting
** (docs/internals/values.md).
**
** Collectable objects up to TKI_MAXSMALL bytes live in pages of one size
** class. A page hands out never-used slots from its top, then reuses freed
** slots through a free list threaded through them. A free slot has kind 0.
** Objects are freed only by the collector's sweep, which walks pages, so an
** object needs no link to its page. Larger objects are host blocks with a
** tki_Large prefix. Memory that is not an object (table parts, stacks, code)
** goes to the host directly and is charged to the owner's category.
*/
#ifndef TK_MEM_H
#define TK_MEM_H

#include "tk_state.h"

/* Bytes requested from the host for a page: 16 KB, less a little so the
   host's own block header keeps the page within 16 KB. */
#define TKI_PAGESIZE (16384 - 32)
/* Classes over 512 bytes use pages twice as large, so less of a page is
   left over (docs/internals/values.md). */
#define TKI_BIGPAGESIZE (32768 - 32)
/* The first class over 512 bytes. */
#define TKI_BIGCLASS 31
#define tki_pagesizeof(sclass) ((sclass) >= TKI_BIGCLASS ? TKI_BIGPAGESIZE : TKI_PAGESIZE)

/* Free slots keep their free-list link right after the object header. */
#define TKI_LINKOFF ((sizeof(tki_Obj) + sizeof(void *) - 1) & ~(sizeof(void *) - 1))

/* Under AddressSanitizer, free slots are poisoned past their link, so a use
   after free inside a page is caught. */
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define TKI_ASAN 1
#endif
#endif
#if !defined(TKI_ASAN) && defined(__SANITIZE_ADDRESS__)
#define TKI_ASAN 1
#endif
#ifdef TKI_ASAN
#include <sanitizer/asan_interface.h>
#define tki_poison(p, n) ASAN_POISON_MEMORY_REGION(p, n)
#define tki_unpoison(p, n) ASAN_UNPOISON_MEMORY_REGION(p, n)
#else
#define tki_poison(p, n) ((void)0)
#define tki_unpoison(p, n) ((void)0)
#endif
#define TKI_SLOTKEEP (TKI_LINKOFF + sizeof(void *))

typedef struct tki_Page {
    struct tki_Page *next, *prev;
    struct tki_Page *gcnext;  /* g->allpages, for object pages */
    char *freelist;     /* freed slots */
    uint16_t top;       /* offset of the first never-used slot */
    uint16_t live;      /* objects allocated from this page */
    uint16_t slotsize;
    uint8_t sclass;
    uint8_t flags;      /* TKI_PG_* */
} tki_Page;

#define TKI_PG_IDLE 1   /* block page: empty at the end of the last collection cycle */
#define TKI_PG_SMALL 2  /* the first page of its class: a quarter of the size */
#define TKI_PG_YOUNG 4  /* object page: may hold young objects, so minor cycles sweep it (docs/internals/gc.md) */
#define TKI_PG_CAGED 8  /* from the memory cage (docs/embedding/c-api.md) */

/* Bytes of a class's first page ever, a quarter of the others, so a class
   used for a few objects or blocks costs little (docs/internals/values.md). */
#define tki_smallpage(size) (((size) + 32) / 4 - 32)
#define tki_pagesize(p) \
    ((p)->flags & TKI_PG_SMALL ? tki_smallpage(tki_pagesizeof((p)->sclass)) : tki_pagesizeof((p)->sclass))

#define TKI_PAGEDATA ((uint32_t)((sizeof(tki_Page) + 7) & ~(size_t)7))

/* The bytes charged for a live non-GC block of n bytes at p: its slot, or n
   for a host block. */
static inline size_t tki_blockbytes(const void *p, size_t n)
{
    const struct tki_Page *pg;
    if (n == 0)
        return 0;
    if (n > TKI_MAXSMALL)
        return n;
    memcpy(&pg, (const char *)p - 8, sizeof pg);
    return pg->slotsize;
}

extern const uint16_t tki_classsize[TKI_NCLASSES];
extern const uint8_t tki_classof[TKI_MAXSMALL / 8 + 1];

/* tki_newobj's slow path, header set; the only one that reports to the
   host's onallocate (docs/embedding/c-api.md). */
tki_Obj *tki_newslot(tk_State *L, int sclass, int kind);
tki_Obj *tki_newlarge(tk_State *L, size_t size, int kind);
void tki_freelarge(tki_Global *g, tki_Obj *o, size_t size);
void tki_freepage(tki_Global *g, tki_Page *p);
void tki_freeblockpages(tki_Global *g);
void tki_releaseempty(tki_Global *g);
void tki_releaseidle(tki_Global *g);
void tki_pagetofront(tki_Global *g, tki_PageList *pl, tki_Page *p);

/* Small non-GC blocks follow a pointer to their page (docs/internals/values.md): a
   block's slot is its size class plus the pointer, or a larger slot borrowed
   from another class (docs/internals/values.md). */
#define TKI_BLOCKHDR 8
#define tki_isblock(n) ((n) <= TKI_MAXSMALL)

/* Memory that is not an object. These raise TK_ERRMEM on failure, leaving
   the old block untouched. */
void *tki_alloc(tk_State *L, size_t size, int memcat);
void *tki_realloc(tk_State *L, void *p, size_t osize, size_t nsize, int memcat);
void tki_free(tki_Global *g, void *p, size_t size, int memcat);
/* Like tki_realloc, but returns NULL on failure instead of raising (a
   nonzero nsize that fails leaves the block untouched). */
void *tki_tryrealloc(tki_Global *g, void *p, size_t osize, size_t nsize, int memcat);

/* The host's onallocate and onfree callbacks (docs/embedding/c-api.md).
   tki_armhooks(g, 1) sends every allocation to the slow paths, which
   report; 0 brings the fast paths back. */
void tki_allocated(tk_State *L, void *block, size_t osize, size_t nsize, int memcat, int type, int tag);
void tki_freed(tki_Global *g, void *block);
void tki_armhooks(tki_Global *g, int on);

/* A new collectable object of `size` bytes, white, charged to the thread's
   category. Its header is set; the rest is uninitialized. */
static inline tki_Obj *tki_newobj(tk_State *L, size_t size, int kind)
{
    tki_Global *g = L->g;
    tki_Obj *o;
    size_t sz;
    int c;
    if (tki_unlikely(size > TKI_MAXSMALL))
        return tki_newlarge(L, size, kind);
    c = tki_classof[(size + 7) >> 3];
    {
        tki_Page *p = g->fast[c];
        if (tki_likely(p != NULL && p->freelist != NULL)) {
            o = (tki_Obj *)p->freelist;
            memcpy(&p->freelist, (char *)o + TKI_LINKOFF, sizeof(char *));
            sz = p->slotsize;
            tki_unpoison(o, sz);
            p->live++;
        } else if (tki_likely(p != NULL && p->top + p->slotsize <= tki_pagesize(p))) {
            o = (tki_Obj *)((char *)p + p->top);
            sz = p->slotsize;
            tki_unpoison(o, sz);
            p->top += (uint16_t)sz;
            p->live++;
        } else {
            return tki_newslot(L, c, kind);
        }
    }
    g->totalbytes += sz;
    g->memcatbytes[L->memcat] += sz;
    o->kind = (uint8_t)kind;
    o->gcbits = g->currentwhite;
    o->sclass = (uint8_t)c;
    o->memcat = L->memcat;
    return o;
}

/* Returns a dead small object's slot to its page. Called by the sweep,
   which reports it to the host's onfree first. */
static inline void tki_freeslot(tki_Global *g, tki_Page *p, tki_Obj *o)
{
    size_t sz = p->slotsize;
    g->totalbytes -= sz;
    g->memcatbytes[o->memcat] -= sz;
    o->kind = 0;
    memcpy((char *)o + TKI_LINKOFF, &p->freelist, sizeof(char *));
    p->freelist = (char *)o;
    p->live--;
    tki_poison((char *)o + TKI_SLOTKEEP, sz - TKI_SLOTKEEP);
}

#define tki_pagefull(p) ((p)->freelist == NULL && (p)->top + (p)->slotsize > tki_pagesize(p))

/* The tki_Large record in front of a large object. */
#define tki_largeof(o) ((tki_Large *)((char *)(o) - sizeof(tki_Large)))

#endif
