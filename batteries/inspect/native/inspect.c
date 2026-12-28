/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Inspect battery (docs/batteries/inspect.md): readable representations,
** the text the REPL, the debugger and the editor show too, and the module's
** registration (the rest is inspect.tork). Public API only: a function's name
** and line come from Debug.info and a thread's status from Coroutine.status,
** when the host has them.
*/
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "tork.h"
#include "tork_lib.h"
#include "tork_inspect.h"

#define LITDEPTH 4
#define LITMAX 10000 /* entries per call: bounds the cost whatever the data's shape */

/* The text so far, in a buffer object at a fixed stack slot (values come
   and go above it while tables are walked). */
typedef struct LitOut {
    tk_State *L;
    int slot, seen;
    char *p;
    size_t n, cap;
    int left;           /* entries still allowed */
} LitOut;

#define LITMAXBYTES (4u * 1024u * 1024u)

static void litput(LitOut *d, const char *s, size_t len)
{
    if (d->left < 0)
        return;
    if (len > LITMAXBYTES || d->n > LITMAXBYTES - len) {
        d->left = -1;
        return;
    }
    if (d->n + len > d->cap) {
        size_t want = d->n + len;
        size_t cap = d->cap <= SIZE_MAX / 2 && d->cap * 2 > want ? d->cap * 2 : want;
        char *nb = (char *)tk_newbuffer(d->L, cap);
        memcpy(nb, d->p, d->n);
        tk_replace(d->L, d->slot);
        d->p = nb;
        d->cap = cap;
    }
    memcpy(d->p + d->n, s, len);
    d->n += len;
}

#define litputs(d, s) litput(d, s, sizeof s - 1)

/* One more entry; 0 when the budget is spent. */
static int litentry(LitOut *d)
{
    if (d->left <= 0) {
        d->left = -1;
        return 0;
    }
    d->left--;
    return 1;
}

static void litquoted(LitOut *d, const char *s, size_t len)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t i;
    litputs(d, "\"");
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') {
            char e[2];
            e[0] = '\\';
            e[1] = (char)c;
            litput(d, e, 2);
        } else if (c == '\n') {
            litputs(d, "\\n");
        } else if (c == '\t') {
            litputs(d, "\\t");
        } else if (c == '\r') {
            litputs(d, "\\r");
        } else if (c < 32 || c == 127) {
            char e[7] = {'\\', 'u', '{', 0, 0, '}', 0};
            int k = 3;
            if (c >= 16)
                e[k++] = hex[c >> 4];
            e[k++] = hex[c & 15];
            e[k++] = '}';
            litput(d, e, (size_t)k);
        } else {
            litput(d, s + i, 1);
        }
    }
    litputs(d, "\"");
}

/* A key written bare: a name that is not a keyword. */
static int litname(const char *s, size_t len)
{
    static const char *const reserved[] = {
        "as", "async", "await", "break", "case", "catch", "class", "continue", "default", "deinit", "do",
        "else", "enum", "extension", "false", "for", "func", "guard", "if", "import", "in", "init", "is",
        "let", "nil", "override", "prefix", "private", "protocol", "public", "repeat", "return", "self",
        "static", "subscript", "super", "switch", "throw", "true", "try", "typealias", "var",
        "where", "while", NULL};
    size_t i;
    if (len == 0 || (s[0] >= '0' && s[0] <= '9'))
        return 0;
    for (i = 0; i < len; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
            return 0;
    }
    for (i = 0; reserved[i]; i++)
        if (strlen(reserved[i]) == len && memcmp(reserved[i], s, len) == 0)
            return 0;
    return 1;
}

typedef struct LitKey {
    int kind;           /* 0 a number, 1 a string, 2 anything else */
    double n;
    const char *s;
    size_t len;
    int at;             /* its index in the key list */
} LitKey;

static int litbykey(const void *a, const void *b)
{
    const LitKey *x = (const LitKey *)a, *y = (const LitKey *)b;
    if (x->kind != y->kind)
        return x->kind - y->kind;
    if (x->kind == 0)
        return x->n < y->n ? -1 : x->n > y->n;
    if (x->kind == 1) {
        size_t m = x->len < y->len ? x->len : y->len;
        int c = memcmp(x->s, y->s, m);
        return c ? c : (x->len > y->len) - (x->len < y->len);
    }
    return x->at - y->at;
}

static void litvalue(LitOut *d, int idx, int depth);

/* Calls __tostring in protected mode; 1 if it wrote a string, 0 to fall back. */
static int littostring_safe(LitOut *d, int idx)
{
    tk_State *L = d->L;
    idx = tk_absindex(L, idx);
    if (tkL_getmetafield(L, idx, "__tostring") == TK_TNIL)
        return 0;
    tk_pushvalue(L, idx);
    if (tk_pcall(L, 1, 1, TK_NOHANDLER) != TK_OK) {
        tk_pop(L, 1);
        return 0;
    }
    if (tk_type(L, -1) != TK_TSTRING) {
        tk_pop(L, 1);
        return 0;
    }
    {
        size_t sl;
        const char *s = tk_tolstring(L, -1, &sl);
        litput(d, s, sl);
    }
    tk_pop(L, 1);
    return 1;
}

/* What stands for the table at idx in the set of open tables: its address,
   as a struct cannot be a key. */
static void pushid(tk_State *L, int idx)
{
    tk_pushlightuserdata(L, (void *)(uintptr_t)tk_topointer(L, idx), 0);
}

static void littable(LitOut *d, int t, int depth)
{
    tk_State *L = d->L;
    int i, count = 0, keys, islist = 1;
    int64_t maxk = 0;
    pushid(L, t);
    if (tk_rawget(L, d->seen) != TK_TNIL) {
        tk_pop(L, 1);
        litputs(d, "<cycle>");
        return;
    }
    tk_pop(L, 1);
    if (depth >= LITDEPTH) {
        litputs(d, "[...]");
        return;
    }
    tkL_checkstack(L, 8, "dump nests too deep");
    pushid(L, t);
    tk_pushboolean(L, 1);
    tk_rawset(L, d->seen);
    if (littostring_safe(d, t)) {
        pushid(L, t);
        tk_pushnil(L);
        tk_rawset(L, d->seen);
        return;
    }
    tk_createtable(L, 0, 0);
    keys = tk_gettop(L);
    tk_pushnil(L);
    /* No more keys than can still be written (and one to know there are
       more), so the cost stays within the budget. Track whether every key is
       an integer in 1...count (no holes, no mixed keys). */
    while (tk_next(L, t) && count <= d->left) {
        tk_pop(L, 1);
        if (islist) {
            if (tk_type(L, -1) == TK_TNUMBER) {
                double kn = tk_tonumber(L, -1);
                if (kn >= 1.0 && kn <= (double)(d->left + 1) && (double)(int64_t)kn == kn) {
                    int64_t ki = (int64_t)kn;
                    if (ki > maxk)
                        maxk = ki;
                } else {
                    islist = 0;
                }
            } else {
                islist = 0;
            }
        }
        tk_pushvalue(L, -1);
        tk_rawseti(L, keys, ++count);
    }
    tk_settop(L, keys);
    if (count == 0) {
        litputs(d, "[:]");
    } else if (islist && maxk == (int64_t)count) {
        /* A list: keys 1...n. */
        litputs(d, "[");
        for (i = 1; i <= count && litentry(d); i++) {
            if (i > 1)
                litputs(d, ", ");
            tk_rawgeti(L, t, i);
            litvalue(d, tk_gettop(L), depth + 1);
            tk_pop(L, 1);
        }
        litputs(d, "]");
    } else {
        LitKey *ks = (LitKey *)tk_newbuffer(L, (size_t)count * sizeof *ks);
        for (i = 1; i <= count; i++) {
            LitKey *k = &ks[i - 1];
            int ty = tk_rawgeti(L, keys, i);
            k->at = i;
            k->kind = ty == TK_TNUMBER ? 0 : ty == TK_TSTRING ? 1 : 2;
            k->n = k->kind == 0 ? tk_tonumber(L, -1) : 0;
            k->len = 0;
            k->s = k->kind == 1 ? tk_tolstring(L, -1, &k->len) : NULL; /* kept alive by keys */
            tk_pop(L, 1);
        }
        qsort(ks, (size_t)count, sizeof *ks, litbykey);
        litputs(d, "[");
        for (i = 0; i < count && litentry(d); i++) {
            if (i > 0)
                litputs(d, ", ");
            tk_rawgeti(L, keys, ks[i].at);
            if (ks[i].kind == 1 && litname(ks[i].s, ks[i].len)) {
                litput(d, ks[i].s, ks[i].len);
            } else if (ks[i].kind == 2) {
                litputs(d, "(");
                litvalue(d, tk_gettop(L), depth + 1);
                litputs(d, ")");
            } else {
                litvalue(d, tk_gettop(L), depth + 1);
            }
            litputs(d, ": ");
            tk_rawget(L, t);
            litvalue(d, tk_gettop(L), depth + 1);
            tk_pop(L, 1);
        }
        litputs(d, "]");
    }
    tk_settop(L, keys - 1);
    pushid(L, t);
    tk_pushnil(L);
    tk_rawset(L, d->seen);
}

/* tostring of the value at idx, between before and after. */
static void littostring(LitOut *d, int idx, const char *before, const char *after)
{
    size_t len;
    const char *s = tkL_tolstring(d->L, idx, &len);
    litput(d, before, strlen(before));
    litput(d, s, len);
    litput(d, after, strlen(after));
    tk_pop(d->L, 1);
}

static void litsize(LitOut *d, size_t n)
{
    char b[24];
    int k = (int)sizeof b;
    do
        b[--k] = (char)('0' + n % 10);
    while ((n /= 10) > 0);
    litput(d, b + k, sizeof b - (size_t)k);
}

/* Buffer(n) [41 00 ...]: the size and the first LITBYTES bytes. */
#define LITBYTES 64
static void litbuffer(LitOut *d, int idx)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t len, i;
    const unsigned char *p = (const unsigned char *)tk_tobuffer(d->L, idx, &len);
    litputs(d, "Buffer(");
    litsize(d, len);
    litputs(d, ") [");
    for (i = 0; i < len && i < LITBYTES; i++) {
        char h[3];
        h[0] = ' ';
        h[1] = hex[p[i] >> 4];
        h[2] = hex[p[i] & 15];
        litput(d, i ? h : h + 1, i ? 3 : 2);
    }
    if (len > LITBYTES)
        litputs(d, " \xE2\x80\xA6");
    litputs(d, "]");
}

/* Calls the global lib.fn with the value at idx (and arg) in protected
   mode; 1 with its n results pushed, 0 (nothing pushed) when there is no
   such function or it fails. */
static int litcall(tk_State *L, const char *lib, const char *fn, int idx, const char *arg, int n)
{
    idx = tk_absindex(L, idx);
    if (tk_getglobal(L, lib) != TK_TTABLE) {
        tk_pop(L, 1);
        return 0;
    }
    tk_getfield(L, -1, fn);
    tk_remove(L, -2);
    if (!tk_isfunction(L, -1)) {
        tk_pop(L, 1);
        return 0;
    }
    tk_pushvalue(L, idx);
    if (arg)
        tk_pushstring(L, arg);
    if (tk_pcall(L, arg ? 2 : 1, n, TK_NOHANDLER) != TK_OK) {
        tk_pop(L, 1);
        return 0;
    }
    return 1;
}

/* func name (file.tork:12), or func name [C], from Debug.info. */
static void litfunction(LitOut *d, int idx)
{
    tk_State *L = d->L;
    const char *src, *name, *file;
    if (!litcall(L, "Debug", "info", idx, "sln", 3)) {
        littostring(d, idx, "", "");
        return;
    }
    if (tk_type(L, -3) != TK_TSTRING) {
        tk_pop(L, 3);
        littostring(d, idx, "", "");
        return;
    }
    src = tk_tostring(L, -3);
    name = tk_type(L, -1) == TK_TSTRING ? tk_tostring(L, -1) : NULL;
    litputs(d, "func ");
    if (name && *name) {
        litput(d, name, strlen(name));
        litputs(d, " ");
    }
    if (strcmp(src, "[C]") == 0) {
        litputs(d, "[C]");
    } else {
        double ln = tk_tonumber(L, -2);
        file = strrchr(src, '/') ? strrchr(src, '/') + 1 : src;
        litputs(d, "(");
        litput(d, file, strlen(file));
        litputs(d, ":");
        litsize(d, ln >= 0 && ln < 2147483648.0 ? (size_t)ln : 0);
        litputs(d, ")");
    }
    tk_pop(L, 3);
}

static void litvalue(LitOut *d, int idx, int depth)
{
    tk_State *L = d->L;
    size_t len;
    const char *s;
    int t = tk_type(L, idx);
    if (d->left < 0)
        return;
    if ((t == TK_TUSERDATA || t == TK_TBUFFER) && littostring_safe(d, idx))
        return;
    switch (t) {
    case TK_TSTRING:
        s = tk_tolstring(L, idx, &len);
        litquoted(d, s, len);
        return;
    case TK_TTABLE:
        littable(d, idx, depth);
        return;
    case TK_TNUMBER: {
        double n = tk_tonumber(L, idx);
        if (n != n)
            litputs(d, "0/0");
        else if (n > 1.7976931348623157e308)
            litputs(d, "Math.infinity");
        else if (n < -1.7976931348623157e308)
            litputs(d, "-Math.infinity");
        else
            littostring(d, idx, "", "");
        return;
    }
    case TK_TINTEGER:
        littostring(d, idx, "", "i");
        return;
    case TK_TVECTOR:
        littostring(d, idx, "Vector(", ")");
        return;
    case TK_TBUFFER:
        litbuffer(d, idx);
        return;
    case TK_TFUNCTION:
        litfunction(d, idx);
        return;
    case TK_TTHREAD:
        if (litcall(L, "Coroutine", "status", idx, NULL, 1) && tk_type(L, -1) == TK_TSTRING) {
            littostring(d, -1, "thread (", ")");
            tk_pop(L, 1);
        } else {
            littostring(d, idx, "", "");
        }
        return;
    case TK_TUSERDATA: case TK_TLIGHTUSERDATA: {
        /* The address tostring gives, after the type name typeof gives. */
        const char *name = tkL_typename(L, idx), *colon;
        s = tkL_tolstring(L, idx, &len);
        colon = (const char *)memchr(s, ':', len);
        litput(d, name, strlen(name));
        if (colon)
            litput(d, colon, len - (size_t)(colon - s));
        tk_pop(L, 1);
        return;
    }
    default:
        littostring(d, idx, "", "");
        return;
    }
}

const char *tork_inspect_describe(tk_State *L, int first, int last, size_t *len)
{
    LitOut d;
    int i;
    first = tk_absindex(L, first);
    last = tk_absindex(L, last);
    tkL_checkstack(L, 4, "dump");
    d.L = L;
    d.cap = 256;
    d.p = (char *)tk_newbuffer(L, d.cap);
    d.n = 0;
    d.slot = tk_gettop(L);
    d.left = LITMAX;
    tk_createtable(L, 0, 0);
    d.seen = tk_gettop(L);
    for (i = first; i <= last && d.left >= 0; i++) {
        if (i > first)
            litputs(&d, ", ");
        litvalue(&d, i, 0);
    }
    if (d.left < 0) {
        d.left = 0;
        litputs(&d, "\xE2\x80\xA6"); /* … */
    }
    tk_settop(L, d.seen - 1);
    tk_pushlstring(L, d.p, d.n);
    tk_replace(L, d.slot);
    return tk_tolstring(L, -1, len);
}

/* N.describe(...), a method call: the text of the arguments after N. */
static int describe(tk_State *L)
{
    tork_inspect_describe(L, 2, tk_gettop(L), NULL);
    return 1;
}

static const tkL_Reg native[] = {
    {"describe", describe},
    {NULL, NULL},
};

void tork_inspect_run(tk_State *L);

static int load(tk_State *L)
{
    tk_createtable(L, 0, 2); /* the module */
    tk_createtable(L, 0, 1); /* the native functions */
    tkL_register(L, NULL, native);
    tork_inspect_run(L);
    tk_pop(L, 1);
    return 1;
}

void tork_open_inspect(tk_State *L)
{
    tkL_registermodule(L, "Inspect", load);
}
