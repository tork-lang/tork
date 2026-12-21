/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** docs/internals/values.md: randomized allocator stress. Objects of every size class and
** large blocks are allocated, some kept, the rest collected; raw blocks are
** reallocated. After every round, contents, per-category accounting and the
** host's view must agree. Then pages must go back to the host, and the heap
** limit must fail cleanly.
*/
#include "util.h"
#include "tk_gc.h"
#include "tk_mem.h"
#include "tk_string.h"
#include "tk_table.h"

#define UDCAT 5
#define RAWCAT 9
#define NROOT 512
#define NRAW 64
#define ROUNDS 40
#define PERROUND 2000

static size_t slotbytes(size_t size)
{
    return size <= TKI_MAXSMALL ? tki_classsize[tki_classof[(size + 7) >> 3]] : size;
}

static void fill(void *p, size_t n, uint32_t seed)
{
    unsigned char *c = (unsigned char *)p;
    size_t i;
    for (i = 0; i < n; i++)
        c[i] = (unsigned char)(seed + i * 31);
}

static int intact(const void *p, size_t n, uint32_t seed)
{
    const unsigned char *c = (const unsigned char *)p;
    size_t i;
    for (i = 0; i < n; i++)
        if (c[i] != (unsigned char)(seed + i * 31))
            return 0;
    return 1;
}

/* Mostly small objects, some medium, a few large ones. */
static size_t randsize(void)
{
    uint32_t r = rndbelow(100);
    if (r < 70)
        return rndbelow(120);
    if (r < 95)
        return 120 + rndbelow(900);
    return 1024 + rndbelow(3000);
}

typedef struct Raw {
    char *p;
    size_t n;
    uint32_t seed;
} Raw;

static void fillheap(tk_State *L, void *ud)
{
    (void)ud;
    for (;;)
        (void)tki_newudata(L, randsize(), 0);
}

static volatile uint32_t appended;

static void growtable(tk_State *L, void *ud)
{
    tki_Table *t = (tki_Table *)ud;
    for (;;) {
        tki_setnum(tki_tsetnum(L, t, (double)appended + 1), (double)appended * 2);
        appended++;
    }
}

static size_t sumcats(tki_Global *g)
{
    size_t s = 0;
    int i;
    for (i = 0; i < TK_MEMCATS; i++)
        s += g->memcatbytes[i];
    return s;
}

int main(void)
{
    Heap h = {0, 0};
    tk_Config cfg;
    tk_State *L;
    tki_Global *g;
    tki_Table *root, *grow;
    Raw raw[NRAW];
    size_t rootlen[NROOT];
    uint32_t rootseed[NROOT];
    size_t basehost, expected, rawexp;
    int round, i, k;

    /* A state whose creation hits the heap limit fails without leaking. */
    memset(&cfg, 0, sizeof cfg);
    cfg.heap_limit = 4096;
    CHECK(tk_newstate(test_alloc, &h, &cfg) == NULL);
    CHECK(h.live == 0 && h.blocks == 0);

    L = tk_newstate(test_alloc, &h, NULL);
    CHECK(L != NULL);
    g = L->g;
    root = tki_newtable(L, NROOT, 0);
    tki_settab(tki_tsetstr(L, REGISTRY(L), tki_newstr(L, "root")), root);
    tki_fullgc(L);
    basehost = h.live;
    memset(raw, 0, sizeof raw);

    for (round = 0; round < ROUNDS; round++) {
        tk_setmemcat(L, UDCAT);
        for (i = 0; i < PERROUND; i++) {
            size_t n = randsize();
            uint32_t seed = rnd();
            tki_Udata *u = tki_newudata(L, n, 0);
            fill(tki_uddata(u), n, seed);
            if (rndbelow(4) == 0) {
                k = (int)rndbelow(NROOT);
                tki_setobj(&root->array[k], u, TKI_TUSERDATA);
                rootlen[k] = n;
                rootseed[k] = seed;
            }
        }
        tk_setmemcat(L, 0);
        for (i = 0; i < 50; i++) {
            Raw *r = &raw[rndbelow(NRAW)];
            size_t nn = rndbelow(5000);
            size_t keep = r->n < nn ? r->n : nn;
            r->p = (char *)tki_realloc(L, r->p, r->n, nn, RAWCAT);
            CHECK(intact(r->p, keep, r->seed));
            r->n = nn;
            r->seed = rnd();
            fill(r->p, nn, r->seed);
        }
        tki_fullgc(L);

        expected = 0;
        for (k = 0; k < NROOT; k++) {
            tk_Value *v = &root->array[k];
            if (v->tag == TKI_TUSERDATA) {
                tki_Udata *u = (tki_Udata *)v->u.obj;
                CHECK(tki_udlen(u) == rootlen[k]);
                CHECK(intact(tki_uddata(u), tki_udlen(u), rootseed[k]));
                expected += slotbytes(tki_udsize(tki_udlen(u)));
            }
        }
        CHECK(tk_totalbytes(L, UDCAT) == expected);
        rawexp = 0;
        for (i = 0; i < NRAW; i++) {
            CHECK(intact(raw[i].p, raw[i].n, raw[i].seed));
            rawexp += tki_blockbytes(raw[i].p, raw[i].n);
        }
        CHECK(tk_totalbytes(L, RAWCAT) == rawexp);
        CHECK(sumcats(g) == tk_totalbytes(L, -1));
        CHECK(h.live == g->hostbytes);
    }

    /* Dropping everything and collecting fully returns the pages the
       objects and blocks took, but one per class (docs/internals/values.md). */
    for (k = 0; k < NROOT; k++)
        tki_setnil(&root->array[k]);
    for (i = 0; i < NRAW; i++)
        raw[i].p = (char *)tki_realloc(L, raw[i].p, raw[i].n, 0, RAWCAT);
    tki_fullgc(L);
    CHECK(tk_totalbytes(L, UDCAT) == 0);
    CHECK(tk_totalbytes(L, RAWCAT) == 0);
    CHECK(h.live <= basehost + 2 * TKI_NCLASSES * TKI_BIGPAGESIZE);

    /* Exceeding the heap limit raises TK_ERRMEM and leaves the state
       consistent and usable. */
    g->heaplimit = g->hostbytes + 256 * 1024;
    CHECK(tki_protect(L, fillheap, NULL) == TK_ERRMEM);
    CHECK(h.live == g->hostbytes && g->hostbytes <= g->heaplimit);
    CHECK(sumcats(g) == tk_totalbytes(L, -1));
    tki_fullgc(L);

    /* A table that cannot grow keeps every entry it had. */
    grow = tki_newtable(L, 0, 0);
    tki_settab(tki_tsetstr(L, REGISTRY(L), tki_newstr(L, "grow")), grow);
    g->heaplimit = g->hostbytes + 100 * 1024;
    appended = 0;
    CHECK(tki_protect(L, growtable, grow) == TK_ERRMEM);
    CHECK(appended > 1000);
    CHECK(tki_len(grow) == appended);
    for (i = 0; i < (int)appended; i++)
        CHECK(tki_tgetnum(grow, i + 1)->u.num == (double)i * 2);
    CHECK(h.live == g->hostbytes);
    g->heaplimit = 0;
    tki_fullgc(L);
    CHECK(tki_newudata(L, 100, 0) != NULL);

    tk_close(L);
    CHECK(h.live == 0 && h.blocks == 0);
    return 0;
}
