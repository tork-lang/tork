/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The tools' front end: one parse with the lexer's hook recording tokens
** and comments (docs/toolchain/README.md).
*/
#include <stdio.h>
#include <stdlib.h>

#include "tkt_front.h"

static void onlex(void *ud, int t, uint32_t pos, uint32_t end, unsigned flags)
{
    tkt_Src *S = (tkt_Src *)ud;
    tkt_Item *it;
    if (S->n > 0) {
        /* The parser's lookahead lexes some ranges again. */
        const tkt_Item *last = &S->items[S->n - 1];
        if (pos < last->end || (pos == last->pos && t == last->t))
            return;
    }
    if (S->work && ++S->pendingwork == 128) S->work(S->workud);
    if (S->n == S->cap) {
        /* About one item per four source bytes. */
        uint32_t cap = S->cap ? S->cap * 2 : (uint32_t)(S->len / 4 + 64);
        tkt_Item *p = (tkt_Item *)S->C.alloc(S->C.ud, S->items, S->cap * sizeof *p, cap * sizeof *p);
        if (p == NULL) {
            S->oom = 1;
            return;
        }
        S->items = p;
        S->cap = cap;
    }
    it = &S->items[S->n++];
    it->t = (uint8_t)t;
    it->flags = (uint8_t)flags;
    it->pos = pos;
    it->end = end;
}

int tkt_open(tkt_Src *S, const char *src, size_t len, const char *chunkname, int resolve, char *err,
             size_t errcap)
{
    return tkt_openhook(S, src, len, chunkname, resolve, 0, NULL, NULL, NULL, err, errcap);
}

int tkt_openhook(tkt_Src *S, const char *src, size_t len, const char *chunkname, int resolve, int repl,
                 void (*ontype)(void *ud, int what, uint32_t pos, void *info),
                 void (*onerror)(void *ud, unsigned code, uint32_t pos, const char *msg), void *ud, char *err,
                 size_t errcap)
{
    return tkt_openowned(S, src, len, chunkname, resolve, repl, ontype, onerror, ud, NULL, NULL, NULL, NULL, NULL, NULL,
                         err, errcap);
}

int tkt_openowned(tkt_Src *S, const char *src, size_t len, const char *chunkname, int resolve, int repl,
                  void (*ontype)(void *, int, uint32_t, void *),
                  void (*onerror)(void *, unsigned, uint32_t, const char *), void *ud,
                  tk_Alloc alloc, void *allocud, void (*work)(void *), void *workud,
                  int (*submodule)(void *, const char *, const char *), void *submoduleud, char *err, size_t errcap)
{
    int status;
    memset(S, 0, sizeof *S);
    S->work = work;
    S->workud = workud;
    S->src = src;
    S->len = len;
    tkc_init(&S->C, alloc, allocud, chunkname);
    S->C.onlex = onlex;
    S->C.onlexud = S;
    S->C.ontype = ontype;
    S->C.onerror = onerror;
    S->C.ontypeud = ud;
    S->C.typedefs = ontype != NULL && !resolve;
    S->C.repl = repl;
    S->C.submodule = submodule;
    S->C.submoduleud = submoduleud;
    status = tkc_front(&S->C, src, len, resolve, &S->main);
    if (S->work && S->pendingwork) S->work(S->workud);
    if (status == TK_OK && S->oom)
        S->C.status = status = TK_ERRMEM;
    if (status != TK_OK) {
        if (status == TK_ERRMEM)
            snprintf(err, errcap, "not enough memory");
        else
            snprintf(err, errcap, "%u:%u: %s", (unsigned)S->C.errline, (unsigned)S->C.errcol, S->C.errmsg);
        return 0;
    }
    return 1;
}

void tkt_close(tkt_Src *S)
{
    tkc_release(&S->C);
    S->C.alloc(S->C.ud, S->items, S->cap * sizeof *S->items, 0);
    S->items = NULL;
}

void tkt_where(const tkt_Src *S, uint32_t pos, unsigned *line, unsigned *col)
{
    uint32_t l, c;
    tkc_where(&S->C, pos, &l, &c);
    *line = l;
    *col = c;
}

uint32_t tkt_find(const tkt_Src *S, uint32_t pos)
{
    uint32_t lo = 0, hi = S->n;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (S->items[mid].pos < pos)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

uint32_t tkt_spanend(const tkt_Src *S, uint32_t pos)
{
    uint32_t i = tkt_find(S, pos), end;
    if (i < S->n && S->items[i].pos == pos)
        return S->items[i].end;
    if (i && S->items[i - 1].end > pos)
        return S->items[i - 1].end;
    if (pos >= S->len)
        return (uint32_t)S->len;
    end = pos + 1;
    while (end < S->len && ((unsigned char)S->src[end] & 0xc0) == 0x80)
        end++;
    return end;
}
