/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Incremental collector (docs/internals/gc.md): tri-color marking in steps paced by
** allocation, an atomic phase, and a sweep by page.
*/
#ifndef TK_GC_H
#define TK_GC_H

#include "tk_state.h"

/* Default parameters (docs/internals/gc.md). */
#define TKI_GCGOAL 170     /* percent: a major cycle starts when the live heap reaches its size after the last major one * goal / 100 */
#define TKI_GCSTEPMUL 250  /* percent: work per step, relative to the step size (docs/internals/gc.md) */
#define TKI_GCSTEPCAP 200  /* percent of the step size: one base step's work, the cap's unit (docs/internals/gc.md) */
#define TKI_GCMINHEAP (128 * 1024) /* bytes: no cycle starts below this heap (docs/internals/gc.md) */
#define TKI_GCNURSERY (192 * 1024) /* bytes allocated between cycles, at least (docs/internals/gc.md) */
#define TKI_GCNURSERYDIV 4 /* ...or the live heap / this */
#define TKI_GCGROWGOAL 202 /* percent: while the live heap grows, major cycles start at live * this / 100 */
#define TKI_GCSTEPSIZE 1024 /* bytes allocated between steps */
#define TKI_GCMAXSTEP 1   /* a step's work is at most this many steps' worth */
#define TKI_GCFIRST 400    /* percent: the first cycle starts at the new state's heap * this, so
                              opening the libraries and a small script never start one */

/* Phases. The atomic phase runs inside the step that ends marking. */
enum { TKI_GCPAUSE, TKI_GCMARK, TKI_GCSWEEP };

/* A table resized while it is traversed piece by piece is traversed again
   from the start. */
#define tki_gcresized(g, t) \
    do { \
        if ((g)->gcpartial == &(t)->h) \
            (g)->gcpartialpos = 0; \
    } while (0)

/* Runs a step paced by the debt; called at safe points. */
void tki_gcstep(tk_State *L);
/* A step of `work` bytes; returns 1 when it ended a cycle. */
int tki_gcstepn(tk_State *L, size_t work);
/* Finishes any cycle in progress and runs a complete one. */
void tki_fullgc(tk_State *L);
void tki_gctenure(tk_State *L); /* everything made so far is old */
void tki_freeall(tki_Global *g); /* frees every object; for tk_close */
void tki_stepall(tk_State *L, int on); /* tki_stepproto on every prototype */

/* Finalizers (docs/internals/gc.md). */
void tki_addfinalizer(tk_State *L, tki_Obj *o);   /* registers a table */
int tki_runfinalizers(tk_State *L, double budget); /* returns the number still pending */
void tki_closefinalizers(tk_State *L);             /* tk_close: runs every one */

/* Safe point: a step when the debt passed the step size. Allocation never
   collects by itself, so code between safe points may hold raw pointers. */
#define tki_gccheck(L) \
    do { \
        if ((L)->g->totalbytes >= (L)->g->gcthreshold && !(L)->g->gcstopped) \
            tki_gcstep(L); \
    } while (0)

/* A table made after a cycle's remark starts black: the atomic phase need
   not traverse what the program built meanwhile, and stores into it take
   the barrier like any black object's. */
#define tki_newblack(g) ((g)->gcstate == TKI_GCMARK && (g)->gcremarked)

#define tki_fix(o) ((o)->gcbits |= TKI_FIXED)
#define tki_isblack(o) (((o)->gcbits & TKI_BLACK) != 0)

/* Barriers (docs/internals/gc.md): a white value stored into a black
   object is marked, so a black object never refers to a white one; a young
   value stored into an old object is marked too (grayed, or made black if
   it has no references), so the gray list carries every young object old
   ones point to into the next cycle. Old values need no barrier, except
   while a major cycle marks. tki_barriert is for every key and value stored
   into a table; tki_barrierv for upvalue boxes, closure upvalues and the
   like. */
#define tki_needsmark(g, v) (tki_iswhite(v) && (!tki_isold(v) || (g)->gcmajormark))
void tki_barrierfwd(tki_Global *g, tki_Obj *o, tki_Obj *v);
#define tki_barriert(g, t, v) tki_barrierv(g, &(t)->h, v)
#define tki_barrierv(g, o, v) \
    do { \
        if (tki_unlikely((o)->gcbits & (TKI_BLACK | TKI_OLD)) && tki_iscollectable(v) && \
            tki_needsmark(g, (v)->u.obj)) \
            tki_barrierfwd(g, o, (v)->u.obj); \
    } while (0)
/* Before a thread's stack is written while it is not running: a black or
   old thread turns gray and is scanned again in the next atomic phase. */
void tki_barrierthread(tki_Global *g, tk_State *T);
#define tki_threadbarrier(L) \
    do { \
        if (tki_unlikely((L)->h.gcbits & (TKI_BLACK | TKI_OLD))) \
            tki_barrierthread((L)->g, L); \
    } while (0)
#define tki_barrierobj(g, o, v) \
    do { \
        if (tki_unlikely((o)->gcbits & (TKI_BLACK | TKI_OLD)) && (v) != NULL && tki_needsmark(g, v)) \
            tki_barrierfwd(g, o, v); \
    } while (0)

/* Whether the sweep frees o: a young object of the old white, or, in a
   major cycle, an old one left unmarked and not kept by this sweep. */
static inline int tki_isdead(const tki_Global *g, const tki_Obj *o)
{
    uint8_t b = o->gcbits;
    if ((b & TKI_FIXED) || !(b & TKI_WHITES))
        return 0;
    if (b & TKI_OLD)
        return g->gcstate == TKI_GCSWEEP && !g->gcminor && !(b & g->gckeep);
    return (b & tki_otherwhite(g)) != 0;
}

/* Brings a string the sweep would free back to life: young, current white. */
#define tki_revive(g, o) ((o)->gcbits = (uint8_t)(((o)->gcbits & ~(TKI_WHITES | TKI_OLD | TKI_BLACK)) | (g)->currentwhite))

#endif
