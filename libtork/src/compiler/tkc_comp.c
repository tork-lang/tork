/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Compilation state: arena, names, scratch stack, line table, errors.
*/
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "tkc_comp.h"
#include "tkc_lex.h"

#ifndef TORK_NO_COMPILER

#define CHUNKMIN 4096
#define CHUNKMAX 65536

static void *libcalloc(void *ud, void *p, size_t osize, size_t nsize)
{
    (void)ud;
    (void)osize;
    if (nsize == 0) {
        free(p);
        return NULL;
    }
    return realloc(p, nsize);
}

void tkc_nomem(tkc_C *C)
{
    C->status = TK_ERRMEM;
    C->errline = C->errcol = 0;
    strcpy(C->errmsg, "not enough memory");
    TKC_LONGJMP(*C->jmp, 1);
}

void *tkc_realloc(tkc_C *C, void *p, size_t osize, size_t nsize)
{
    void *q = C->alloc(C->ud, p, osize, nsize);
    if (q == NULL && nsize > 0)
        tkc_nomem(C);
    return q;
}

void *tkc_arenaslow(tkc_C *C, size_t size)
{
    size_t need = size + sizeof(tkc_Chunk), n = C->nextchunk;
    tkc_Chunk *ch;
    if (need > n / 2) {
        /* A large block gets its own chunk, so the current one keeps its
           free space. */
        ch = (tkc_Chunk *)tkc_realloc(C, NULL, 0, need);
        ch->size = need;
        if (C->chunks) {
            ch->next = C->chunks->next;
            C->chunks->next = ch;
        } else {
            ch->next = NULL;
            C->chunks = ch;
            C->ap = C->aend = (char *)(ch + 1) + size;
        }
        return ch + 1;
    }
    ch = (tkc_Chunk *)tkc_realloc(C, NULL, 0, n);
    ch->size = n;
    ch->next = C->chunks;
    C->chunks = ch;
    C->ap = (char *)(ch + 1) + size;
    C->aend = (char *)ch + n;
    /* Chunks grow by half of what is held, so the last one wastes little;
       the front end's peak memory is gated (docs/contributing.md). */
    C->arenabytes += n;
    C->nextchunk = C->arenabytes / 2;
    if (C->nextchunk < CHUNKMIN)
        C->nextchunk = CHUNKMIN;
    if (C->nextchunk > CHUNKMAX)
        C->nextchunk = CHUNKMAX;
    return ch + 1;
}

static void rehash(tkc_C *C)
{
    uint32_t n = (C->mask + 1) * 2, i;
    tkc_Name **b = (tkc_Name **)tkc_realloc(C, NULL, 0, n * sizeof(tkc_Name *));
    memset(b, 0, n * sizeof(tkc_Name *));
    for (i = 0; i <= C->mask; i++) {
        tkc_Name *x = C->buckets[i];
        while (x) {
            tkc_Name *next = x->next;
            x->next = b[x->hash & (n - 1)];
            b[x->hash & (n - 1)] = x;
            x = next;
        }
    }
    tkc_realloc(C, C->buckets, (C->mask + 1) * sizeof(tkc_Name *), 0);
    C->buckets = b;
    C->mask = n - 1;
}

tkc_Name *tkc_newname(tkc_C *C, const char *s, size_t len, uint32_t h)
{
    tkc_Name *x;
    if (len > 0x7FFFFFFF)
        tkc_errorcode(C, E1157, 0, "string is too long");
    if (C->count > C->mask)
        rehash(C);
    x = (tkc_Name *)tkc_arena(C, offsetof(tkc_Name, data) + len + 1);
    x->bound = NULL;
    x->member = NULL;
    x->fields = NULL;
    x->hash = h;
    x->len = (uint32_t)len;
    x->sidx = 0;
    x->kw = 0;
    x->flags = 0;
    x->btype = 0;
    memcpy(x->data, s, len);
    x->data[len] = 0;
    x->next = C->buckets[h & C->mask];
    C->buckets[h & C->mask] = x;
    C->count++;
    return x;
}

tkc_Name *tkc_findname(const tkc_C *C, const char *s)
{
    size_t len = strlen(s);
    uint32_t h = tkc_hash(s, len);
    tkc_Name *x;
    for (x = C->buckets[h & C->mask]; x; x = x->next)
        if (x->hash == h && x->len == len && memcmp(x->data, s, len) == 0)
            return x;
    return NULL;
}

void tkc_growstk(tkc_C *C)
{
    uint32_t n = C->stkcap ? C->stkcap * 2 : 64;
    C->stk = (void **)tkc_realloc(C, C->stk, C->stkcap * sizeof(void *), n * sizeof(void *));
    C->stkcap = n;
}

void *tkc_collect(tkc_C *C, uint32_t base)
{
    uint32_t n = C->stktop - base;
    void **v;
    if (n == 0)
        return NULL;
    v = (void **)tkc_arena(C, n * sizeof(void *));
    memcpy(v, C->stk + base, n * sizeof(void *));
    C->stktop = base;
    return v;
}

void tkc_growbuf(tkc_C *C, uint32_t need)
{
    uint32_t n = C->bufcap ? C->bufcap : 256;
    if (C->buflen + need < C->buflen)
        tkc_nomem(C);
    while (n < C->buflen + need) {
        if (n > 0x7FFFFFFFu)
            tkc_nomem(C);
        n *= 2;
    }
    C->buf = (char *)tkc_realloc(C, C->buf, C->bufcap, n);
    C->bufcap = n;
}

void tkc_growlines(tkc_C *C)
{
    uint32_t n = C->linecap * 2;
    C->lines = (uint32_t *)tkc_realloc(C, C->lines, C->linecap * sizeof(uint32_t), n * sizeof(uint32_t));
    C->linecap = n;
}

void tkc_where(const tkc_C *C, uint32_t pos, uint32_t *line, uint32_t *col)
{
    uint32_t lo = 0, hi = C->nlines;
    while (hi - lo > 1) {
        uint32_t mid = (lo + hi) / 2;
        if (C->lines[mid] <= pos)
            lo = mid;
        else
            hi = mid;
    }
    *line = lo + 1;
    *col = pos - C->lines[lo] + 1;
}

void tkc_error(tkc_C *C, uint32_t pos, const char *fmt, ...)
{
    va_list ap;
    C->status = TK_ERRSYNTAX;
    C->errcode = TKC_DIAG_NONE;
    C->errpos = pos;
    tkc_where(C, pos, &C->errline, &C->errcol);
    va_start(ap, fmt);
    vsnprintf(C->errmsg, sizeof C->errmsg, fmt, ap);
    va_end(ap);
    TKC_LONGJMP(*C->jmp, 1);
}

void tkc_errorcode(tkc_C *C, unsigned code, uint32_t pos, const char *fmt, ...)
{
    va_list ap;
    C->status = TK_ERRSYNTAX;
    C->errcode = (uint16_t)code;
    C->errpos = pos;
    tkc_where(C, pos, &C->errline, &C->errcol);
    va_start(ap, fmt);
    vsnprintf(C->errmsg, sizeof C->errmsg, fmt, ap);
    va_end(ap);
    TKC_LONGJMP(*C->jmp, 1);
}

static const char *const predefined[TKC_N_COUNT] = {
    "get", "set", "type", "each", "throws", "stride", "enumerated", "from",
    "to", "through", "by", "newValue", "error", "Task", "_", "self", "super",
    "init", "deinit", "description", "callAsFunction", "makeIterator",
    "subscript", "", "Int", "Double", "String", "Buffer", "effect", "result"
};

/* Standard library tables (docs/language/types.md) and _G (docs/language/types.md). */
static const char *const libs[] = {
    "Coroutine", "Bit32", "OS", "Debug", "Vector",
    "Task", "Int", "Double", "String", "Buffer", "_G"
};

/* Builtin type names for `is` (docs/language/types.md), with their runtime tags. */
static const struct { const char *name; uint8_t tag; } btypes[] = {
    {"Nil", TK_TNIL}, {"Bool", TK_TBOOLEAN}, {"Double", TK_TNUMBER},
    {"Int", TK_TINTEGER}, {"Vector", TK_TVECTOR}, {"String", TK_TSTRING},
    {"Table", TK_TTABLE}, {"Function", TK_TFUNCTION},
    {"Userdata", TK_TUSERDATA}, {"Buffer", TK_TBUFFER}, {"Thread", TK_TTHREAD}
};

void tkc_init(tkc_C *C, tk_Alloc alloc, void *ud, const char *chunkname)
{
    memset(C, 0, sizeof *C);
    C->alloc = alloc ? alloc : libcalloc;
    C->ud = alloc ? ud : NULL;
    C->nextchunk = CHUNKMIN;
    C->chunkname = chunkname ? chunkname : "?";
    C->status = TK_OK;
}

/* The parts of setup that allocate; called under the caller's jmp_buf. */
void tkc_setup(tkc_C *C)
{
    unsigned i;
    const char *const *pp;
    C->buckets = (tkc_Name **)tkc_realloc(C, NULL, 0, 256 * sizeof(tkc_Name *));
    memset(C->buckets, 0, 256 * sizeof(tkc_Name *));
    C->mask = 255;
    C->lines = (uint32_t *)tkc_realloc(C, NULL, 0, 256 * sizeof(uint32_t));
    C->linecap = 256;
    C->lines[0] = 0;
    C->nlines = 1;
    tkc_lexkeywords(C);
    for (i = 0; i < TKC_N_COUNT; i++)
        C->names[i] = tkc_intern(C, predefined[i], strlen(predefined[i]));
    for (i = 0; i < sizeof libs / sizeof libs[0]; i++)
        tkc_intern(C, libs[i], strlen(libs[i]))->flags |= TKC_NF_LIB;
    for (i = 0; i < sizeof btypes / sizeof btypes[0]; i++)
        tkc_intern(C, btypes[i].name, strlen(btypes[i].name))->btype = (uint8_t)(btypes[i].tag + 1);
    if (C->vectortype)
        tkc_intern(C, C->vectortype, strlen(C->vectortype))->btype = TK_TVECTOR + 1;
    for (pp = C->mutableglobals; pp && *pp; pp++)
        tkc_intern(C, *pp, strlen(*pp))->flags |= TKC_NF_MUTABLE;
    /* Both name libraries, so calls through them are plain. */
    for (pp = C->knownlibs; pp && *pp; pp++)
        tkc_intern(C, *pp, strlen(*pp))->flags |= TKC_NF_KNOWN | TKC_NF_LIB;
    if (C->vectorlib)
        tkc_intern(C, C->vectorlib, strlen(C->vectorlib))->flags |= TKC_NF_LIB;
}

void tkc_release(tkc_C *C)
{
    tkc_Chunk *ch = C->chunks;
    while (ch) {
        tkc_Chunk *next = ch->next;
        C->alloc(C->ud, ch, ch->size, 0);
        ch = next;
    }
    if (C->buckets)
        C->alloc(C->ud, C->buckets, (C->mask + 1) * sizeof(tkc_Name *), 0);
    if (C->stk)
        C->alloc(C->ud, C->stk, C->stkcap * sizeof(void *), 0);
    if (C->buf)
        C->alloc(C->ud, C->buf, C->bufcap, 0);
    if (C->lines)
        C->alloc(C->ud, C->lines, C->linecap * sizeof(uint32_t), 0);
    C->chunks = NULL;
    C->buckets = NULL;
    C->stk = NULL;
    C->buf = NULL;
    C->lines = NULL;
}

#endif
