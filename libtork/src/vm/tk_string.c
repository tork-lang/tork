/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Interned strings (docs/internals/strings.md).
*/
#include <stdio.h>
#include <stdlib.h>

#include "tk_string.h"
#include "tk_mem.h"
#include "tk_gc.h"

#define TKI_MINSTRT 64

#define K1 0x9E3779B97F4A7C15ull
#define K2 0xD6E8FEB86659FD93ull

static inline uint64_t rotl64(uint64_t x, int r)
{
    return (x << r) | (x >> (64 - r));
}

static inline uint64_t load64(const char *p)
{
    uint64_t w;
    memcpy(&w, p, 8);
    return w;
}

static inline uint32_t load32(const char *p)
{
    uint32_t w;
    memcpy(&w, p, 4);
    return w;
}

#define STEP(h, w) ((h) = rotl64((h) ^ (w), 29) * K2)

uint32_t tki_hash(uint64_t seed, const char *s, size_t len)
{
    uint64_t h = seed ^ ((uint64_t)len * K1);
    if (len > 8) {
        const char *last = s + len - 8;
        while (s < last) {
            STEP(h, load64(s));
            s += 8;
        }
        STEP(h, load64(last)); /* the last 8 bytes, overlapping the previous word */
    } else if (len >= 4) {
        STEP(h, load32(s) | ((uint64_t)load32(s + len - 4) << 32));
    } else if (len > 0) {
        uint64_t w = (uint8_t)s[0] | ((uint64_t)(uint8_t)s[len >> 1] << 8) |
                     ((uint64_t)(uint8_t)s[len - 1] << 16);
        STEP(h, w);
    }
    h ^= h >> 32;
    h *= K1;
    h ^= h >> 29;
    return (uint32_t)h;
}

void tki_strtinit(tk_State *L)
{
    tki_strtresize(L, TKI_MINSTRT);
}

/* Rehashes every chain into nbuckets buckets (a power of two). */
void tki_strtresize(tk_State *L, uint32_t nbuckets)
{
    tki_Global *g = L->g;
    tki_StrTab *st = &g->strt;
    tki_String **nb;
    uint32_t i, oldn = st->buckets ? st->mask + 1 : 0;
    size_t nbsz = nbuckets;
    if (nbsz == 0 || nbsz > SIZE_MAX / sizeof(tki_String *))
        tki_throw(L, TK_ERRMEM);
    nb = (tki_String **)tki_alloc(L, nbsz * sizeof(tki_String *), 0);
    memset(nb, 0, nbuckets * sizeof(tki_String *));
    for (i = 0; i < oldn; i++) {
        tki_String *s = st->buckets[i];
        while (s) {
            tki_String *next = s->chain;
            uint32_t b = s->hash & (nbuckets - 1);
            s->chain = nb[b];
            nb[b] = s;
            s = next;
        }
    }
    tki_free(g, st->buckets, oldn * sizeof(tki_String *), 0);
    st->buckets = nb;
    st->mask = nbuckets - 1;
    st->half = nbuckets / 2;
    st->merged = 0;
}

int tki_strtshrinkstep(tki_Global *g, uint32_t n)
{
    tki_StrTab *st = &g->strt;
    tki_String **b = st->buckets, **nb;
    while (n-- && st->merged < st->half) {
        tki_String **lo = &b[st->merged], **hi = &b[st->half + st->merged];
        if (*hi) {
            tki_String *s = *hi;
            while (s->chain)
                s = s->chain;
            s->chain = *lo;
            *lo = *hi;
            *hi = NULL;
        }
        st->merged++;
    }
    if (st->merged < st->half)
        return 0;
    /* Every string is in the lower half: the array shrinks. If it cannot,
       the upper half stays empty and mapped down until the next try. */
    nb = (tki_String **)tki_tryrealloc(g, b, (size_t)(st->mask + 1) * sizeof(tki_String *),
                                       (size_t)st->half * sizeof(tki_String *), 0);
    if (nb == NULL)
        return 1;
    st->buckets = nb;
    st->mask = st->half - 1;
    st->half /= 2;
    st->merged = 0;
    return 1;
}

void tki_strtfree(tki_Global *g)
{
    tki_StrTab *st = &g->strt;
    if (st->buckets)
        tki_free(g, st->buckets, (st->mask + 1) * sizeof(tki_String *), 0);
    st->buckets = NULL;
}

static TKI_NOINLINE tki_String *newstr(tk_State *L, const char *s, size_t len, uint32_t h)
{
    tki_Global *g = L->g;
    tki_StrTab *st = &g->strt;
    tki_String *ts;
    tki_String **b;
    if (len >= 0x7FFFFFFFu)
        tki_throw(L, TK_ERRMEM);
    /* Grow first: a failed allocation leaves the table unchanged. */
    if (st->count > st->mask)
        tki_strtresize(L, (st->mask + 1) * 2);
    ts = (tki_String *)tki_newobj(L, tki_strsize(len), TKI_TSTRING);
    ts->flags = 0;
    ts->pad = 0;
    ts->atom = TKI_NOATOM;
    ts->hash = h;
    ts->len = (uint32_t)len;
    memcpy(tki_strdata(ts), s, len);
    tki_strdata(ts)[len] = '\0';
    b = tki_strbucket(st, h);
    ts->chain = *b;
    *b = ts;
    st->count++;
    return ts;
}

tki_String *tki_newlstr(tk_State *L, const char *s, size_t len)
{
    tki_Global *g = L->g;
    uint32_t h = tki_hash(g->seed, s, len);
    tki_String *ts;
    for (ts = *tki_strbucket(&g->strt, h); ts != NULL; ts = ts->chain) {
        if (ts->hash == h && ts->len == len && memcmp(tki_strdata(ts), s, len) == 0) {
            /* A string the sweep has not reached yet becomes live again. */
            if (tki_isdead(g, &ts->h))
                tki_revive(g, &ts->h);
            return ts;
        }
    }
    return newstr(L, s, len, h);
}

tki_String *tki_strbegin(tk_State *L, size_t len)
{
    tki_String *ts;
    if (len >= 0x7FFFFFFFu)
        tki_throw(L, TK_ERRMEM);
    ts = (tki_String *)tki_newobj(L, tki_strsize(len), TKI_TSTRING);
    /* An orphan until interned, so an error in between leaves garbage the
       sweep frees without looking for it in the intern table. */
    ts->flags = TKI_SF_ORPHAN;
    ts->pad = 0;
    ts->atom = TKI_NOATOM;
    ts->len = (uint32_t)len;
    ts->chain = NULL;
    tki_strdata(ts)[len] = '\0';
    return ts;
}

tki_String *tki_strend(tk_State *L, tki_String *ts)
{
    tki_Global *g = L->g;
    tki_StrTab *st = &g->strt;
    uint32_t h = tki_hash(g->seed, tki_strdata(ts), ts->len);
    tki_String *o, **b;
    for (o = *tki_strbucket(st, h); o != NULL; o = o->chain) {
        if (o->hash == h && o->len == ts->len && memcmp(tki_strdata(o), tki_strdata(ts), ts->len) == 0) {
            if (tki_isdead(g, &o->h))
                tki_revive(g, &o->h);
            if (ts->h.sclass == TKI_LARGE) {
                tki_Large *lb = tki_largeof(&ts->h);
                if (g->sweeplarge == lb)
                    g->sweeplarge = lb->next;
                tki_freelarge(g, &ts->h, tki_strsize(ts->len));
            }
            return o;
        }
    }
    if (st->count > st->mask)
        tki_strtresize(L, (st->mask + 1) * 2);
    ts->hash = h;
    ts->flags = 0;
    b = tki_strbucket(st, h);
    ts->chain = *b;
    *b = ts;
    st->count++;
    return ts;
}

char *tki_sbreserve(tk_State *L, size_t n)
{
    tki_Global *g = L->g;
    if (g->sbufcap - g->sbuflen < n) {
        size_t cap = g->sbufcap ? g->sbufcap : 64;
        while (cap - g->sbuflen < n) {
            if (cap > ((size_t)-1) / 2)
                tki_throw(L, TK_ERRMEM);
            cap *= 2;
        }
        g->sbuf = (char *)tki_realloc(L, g->sbuf, g->sbufcap, cap, 0);
        g->sbufcap = cap;
    }
    return g->sbuf + g->sbuflen;
}

tki_String *tki_sbfinish(tk_State *L)
{
    tki_Global *g = L->g;
    size_t n = g->sbuflen;
    g->sbuflen = 0;
    return tki_newlstr(L, n ? g->sbuf : "", n);
}

/* ---- Numbers as text: the shortest digits that read
   back as the same double, in fixed notation when the decimal point is
   within -5..21 digits of the first digit, else d.ddde+XX. ---- */

static int putexp(char *b, int e)
{
    int n = 0;
    b[n++] = 'e';
    b[n++] = e < 0 ? '-' : '+';
    if (e < 0)
        e = -e;
    if (e >= 100)
        b[n++] = (char)('0' + e / 100);
    b[n++] = (char)('0' + e / 10 % 10);
    b[n++] = (char)('0' + e % 10);
    return n;
}

int tki_int2str(char *buf, int64_t v)
{
    char tmp[24];
    uint64_t u = v < 0 ? ~(uint64_t)v + 1 : (uint64_t)v;
    int n = 0, len = 0;
    do {
        tmp[n++] = (char)('0' + u % 10);
        u /= 10;
    } while (u);
    if (v < 0)
        buf[len++] = '-';
    while (n)
        buf[len++] = tmp[--n];
    buf[len] = 0;
    return len;
}

/* Shortest round-tripping digits of a finite nonzero |d|: *e10 is the
   exponent of the first digit. Correctly rounded 15-digit output already
   reads back for every normal double whose shortest form has at most 15
   digits, so only 16 and 17 need a second try. */
static int shortest(double d, char *dig, int *e10)
{
    char tmp[40];
    int prec, lo = d < 2.2250738585072014e-308 ? 1 : 15, n, i;
    for (prec = lo; prec <= 17; prec++) {
        snprintf(tmp, sizeof tmp, "%.*e", prec - 1, d);
        if (prec == 17 || strtod(tmp, NULL) == d)
            break;
    }
    n = 0;
    for (i = 0; tmp[i] != 'e'; i++)
        if (tmp[i] != '.')
            dig[n++] = tmp[i];
    *e10 = atoi(tmp + i + 1);
    while (n > 1 && dig[n - 1] == '0')
        n--;
    return n;
}

int tki_num2str(char *buf, double d)
{
    uint64_t bits;
    char dig[24];
    int n = 0, nd, e10, dot, i;
    memcpy(&bits, &d, 8);
    if (((bits >> 52) & 0x7FF) == 0x7FF) {
        int nan = (bits & ((1ull << 52) - 1)) != 0;
        /* NaN prints without a sign. */
        if ((bits >> 63) && !nan)
            buf[n++] = '-';
        memcpy(buf + n, nan ? "nan" : "inf", 4);
        return n + 3;
    }
    if (bits >> 63) {
        buf[n++] = '-';
        d = -d;
    }
    if (d == 0) {
        buf[n++] = '0';
        buf[n] = 0;
        return n;
    }
    if (d < 9007199254740992.0 && d == (double)(int64_t)d)
        return n + tki_int2str(buf + n, (int64_t)d);
    dig[0] = '0'; /* shortest always writes it; GCC cannot tell */
    nd = shortest(d, dig, &e10);
    dot = e10 + 1;
    if (dot >= -5 && dot <= 21) {
        if (dot <= 0) {
            buf[n++] = '0';
            buf[n++] = '.';
            for (i = 0; i < -dot; i++)
                buf[n++] = '0';
            memcpy(buf + n, dig, (size_t)nd);
            n += nd;
        } else if (dot >= nd) {
            memcpy(buf + n, dig, (size_t)nd);
            n += nd;
            for (i = nd; i < dot; i++)
                buf[n++] = '0';
        } else {
            memcpy(buf + n, dig, (size_t)dot);
            n += dot;
            buf[n++] = '.';
            memcpy(buf + n, dig + dot, (size_t)(nd - dot));
            n += nd - dot;
        }
    } else {
        buf[n++] = dig[0];
        if (nd > 1) {
            buf[n++] = '.';
            memcpy(buf + n, dig + 1, (size_t)(nd - 1));
            n += nd - 1;
        }
        n += putexp(buf + n, dot - 1);
    }
    buf[n] = 0;
    return n;
}

/* tonumber of a string: strtod (decimal, hexadecimal, inf, nan),
   surrounded by optional spaces. s is 0-terminated. */
int tki_str2num(const char *s, double *out)
{
    char *end;
    double d = strtod(s, &end);
    if (end == s)
        return 0;
    if (*end == 'x' || *end == 'X')
        d = (double)strtoul(s, &end, 16);
    while (*end == ' ' || (*end >= '\t' && *end <= '\r'))
        end++;
    if (*end != 0)
        return 0;
    *out = d;
    return 1;
}
