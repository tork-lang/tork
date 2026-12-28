/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Foundation's JSON (docs/batteries/foundation.md): RFC 8259 decoding into tables and
** encoding of tables, in C since it is the hot path. Errors go through the
** Tork constructor of JSONError (foundation.c).
*/
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "foundation.h"

#define MAXDEPTH 1000

/* ---- Decoding. ---- */

typedef struct Parser {
    tk_State *L;
    const char *s, *p, *e;
    int depth;
    int null;   /* stack index of JSON.null */
    int scratch; /* stack index of a buffer userdata for escaped strings */
    char *buf;
    size_t cap;
} Parser;

static void perr(Parser *ps, const char *what)
{
    const char *q;
    int line = 1, col = 1;
    for (q = ps->s; q < ps->p && q < ps->e; q++) {
        if (*q == '\n') {
            line++;
            col = 1;
        } else {
            col++;
        }
    }
    tk_pushfstring(ps->L, "%s at line %d, column %d", what, line, col);
    tkf_jsonerror(ps->L);
}

static void ws(Parser *ps)
{
    const char *p = ps->p, *e = ps->e;
    while (p < e && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t'))
        p++;
    ps->p = p;
}

static int hex4(Parser *ps, const char *p)
{
    int v = 0, i;
    if (ps->e - p < 4)
        return -1;
    for (i = 0; i < 4; i++) {
        int c = p[i];
        v <<= 4;
        if (c >= '0' && c <= '9')
            v |= c - '0';
        else if (c >= 'a' && c <= 'f')
            v |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F')
            v |= c - 'A' + 10;
        else
            return -1;
    }
    return v;
}

static char *grow(Parser *ps, size_t need)
{
    if (need > ps->cap) {
        size_t cap = ps->cap <= SIZE_MAX / 2 && ps->cap * 2 > need ? ps->cap * 2 : need;
        char *nb = (char *)tk_newuserdata(ps->L, cap);
        memcpy(nb, ps->buf, ps->cap);
        tk_replace(ps->L, ps->scratch);
        ps->buf = nb;
        ps->cap = cap;
    }
    return ps->buf;
}

static size_t utf8put(char *o, unsigned c)
{
    if (c < 0x80) {
        o[0] = (char)c;
        return 1;
    }
    if (c < 0x800) {
        o[0] = (char)(0xC0 | (c >> 6));
        o[1] = (char)(0x80 | (c & 0x3F));
        return 2;
    }
    if (c < 0x10000) {
        o[0] = (char)(0xE0 | (c >> 12));
        o[1] = (char)(0x80 | ((c >> 6) & 0x3F));
        o[2] = (char)(0x80 | (c & 0x3F));
        return 3;
    }
    o[0] = (char)(0xF0 | (c >> 18));
    o[1] = (char)(0x80 | ((c >> 12) & 0x3F));
    o[2] = (char)(0x80 | ((c >> 6) & 0x3F));
    o[3] = (char)(0x80 | (c & 0x3F));
    return 4;
}

/* A string at ps->p (the opening quote), pushed. */
static void pstring(Parser *ps)
{
    const char *p = ps->p + 1, *e = ps->e, *start = p;
    size_t n = 0;
    while (p < e && *p != '"' && *p != '\\') {
        if ((unsigned char)*p < 0x20) {
            ps->p = p;
            perr(ps, "control character in a string");
        }
        p++;
    }
    if (p < e && *p == '"') {
        tk_pushlstring(ps->L, start, (size_t)(p - start));
        ps->p = p + 1;
        return;
    }
    /* Escapes: decode into the scratch buffer. */
    n = (size_t)(p - start);
    grow(ps, n + 64);
    memcpy(ps->buf, start, n);
    while (p < e && *p != '"') {
        unsigned char c = (unsigned char)*p;
        if (n + 8 > ps->cap)
            grow(ps, n + 8);
        if (c < 0x20) {
            ps->p = p;
            perr(ps, "control character in a string");
        }
        if (c != '\\') {
            ps->buf[n++] = (char)c;
            p++;
            continue;
        }
        if (p + 1 >= e)
            break;
        switch (p[1]) {
        case '"': ps->buf[n++] = '"'; break;
        case '\\': ps->buf[n++] = '\\'; break;
        case '/': ps->buf[n++] = '/'; break;
        case 'b': ps->buf[n++] = '\b'; break;
        case 'f': ps->buf[n++] = '\f'; break;
        case 'n': ps->buf[n++] = '\n'; break;
        case 'r': ps->buf[n++] = '\r'; break;
        case 't': ps->buf[n++] = '\t'; break;
        case 'u': {
            int u = hex4(ps, p + 2);
            unsigned cp;
            if (u < 0) {
                ps->p = p;
                perr(ps, "invalid \\u escape");
            }
            cp = (unsigned)u;
            p += 4;
            if (cp >= 0xD800 && cp <= 0xDBFF) {
                int lo = p + 2 < e && p[2] == '\\' && p + 3 < e && p[3] == 'u' ? hex4(ps, p + 4) : -1;
                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + ((unsigned)lo - 0xDC00);
                    p += 6;
                } else {
                    cp = 0xFFFD; /* an unpaired surrogate */
                }
            } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                cp = 0xFFFD;
            }
            n += utf8put(ps->buf + n, cp);
            break;
        }
        default:
            ps->p = p;
            perr(ps, "invalid escape");
        }
        p += 2;
    }
    if (p >= e) {
        ps->p = p;
        perr(ps, "unterminated string");
    }
    tk_pushlstring(ps->L, ps->buf, n);
    ps->p = p + 1;
}

static void pnumber(Parser *ps)
{
    const char *p = ps->p, *e = ps->e, *start = p;
    int frac = 0;
    double v;
    if (p < e && *p == '-')
        p++;
    if (p < e && *p == '0') {
        p++;
    } else if (p < e && *p >= '1' && *p <= '9') {
        while (p < e && *p >= '0' && *p <= '9')
            p++;
    } else {
        perr(ps, "invalid number");
    }
    if (p < e && *p == '.') {
        frac = 1;
        p++;
        if (p >= e || *p < '0' || *p > '9') {
            ps->p = p;
            perr(ps, "invalid number");
        }
        while (p < e && *p >= '0' && *p <= '9')
            p++;
    }
    if (p < e && (*p == 'e' || *p == 'E')) {
        frac = 1;
        p++;
        if (p < e && (*p == '+' || *p == '-'))
            p++;
        if (p >= e || *p < '0' || *p > '9') {
            ps->p = p;
            perr(ps, "invalid number");
        }
        while (p < e && *p >= '0' && *p <= '9')
            p++;
    }
    if (!frac && p - start <= 15) {
        /* Up to 15 digits are exact as a double. */
        const char *q = start;
        int neg = *q == '-';
        double d = 0;
        if (neg)
            q++;
        for (; q < p; q++)
            d = d * 10 + (*q - '0');
        v = neg ? -d : d;
    } else {
        char tmp[64], *big = NULL;
        size_t len = (size_t)(p - start);
        char *t = tmp;
        if (len >= sizeof tmp) {
            big = (char *)tk_newuserdata(ps->L, len + 1);
            t = big;
        }
        memcpy(t, start, len);
        t[len] = 0;
        v = strtod(t, NULL);
        if (big)
            tk_pop(ps->L, 1);
        if (!isfinite(v))
            perr(ps, "number out of range");
    }
    tk_pushnumber(ps->L, v);
    ps->p = p;
}

static int literal(Parser *ps, const char *word, size_t n)
{
    if ((size_t)(ps->e - ps->p) >= n && memcmp(ps->p, word, n) == 0) {
        ps->p += n;
        return 1;
    }
    return 0;
}

/* Pushes the value at ps->p; returns 0 (and pushes nothing) for null. */
static int pvalue(Parser *ps)
{
    tk_State *L = ps->L;
    ws(ps);
    if (ps->p >= ps->e)
        perr(ps, "unexpected end of text");
    switch (*ps->p) {
    case '{': {
        if (++ps->depth > MAXDEPTH)
            perr(ps, "nesting too deep");
        tkL_checkstack(L, 4, "JSON nesting");
        ps->p++;
        tk_createtable(L, 0, 4);
        ws(ps);
        if (ps->p < ps->e && *ps->p == '}') {
            ps->p++;
            ps->depth--;
            return 1;
        }
        for (;;) {
            ws(ps);
            if (ps->p >= ps->e || *ps->p != '"')
                perr(ps, "expected a string key");
            pstring(ps);
            ws(ps);
            if (ps->p >= ps->e || *ps->p != ':')
                perr(ps, "expected ':'");
            ps->p++;
            if (pvalue(ps)) {
                tk_rawset(L, -3);
            } else {
                tk_pushnil(L);
                tk_rawset(L, -3); /* clear any earlier duplicate key */
            }
            ws(ps);
            if (ps->p < ps->e && *ps->p == ',') {
                ps->p++;
                continue;
            }
            if (ps->p < ps->e && *ps->p == '}') {
                ps->p++;
                break;
            }
            perr(ps, "expected ',' or '}'");
        }
        ps->depth--;
        return 1;
    }
    case '[': {
        int64_t i = 0;
        if (++ps->depth > MAXDEPTH)
            perr(ps, "nesting too deep");
        tkL_checkstack(L, 4, "JSON nesting");
        ps->p++;
        tk_createtable(L, 4, 0);
        ws(ps);
        if (ps->p < ps->e && *ps->p == ']') {
            ps->p++;
            ps->depth--;
            return 1;
        }
        for (;;) {
            if (!pvalue(ps))
                tk_pushvalue(L, ps->null);
            tk_rawseti(L, -2, ++i);
            ws(ps);
            if (ps->p < ps->e && *ps->p == ',') {
                ps->p++;
                continue;
            }
            if (ps->p < ps->e && *ps->p == ']') {
                ps->p++;
                break;
            }
            perr(ps, "expected ',' or ']'");
        }
        ps->depth--;
        return 1;
    }
    case '"':
        pstring(ps);
        return 1;
    case 't':
        if (literal(ps, "true", 4)) {
            tk_pushboolean(L, 1);
            return 1;
        }
        break;
    case 'f':
        if (literal(ps, "false", 5)) {
            tk_pushboolean(L, 0);
            return 1;
        }
        break;
    case 'n':
        if (literal(ps, "null", 4))
            return 0;
        break;
    default:
        if (*ps->p == '-' || (*ps->p >= '0' && *ps->p <= '9')) {
            pnumber(ps);
            return 1;
        }
    }
    perr(ps, "unexpected character");
    return 0;
}

/* decode(self, text): the value (nil for a top-level null). */
int tkf_decode(tk_State *L)
{
    Parser ps;
    size_t len;
    const char *s = tkL_checklstring(L, 2, &len);
    tk_settop(L, 2);
    tkf_pushnull(L);
    ps.L = L;
    ps.s = ps.p = s;
    ps.e = s + len;
    ps.depth = 0;
    ps.null = 3;
    ps.cap = 256;
    ps.buf = (char *)tk_newuserdata(L, ps.cap);
    ps.scratch = 4;
    if (!pvalue(&ps))
        tk_pushnil(L);
    ws(&ps);
    if (ps.p != ps.e)
        perr(&ps, "unexpected text after the value");
    return 1;
}

/* ---- Encoding. ---- */

typedef struct Out {
    tk_State *L;
    char *p;
    size_t n, cap;
    int slot;     /* the buffer userdata */
    int visiting; /* tables being encoded, for cycles */
    int null;
    int pretty, sorted;
    int depth;
} Out;

static void fail(Out *o, const char *msg)
{
    tk_pushstring(o->L, msg);
    tkf_jsonerror(o->L);
}

static void need(Out *o, size_t k)
{
    if (k > SIZE_MAX - o->n)
        fail(o, "JSON output too large");
    if (o->n + k > o->cap) {
        size_t want = o->n + k;
        size_t cap = o->cap;
        char *nb;
        while (cap < want) {
            if (cap > SIZE_MAX / 2) {
                cap = want;
                break;
            }
            cap *= 2;
        }
        nb = (char *)tk_newuserdata(o->L, cap);
        memcpy(nb, o->p, o->n);
        tk_replace(o->L, o->slot);
        o->p = nb;
        o->cap = cap;
    }
}

static void put(Out *o, const char *s, size_t k)
{
    need(o, k);
    memcpy(o->p + o->n, s, k);
    o->n += k;
}

static void newline(Out *o)
{
    int i;
    if (!o->pretty)
        return;
    need(o, 1 + 2 * (size_t)o->depth);
    o->p[o->n++] = '\n';
    for (i = 0; i < o->depth; i++) {
        o->p[o->n++] = ' ';
        o->p[o->n++] = ' ';
    }
}

static void estring(Out *o, const char *s, size_t len)
{
    static const char hexd[] = "0123456789abcdef";
    size_t i, run = 0;
    need(o, len + 2);
    o->p[o->n++] = '"';
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        const char *rep = NULL;
        char u[6];
        if (c >= 0x20 && c != '"' && c != '\\')
            continue;
        put(o, s + run, i - run);
        run = i + 1;
        switch (c) {
        case '"': rep = "\\\""; break;
        case '\\': rep = "\\\\"; break;
        case '\n': rep = "\\n"; break;
        case '\r': rep = "\\r"; break;
        case '\t': rep = "\\t"; break;
        case '\b': rep = "\\b"; break;
        case '\f': rep = "\\f"; break;
        default:
            u[0] = '\\';
            u[1] = 'u';
            u[2] = '0';
            u[3] = '0';
            u[4] = hexd[c >> 4];
            u[5] = hexd[c & 15];
            put(o, u, 6);
            continue;
        }
        put(o, rep, 2);
    }
    put(o, s + run, len - run);
    need(o, 1);
    o->p[o->n++] = '"';
}

static void enumber(Out *o, double d)
{
    char tmp[40];
    int k;
    if (d != d || d == HUGE_VAL || d == -HUGE_VAL)
        fail(o, "cannot encode NaN or an infinity");
    if (d == floor(d) && fabs(d) < 1e15) {
        long long v = (long long)d;
        char *q = tmp + sizeof tmp;
        int neg = v < 0 || (v == 0 && signbit(d));
        unsigned long long u = v < 0 ? (unsigned long long)(-v) : (unsigned long long)v;
        do {
            *--q = (char)('0' + u % 10);
            u /= 10;
        } while (u);
        if (neg)
            *--q = '-';
        put(o, q, (size_t)(tmp + sizeof tmp - q));
        return;
    }
    k = snprintf(tmp, sizeof tmp, "%.15g", d);
    if (strtod(tmp, NULL) != d)
        k = snprintf(tmp, sizeof tmp, "%.17g", d);
    put(o, tmp, (size_t)k);
}

static void evalue(Out *o, int idx);

typedef struct JsonKey {
    const char *s;
    size_t len;
} JsonKey;

static int cmpkeys(const void *a, const void *b)
{
    const JsonKey *ka = (const JsonKey *)a, *kb = (const JsonKey *)b;
    size_t n = ka->len < kb->len ? ka->len : kb->len;
    int r = n ? memcmp(ka->s, kb->s, n) : 0;
    return r != 0 ? r : (ka->len < kb->len ? -1 : ka->len > kb->len ? 1 : 0);
}

static void eobject(Out *o, int t, int order)
{
    tk_State *L = o->L;
    int first = 1;
    put(o, "{", 1);
    o->depth++;
    if (order) {
        /* An ordered dictionary: keys in the array at order. */
        size_t n = tk_objlen(L, order), i;
        for (i = 1; i <= n; i++) {
            size_t kl;
            const char *k;
            tk_rawgeti(L, order, (int64_t)i);
            if (tk_type(L, -1) != TK_TSTRING)
                fail(o, "object keys must be strings");
            if (!first)
                put(o, ",", 1);
            first = 0;
            newline(o);
            k = tk_tolstring(L, -1, &kl);
            estring(o, k, kl);
            put(o, o->pretty ? ": " : ":", o->pretty ? 2 : 1);
            tk_rawget(L, t);
            evalue(o, tk_gettop(L));
            tk_pop(L, 1);
        }
    } else if (o->sorted) {
        size_t n = 0, i;
        JsonKey *keys;
        tk_pushnil(L);
        while (tk_next(L, t)) {
            tk_pop(L, 1);
            n++;
        }
        if (n > SIZE_MAX / sizeof(JsonKey) - 1)
            fail(o, "too many object keys");
        keys = (JsonKey *)tk_newuserdata(L, n * sizeof(JsonKey) + 1);
        n = 0;
        tk_pushnil(L);
        while (tk_next(L, t)) {
            tk_pop(L, 1);
            keys[n].s = tk_tolstring(L, -1, &keys[n].len); /* still a key of t */
            n++;
        }
        if (n > 1)
            qsort(keys, n, sizeof(JsonKey), cmpkeys);
        for (i = 0; i < n; i++) {
            if (!first)
                put(o, ",", 1);
            first = 0;
            newline(o);
            estring(o, keys[i].s, keys[i].len);
            put(o, o->pretty ? ": " : ":", o->pretty ? 2 : 1);
            tk_pushlstring(L, keys[i].s, keys[i].len);
            tk_rawget(L, t);
            evalue(o, tk_gettop(L));
            tk_pop(L, 1);
        }
        tk_pop(L, 1);
    } else {
        tk_pushnil(L);
        while (tk_next(L, t)) {
            size_t kl;
            const char *k = tk_tolstring(L, -2, &kl);
            if (!first)
                put(o, ",", 1);
            first = 0;
            newline(o);
            estring(o, k, kl);
            put(o, o->pretty ? ": " : ":", o->pretty ? 2 : 1);
            evalue(o, tk_gettop(L));
            tk_pop(L, 1);
        }
    }
    o->depth--;
    if (!first)
        newline(o);
    put(o, "}", 1);
}

/* What stands for the table at idx in the set of open tables: its address,
   as a struct cannot be a key. */
static void pushid(tk_State *L, int idx)
{
    tk_pushlightuserdata(L, (void *)(uintptr_t)tk_topointer(L, idx), 0);
}

static void etable(Out *o, int t)
{
    tk_State *L = o->L;
    size_t n, count = 0, i;
    int ints = 1, strs = 1, order = 0;
    int orig = t;
    if (tk_rawequal(L, t, o->null)) {
        put(o, "null", 4);
        return;
    }
    if (o->depth >= MAXDEPTH)
        fail(o, "nesting too deep");
    tkL_checkstack(L, 8, "JSON nesting");
    pushid(L, orig);
    if (tk_rawget(L, o->visiting) != TK_TNIL)
        fail(o, "cannot encode a table that contains itself");
    tk_pop(L, 1);
    pushid(L, orig);
    tk_pushboolean(L, 1);
    tk_rawset(L, o->visiting);
    /* A Foundation collection gives its contents (and an order). */
    if (tkL_getmetafield(L, orig, "__jsonvalue")) {
        tk_pushvalue(L, orig);
        tk_call(L, 1, 2);
        if (tk_type(L, -2) != TK_TTABLE)
            fail(o, "__jsonvalue must give a table");
        t = tk_gettop(L) - 1;
        if (tk_type(L, -1) == TK_TTABLE)
            order = t + 1;
        if (!tk_rawequal(L, t, orig)) {
            pushid(L, t);
            if (tk_rawget(L, o->visiting) != TK_TNIL)
                fail(o, "cannot encode a table that contains itself");
            tk_pop(L, 1);
            pushid(L, t);
            tk_pushboolean(L, 1);
            tk_rawset(L, o->visiting);
        }
    }
    n = tk_objlen(L, t);
    if (!order) {
        tk_pushnil(L);
        while (tk_next(L, t)) {
            int kt = tk_type(L, -2);
            count++;
            if (kt == TK_TSTRING) {
                ints = 0;
            } else if (kt == TK_TNUMBER) {
                double k = tk_tonumber(L, -2);
                strs = 0;
                if (k != floor(k) || k < 1 || k > (double)n)
                    ints = 0;
            } else {
                ints = strs = 0;
            }
            tk_pop(L, 1);
        }
    }
    if (order || (count > 0 && !ints)) {
        if (!order && !strs)
            fail(o, "a table must have keys 1...n (an array) or only string keys (an object)");
        eobject(o, t, order);
    } else {
        if (count != n)
            fail(o, "a table must have keys 1...n (an array) or only string keys (an object)");
        put(o, "[", 1);
        o->depth++;
        for (i = 1; i <= n; i++) {
            if (i > 1)
                put(o, ",", 1);
            newline(o);
            tk_rawgeti(L, t, (int64_t)i);
            evalue(o, tk_gettop(L));
            tk_pop(L, 1);
        }
        o->depth--;
        if (n)
            newline(o);
        put(o, "]", 1);
    }
    pushid(L, t);
    tk_pushnil(L);
    tk_rawset(L, o->visiting);
    if (t != orig) {
        pushid(L, orig);
        tk_pushnil(L);
        tk_rawset(L, o->visiting);
    }
}

static void evalue(Out *o, int idx)
{
    tk_State *L = o->L;
    int top = tk_gettop(L);
    switch (tk_type(L, idx)) {
    case TK_TNIL:
        put(o, "null", 4);
        break;
    case TK_TBOOLEAN:
        if (tk_toboolean(L, idx))
            put(o, "true", 4);
        else
            put(o, "false", 5);
        break;
    case TK_TNUMBER:
        enumber(o, tk_tonumber(L, idx));
        break;
    case TK_TINTEGER: {
        char tmp[32];
        int k = snprintf(tmp, sizeof tmp, "%lld", (long long)tk_tointeger(L, idx));
        put(o, tmp, (size_t)k);
        break;
    }
    case TK_TSTRING: {
        size_t len;
        const char *s = tk_tolstring(L, idx, &len);
        estring(o, s, len);
        break;
    }
    case TK_TTABLE:
        etable(o, idx);
        break;
    default:
        tk_pushfstring(L, "cannot encode a %s", tkL_typename(L, idx));
        tkf_jsonerror(L);
    }
    tk_settop(L, top);
}

/* encode(self, value, options): the text. */
int tkf_encode(tk_State *L)
{
    Out o;
    tk_settop(L, 3);
    o.L = L;
    o.pretty = o.sorted = 0;
    if (tk_type(L, 3) == TK_TTABLE) {
        tk_getfield(L, 3, "prettyPrinted");
        o.pretty = tk_toboolean(L, -1);
        tk_getfield(L, 3, "sortedKeys");
        o.sorted = tk_toboolean(L, -1);
        tk_pop(L, 2);
    }
    tkf_pushnull(L);
    o.null = 4;
    tk_createtable(L, 0, 0);
    o.visiting = 5;
    o.cap = 256;
    o.n = 0;
    o.p = (char *)tk_newuserdata(L, o.cap);
    o.slot = 6;
    o.depth = 0;
    evalue(&o, 2);
    tk_pushlstring(L, o.p, o.n);
    return 1;
}
