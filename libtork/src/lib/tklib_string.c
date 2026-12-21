/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The string library (docs/library/README.md), with its own pattern
** matcher. byte, char and
** len also have BUILTIN versions (docs/library/README.md).
*/
#include <ctype.h>
#include <stdio.h>

#include "tork_lib.h"
#include "tk_gc.h"
#include "tk_string.h"
#include "tklib_builtins.h"

#ifndef TORK_NO_LIB_STRING

#define MAXSTR ((size_t)1 << 30) /* longest result rep and pack build */

/* ---- A result buffer for functions that may run Tork code while they
   build (gsub, format): it starts on the C stack and moves into a userdata
   held in a stack slot, so an error frees it. ---- */

typedef struct Buf {
    tk_State *L;
    char *p;
    size_t n, cap;
    int slot;
    char local[256];
} Buf;

static void bufinit(tk_State *L, Buf *b)
{
    b->L = L;
    b->p = b->local;
    b->n = 0;
    b->cap = sizeof b->local;
    tk_pushnil(L);
    b->slot = tk_gettop(L);
}

static char *bufroom(Buf *b, size_t k)
{
    if (b->cap - b->n < k) {
        tk_State *L = b->L;
        size_t cap = b->cap * 2;
        tki_Udata *u;
        if (k > MAXSTR || b->n + k > MAXSTR)
            tkL_error(L, "resulting string too large");
        while (cap - b->n < k)
            cap *= 2;
        tki_gccheck(L);
        u = tki_newudata(L, cap, TKI_UTAG_PROXY);
        memcpy(tki_uddata(u), b->p, b->n);
        tki_setobj(L->stack + L->ci->base + b->slot - 1, u, TKI_TUSERDATA);
        b->p = (char *)tki_uddata(u);
        b->cap = cap;
    }
    return b->p + b->n;
}

static void bufadd(Buf *b, const char *s, size_t k)
{
    memcpy(bufroom(b, k), s, k);
    b->n += k;
}

static void bufchar(Buf *b, char c)
{
    *bufroom(b, 1) = c;
    b->n++;
}

/* Adds the value on top of the stack, a string or number, and pops it. */
static void bufaddtop(Buf *b)
{
    size_t k;
    const char *s = tk_tolstring(b->L, -1, &k);
    bufadd(b, s, k);
    tk_pop(b->L, 1);
}

static void bufpush(Buf *b)
{
    tk_pushlstring(b->L, b->p, b->n);
}

/* ---- Simple functions. ---- */

/* byte(s, i = 1, j = i): the bytes at positions i through j. */
static int s_byte(tk_State *L)
{
    size_t len;
    const char *s = tkL_checklstring(L, 1, &len);
    int64_t i = tki_spos(tkL_optint(L, 2, 1), (int64_t)len);
    int64_t j = tki_spos(tkL_optint(L, 3, (int)i), (int64_t)len);
    int n, k;
    if (i < 1)
        i = 1;
    if (j > (int64_t)len)
        j = (int64_t)len;
    if (i > j)
        return 0;
    n = (int)(j - i + 1);
    if (!tk_checkstack(L, n))
        tkL_error(L, "string slice too long");
    for (k = 0; k < n; k++)
        tk_pushnumber(L, (unsigned char)s[i - 1 + k]);
    return n;
}

static int s_char(tk_State *L)
{
    int n = tk_gettop(L), i;
    char *p;
    tki_gccheck(L);
    p = tki_sbreserve(L, (size_t)n);
    for (i = 0; i < n; i++) {
        int c = tkL_checkint(L, i + 1);
        tkL_argcheck(L, (unsigned char)c == c, i + 1, "invalid value");
        p[i] = (char)c;
    }
    tki_sbadvance(L->g, (size_t)n);
    tki_setstr(L->top, tki_sbfinish(L));
    L->top++;
    return 1;
}

/* sub(s, i, j = -1): positions i through j. */
static int s_sub(tk_State *L)
{
    size_t len;
    const char *s = tkL_checklstring(L, 1, &len);
    int64_t i = tki_spos(tkL_checkint(L, 2), (int64_t)len);
    int64_t j = tki_spos(tkL_optint(L, 3, -1), (int64_t)len);
    if (i < 1)
        i = 1;
    if (j > (int64_t)len)
        j = (int64_t)len;
    if (i <= j)
        tk_pushlstring(L, s + i - 1, (size_t)(j - i + 1));
    else
        tk_pushlstring(L, "", 0);
    return 1;
}

/* lower, upper and reverse: one pass into the scratch buffer. */
/* String.repeating(s, n, sep), String(repeating: s, count: n, separator: sep). */
static int s_rep(tk_State *L)
{
    size_t len, total, done, lsep;
    const char *s = tkL_checklstring(L, 1, &len);
    int n = tkL_checkint(L, 2);
    const char *sep = tkL_optlstring(L, 3, "", &lsep);
    char *p;
    if (n <= 0 || (len == 0 && lsep == 0)) {
        tk_pushlstring(L, "", 0);
        return 1;
    }
    if (lsep > 0) {
        Buf b;
        int i;
        if (len + lsep > MAXSTR / (size_t)n)
            tkL_error(L, "resulting string too large");
        bufinit(L, &b);
        for (i = 0; i < n; i++) {
            if (i > 0)
                bufadd(&b, sep, lsep);
            bufadd(&b, s, len);
        }
        bufpush(&b);
        return 1;
    }
    if (len > MAXSTR / (size_t)n)
        tkL_error(L, "resulting string too large");
    total = len * (size_t)n;
    tki_gccheck(L);
    p = tki_sbreserve(L, total);
    memcpy(p, s, len);
    /* Double the filled part until the rest fits in one copy. */
    for (done = len; done < total; done *= 2)
        memcpy(p + done, p, done < total - done ? done : total - done);
    tki_sbadvance(L->g, total);
    tki_setstr(L->top, tki_sbfinish(L));
    L->top++;
    return 1;
}

/* split(s, sep = ","): the pieces between separators; an empty separator
   gives every byte. */
static int s_split(tk_State *L)
{
    size_t len, seplen;
    const char *s = tkL_checklstring(L, 1, &len);
    const char *sep = tkL_optlstring(L, 2, ",", &seplen);
    const char *end = s + len, *start = s, *q;
    int n = 0;
    if (seplen == 0) {
        tk_createtable(L, (int)len, 0);
        for (q = s; q < end; q++) {
            tk_pushlstring(L, q, 1);
            tk_rawseti(L, -2, ++n);
        }
        return 1;
    }
    if (seplen == 1) {
        int count = 1;
        for (q = s; (q = (const char *)memchr(q, sep[0], (size_t)(end - q))) != NULL; q++)
            count++;
        tk_createtable(L, count, 0);
        for (; (q = (const char *)memchr(start, sep[0], (size_t)(end - start))) != NULL; start = q + 1) {
            tk_pushlstring(L, start, (size_t)(q - start));
            tk_rawseti(L, -2, ++n);
        }
    } else {
        tk_createtable(L, 0, 0);
        if (seplen <= len) {
            for (q = s; q <= end - seplen;) {
                if (q[0] == sep[0] && memcmp(q, sep, seplen) == 0) {
                    tk_pushlstring(L, start, (size_t)(q - start));
                    tk_rawseti(L, -2, ++n);
                    start = q = q + seplen;
                } else {
                    q++;
                }
            }
        }
    }
    tk_pushlstring(L, start, (size_t)(end - start));
    tk_rawseti(L, -2, ++n);
    return 1;
}

/* ---- Patterns (character classes, sets, the four repetitions,
   anchors, captures, back-references, %b and %f). ---- */

#define MAXCAPTURES 32
#define MAXMATCHDEPTH 200
#define CAP_OPEN (-1)  /* a capture not closed yet */
#define CAP_POS (-2)   /* a position capture, () */

typedef struct Matcher {
    tk_State *L;
    const char *src, *send; /* the subject */
    const char *pend;       /* the end of the pattern */
    int depth;              /* recursion left before "pattern too complex" */
    int ncap;
    struct {
        const char *at;
        ptrdiff_t len;      /* or CAP_OPEN, CAP_POS */
    } cap[MAXCAPTURES];
} Matcher;

static const char *domatch(Matcher *m, const char *s, const char *p);

/* Whether c is in the class letter cl (%a, %d, ...); an upper-case letter
   is the complement; any other character stands for itself. */
static int inclass(int c, int cl)
{
    int r;
    switch (cl | 0x20) {
    case 'a': r = isalpha(c); break;
    case 'c': r = iscntrl(c); break;
    case 'd': r = isdigit(c); break;
    case 'g': r = isgraph(c); break;
    case 'l': r = islower(c); break;
    case 'p': r = ispunct(c); break;
    case 's': r = isspace(c); break;
    case 'u': r = isupper(c); break;
    case 'w': r = isalnum(c); break;
    case 'x': r = isxdigit(c); break;
    case 'z': r = c == 0; break;
    default: return cl == c;
    }
    /* cl is a letter here: lower case keeps the class, upper case negates it. */
    return (cl & 0x20) ? r != 0 : r == 0;
}

/* From q, past the characters whose membership in class cl (as inclass)
   is want: the class is chosen once, not per character. */
#define SPAN(test) \
    do { \
        while (q < e && ((test) != 0) == want) \
            q++; \
    } while (0)
#define CTYPESPAN(fn) SPAN(((fn)((unsigned char)*q) != 0) == keep)
static const char *classspan(const char *q, const char *e, int cl, int want)
{
    int keep = (cl & 0x20) != 0;   /* upper case negates the class */
    switch (cl | 0x20) {
    case 'a': CTYPESPAN(isalpha); break;
    case 'c': CTYPESPAN(iscntrl); break;
    case 'd': CTYPESPAN(isdigit); break;
    case 'g': CTYPESPAN(isgraph); break;
    case 'l': CTYPESPAN(islower); break;
    case 'p': CTYPESPAN(ispunct); break;
    case 's': CTYPESPAN(isspace); break;
    case 'u': CTYPESPAN(isupper); break;
    case 'w': CTYPESPAN(isalnum); break;
    case 'x': CTYPESPAN(isxdigit); break;
    case 'z': SPAN((*q == 0) == keep); break;
    default: SPAN((unsigned char)*q == cl); break;
    }
    return q;
}
#undef CTYPESPAN
#undef SPAN

/* Whether c is in the set from p ('[') to last (its ']'). */
static int inset(int c, const char *p, const char *last)
{
    int yes = 1;
    if (p[1] == '^') {
        yes = 0;
        p++;
    }
    for (p++; p < last; p++) {
        if (*p == '%') {
            p++;
            if (inclass(c, (unsigned char)*p))
                return yes;
        } else if (p[1] == '-' && p + 2 < last) {
            if ((unsigned char)p[0] <= c && c <= (unsigned char)p[2])
                return yes;
            p += 2;
        } else if ((unsigned char)*p == c) {
            return yes;
        }
    }
    return !yes;
}

/* The end of the single-character item at p. */
static const char *itemend(Matcher *m, const char *p)
{
    char c = *p++;
    if (c == '%') {
        if (p == m->pend)
            tkL_error(m->L, "malformed pattern (ends with '%%')");
        return p + 1;
    }
    if (c == '[') {
        if (*p == '^')
            p++;
        do {
            if (p == m->pend)
                tkL_error(m->L, "malformed pattern (missing ']')");
            if (*p++ == '%' && p < m->pend)
                p++;
        } while (*p != ']');
        return p + 1;
    }
    return p;
}

/* Whether the item p..ep matches the character at s. */
static int itemmatch(const Matcher *m, const char *s, const char *p, const char *ep)
{
    int c;
    if (s >= m->send)
        return 0;
    c = (unsigned char)*s;
    switch (*p) {
    case '.': return 1;
    case '%': return inclass(c, (unsigned char)p[1]);
    case '[': return inset(c, p, ep - 1);
    default: return (unsigned char)*p == c;
    }
}

/* %bxy at p: the balanced run starting at s, or NULL. */
static const char *balanced(Matcher *m, const char *s, const char *p)
{
    int depth = 1;
    if (p >= m->pend - 1)
        tkL_error(m->L, "malformed pattern (missing arguments to '%%b')");
    if (s >= m->send || *s != p[0])
        return NULL;
    while (++s < m->send) {
        if (*s == p[1]) {
            if (--depth == 0)
                return s + 1;
        } else if (*s == p[0]) {
            depth++;
        }
    }
    return NULL;
}

/* How many characters from s match the item p..ep in a row. */
static ptrdiff_t itemrun(const Matcher *m, const char *s, const char *p, const char *ep)
{
    const char *q = s;
    switch (*p) {
    case '.':
        return m->send - s;
    case '%':
        q = classspan(q, m->send, (unsigned char)p[1], 1);
        break;
    case '[':
        while (q < m->send && inset((unsigned char)*q, p, ep - 1))
            q++;
        break;
    default:
        while (q < m->send && *q == *p)
            q++;
        break;
    }
    return q - s;
}

/* Greedy repetition: as many as match, then back off one at a time. */
static const char *greedy(Matcher *m, const char *s, const char *p, const char *ep)
{
    ptrdiff_t n = itemrun(m, s, p, ep);
    for (; n >= 0; n--) {
        const char *r = domatch(m, s + n, ep + 1);
        if (r)
            return r;
    }
    return NULL;
}

/* Lazy repetition: as few as let the rest match. */
static const char *lazy(Matcher *m, const char *s, const char *p, const char *ep)
{
    for (;;) {
        const char *r = domatch(m, s, ep + 1);
        if (r)
            return r;
        if (!itemmatch(m, s, p, ep))
            return NULL;
        s++;
    }
}

static const char *opencapture(Matcher *m, const char *s, const char *p, ptrdiff_t what)
{
    const char *r;
    if (m->ncap >= MAXCAPTURES)
        tkL_error(m->L, "too many captures");
    m->cap[m->ncap].at = s;
    m->cap[m->ncap].len = what;
    m->ncap++;
    r = domatch(m, s, p);
    if (r == NULL)
        m->ncap--;
    return r;
}

static const char *closecapture(Matcher *m, const char *s, const char *p)
{
    int i;
    const char *r;
    for (i = m->ncap - 1; i >= 0 && m->cap[i].len != CAP_OPEN; i--)
        ;
    if (i < 0)
        tkL_error(m->L, "invalid pattern capture");
    m->cap[i].len = s - m->cap[i].at;
    r = domatch(m, s, p);
    if (r == NULL)
        m->cap[i].len = CAP_OPEN;
    return r;
}

/* %1..%9 in a pattern: the text of that capture again. */
static const char *backref(Matcher *m, const char *s, int digit)
{
    int i = digit - '1';
    size_t len;
    if (i < 0 || i >= m->ncap || m->cap[i].len < 0)
        tkL_error(m->L, "invalid capture index %%%d", i + 1);
    len = (size_t)m->cap[i].len;
    if ((size_t)(m->send - s) >= len && memcmp(m->cap[i].at, s, len) == 0)
        return s + len;
    return NULL;
}

/* A requested interrupt is honoured during a long match; the
   callback may raise but not yield. */
static void matchinterrupt(tk_State *L)
{
    if (tki_unlikely(L->g->interruptreq)) {
        L->nccalls++;
        tki_interrupt(L);
        L->nccalls--;
    }
}

/* The end of a match of p at s, or NULL. */
static const char *domatch(Matcher *m, const char *s, const char *p)
{
    if (m->depth-- == 0)
        tkL_error(m->L, "pattern too complex");
    matchinterrupt(m->L);
    while (p != m->pend) {
        const char *ep;
        switch (*p) {
        case '(':
            s = p[1] == ')' ? opencapture(m, s, p + 2, CAP_POS) : opencapture(m, s, p + 1, CAP_OPEN);
            goto done;
        case ')':
            s = closecapture(m, s, p + 1);
            goto done;
        case '$':
            if (p + 1 == m->pend) {
                if (s != m->send)
                    s = NULL;
                goto done;
            }
            break;
        case '%':
            if (p[1] == 'b') {
                s = balanced(m, s, p + 2);
                if (s == NULL)
                    goto done;
                p += 4;
                continue;
            }
            if (p[1] == 'f') {
                int prev;
                p += 2;
                if (*p != '[')
                    tkL_error(m->L, "missing '[' after '%%f' in pattern");
                ep = itemend(m, p);
                prev = s == m->src ? 0 : (unsigned char)s[-1];
                if (inset(prev, p, ep - 1) || !inset(s < m->send ? (unsigned char)*s : 0, p, ep - 1)) {
                    s = NULL;
                    goto done;
                }
                p = ep;
                continue;
            }
            if (isdigit((unsigned char)p[1])) {
                s = backref(m, s, (unsigned char)p[1]);
                if (s == NULL)
                    goto done;
                p += 2;
                continue;
            }
            break;
        default:
            break;
        }
        /* A single-character item, with an optional repetition. */
        ep = itemend(m, p);
        if (!itemmatch(m, s, p, ep)) {
            if (*ep == '*' || *ep == '?' || *ep == '-') {
                p = ep + 1;
                continue;
            }
            s = NULL;
            goto done;
        }
        switch (*ep) {
        case '?': {
            const char *r = domatch(m, s + 1, ep + 1);
            if (r) {
                s = r;
                goto done;
            }
            p = ep + 1;
            continue;
        }
        case '+':
            s = greedy(m, s + 1, p, ep);
            goto done;
        case '*':
            s = greedy(m, s, p, ep);
            goto done;
        case '-':
            s = lazy(m, s, p, ep);
            goto done;
        default:
            s++;
            p = ep;
            continue;
        }
    }
done:
    m->depth++;
    return s;
}

/* The pattern's first item after the captures it opens, when every match
   starts with a character it matches (it has no '*', '?' or '-'), or
   NULL; *ep its end. Called where a match is tried at once, so its errors
   are domatch's. */
static const char *leaditem(Matcher *m, const char *p, const char **ep)
{
    while (p < m->pend && *p == '(')
        p += p + 1 < m->pend && p[1] == ')' ? 2 : 1;
    if (p >= m->pend || *p == '.' || *p == ')' || *p == '$' ||
        (*p == '%' && p + 1 < m->pend && (p[1] == 'b' || p[1] == 'f' || isdigit((unsigned char)p[1]))))
        return NULL;
    *ep = itemend(m, p);
    return *ep < m->pend && (**ep == '*' || **ep == '?' || **ep == '-') ? NULL : p;
}

/* From s, the first position the lead item (or NULL for any) matches;
   NULL when none is left, so no match can start. */
static const char *skipto(const Matcher *m, const char *s, const char *lead, const char *ep)
{
    if (lead == NULL)
        return s;
    if (*lead == '%')
        s = classspan(s, m->send, (unsigned char)lead[1], 0);
    else if (*lead != '[')
        return s < m->send ? (const char *)memchr(s, *lead, (size_t)(m->send - s)) : NULL;
    else
        while (s < m->send && !itemmatch(m, s, lead, ep))
            s++;
    return s < m->send ? s : NULL;
}

static void matcherinit(Matcher *m, tk_State *L, const char *s, size_t ls, const char *p, size_t lp)
{
    m->L = L;
    m->src = s;
    m->send = s + ls;
    m->pend = p + lp;
    m->depth = MAXMATCHDEPTH;
    m->ncap = 0;
}

/* Pushes capture i of the match s..e: the whole match when the pattern has
   no captures and i is 0. */
static void pushcapture(Matcher *m, int i, const char *s, const char *e)
{
    if (i >= m->ncap) {
        if (i != 0)
            tkL_error(m->L, "invalid capture index");
        tk_pushlstring(m->L, s, (size_t)(e - s));
        return;
    }
    if (m->cap[i].len == CAP_OPEN)
        tkL_error(m->L, "unfinished capture");
    if (m->cap[i].len == CAP_POS)
        tk_pushnumber(m->L, (double)(m->cap[i].at - m->src + 1));
    else
        tk_pushlstring(m->L, m->cap[i].at, (size_t)m->cap[i].len);
}

/* Pushes every capture, or the whole match when there are none and s is
   given; returns how many. */
static int pushcaptures(Matcher *m, const char *s, const char *e)
{
    int n = m->ncap == 0 && s ? 1 : m->ncap, i;
    if (!tk_checkstack(m->L, n))
        tkL_error(m->L, "too many captures");
    for (i = 0; i < n; i++)
        pushcapture(m, i, s, e);
    return n;
}

/* Whether the pattern has no special characters, so find can search for
   it as plain text. */
static int plainpattern(const char *p, size_t lp)
{
    size_t i;
    for (i = 0; i < lp; i++)
        if (memchr("^$*+?.([%-", p[i], 10))
            return 0;
    return 1;
}

/* The first occurrence of p (lp bytes) in s (ls bytes), or NULL. */
static const char *findplain(const char *s, size_t ls, const char *p, size_t lp)
{
    const char *end, *q;
    if (lp == 0)
        return s;
    if (lp > ls)
        return NULL;
    end = s + (ls - lp);
    for (q = s; q <= end; q++) {
        q = (const char *)memchr(q, p[0], (size_t)(end - q) + 1);
        if (q == NULL)
            return NULL;
        if (memcmp(q + 1, p + 1, lp - 1) == 0)
            return q;
    }
    return NULL;
}

static int findormatch(tk_State *L, int find)
{
    size_t ls, lp;
    const char *s = tkL_checklstring(L, 1, &ls);
    const char *p = tkL_checklstring(L, 2, &lp);
    int64_t init = tki_spos(tkL_optint(L, 3, 1), (int64_t)ls);
    if (init < 1)
        init = 1;
    else if (init > (int64_t)ls + 1) {
        tk_pushnil(L);
        return 1;
    }
    if (find && (tk_toboolean(L, 4) || plainpattern(p, lp))) {
        const char *at = findplain(s + init - 1, ls - (size_t)(init - 1), p, lp);
        if (at) {
            tk_pushnumber(L, (double)(at - s + 1));
            tk_pushnumber(L, (double)(at - s + (ptrdiff_t)lp));
            return 2;
        }
    } else {
        Matcher m;
        const char *at = s + init - 1;
        int anchored = lp > 0 && *p == '^';
        if (anchored) {
            p++;
            lp--;
        }
        const char *lead, *lend = NULL;
        matcherinit(&m, L, s, ls, p, lp);
        lead = anchored ? NULL : leaditem(&m, p, &lend);
        do {
            const char *e;
            if ((at = skipto(&m, at, lead, lend)) == NULL)
                break;
            m.ncap = 0;
            if ((e = domatch(&m, at, p)) != NULL) {
                if (!find)
                    return pushcaptures(&m, at, e);
                tk_pushnumber(L, (double)(at - s + 1));
                tk_pushnumber(L, (double)(e - s));
                return pushcaptures(&m, NULL, NULL) + 2;
            }
        } while (at++ < m.send && !anchored);
    }
    tk_pushnil(L);
    return 1;
}

static int s_find(tk_State *L) { return findormatch(L, 1); }
static int s_match(tk_State *L) { return findormatch(L, 0); }

/* The iterator of gmatch: subject, pattern and the next start position in
   its upvalues. */
static int gmatchstep(tk_State *L)
{
    size_t ls, lp;
    const char *s = tk_tolstring(L, tk_upvalueindex(1), &ls);
    const char *p = tk_tolstring(L, tk_upvalueindex(2), &lp);
    const char *at, *lead = NULL, *lend = NULL;
    Matcher m;
    matcherinit(&m, L, s, ls, p, lp);
    at = s + (size_t)tk_tonumber(L, tk_upvalueindex(3));
    if (at <= m.send)
        lead = leaditem(&m, p, &lend);
    for (; at <= m.send; at++) {
        const char *e;
        if ((at = skipto(&m, at, lead, lend)) == NULL)
            break;
        m.ncap = 0;
        if ((e = domatch(&m, at, p)) != NULL) {
            /* An empty match moves on by one. */
            tk_pushnumber(L, (double)(e - s + (e == at)));
            tk_replace(L, tk_upvalueindex(3));
            return pushcaptures(&m, at, e);
        }
    }
    return 0;
}

static int s_gmatch(tk_State *L)
{
    tkL_checkstring(L, 1);
    tkL_checkstring(L, 2);
    tk_settop(L, 2);
    tk_pushnumber(L, 0);
    tk_pushcclosure(L, gmatchstep, NULL, 3);
    return 1;
}

/* A replacement string: %0..%9 insert captures, %% a percent sign. */
static void addtemplate(Matcher *m, Buf *b, const char *s, const char *e)
{
    size_t lr, i;
    const char *r = tk_tolstring(m->L, 3, &lr);
    for (i = 0; i < lr; i++) {
        char c = r[i];
        if (c != '%') {
            bufchar(b, c);
            continue;
        }
        c = r[++i];
        if (c == '0') {
            bufadd(b, s, (size_t)(e - s));
        } else if (isdigit((unsigned char)c)) {
            pushcapture(m, c - '1', s, e);
            bufaddtop(b);
        } else if (c == '%') {
            bufchar(b, c);
        } else {
            tkL_error(m->L, "invalid use of '%%' in replacement string");
        }
    }
}

static void addreplacement(Matcher *m, Buf *b, const char *s, const char *e, int kind)
{
    tk_State *L = m->L;
    if (kind == TK_TFUNCTION) {
        int n;
        tk_pushvalue(L, 3);
        n = pushcaptures(m, s, e);
        tk_call(L, n, 1);
    } else if (kind == TK_TTABLE) {
        pushcapture(m, 0, s, e);
        tk_gettable(L, 3);
    } else {
        addtemplate(m, b, s, e);
        return;
    }
    if (!tk_toboolean(L, -1)) {
        /* nil or false keeps the original text. */
        tk_pop(L, 1);
        bufadd(b, s, (size_t)(e - s));
    } else if (!tk_isstring(L, -1)) {
        tkL_error(L, "invalid replacement value (a %s)", tkL_typename(L, -1));
    } else {
        bufaddtop(b);
    }
}

static int s_gsub(tk_State *L)
{
    size_t ls, lp;
    const char *s = tkL_checklstring(L, 1, &ls);
    const char *p = tkL_checklstring(L, 2, &lp);
    int kind = tk_type(L, 3);
    int max = tkL_optint(L, 4, ls < 0x7FFFFFFF ? (int)ls + 1 : 0x7FFFFFFF), n = 0, anchored;
    const char *lead = NULL, *lend = NULL;
    Matcher m;
    Buf b;
    if (kind != TK_TNUMBER && kind != TK_TSTRING && kind != TK_TFUNCTION && kind != TK_TTABLE)
        tkL_typeerror(L, 3, "string/function/table");
    anchored = lp > 0 && *p == '^';
    if (anchored) {
        p++;
        lp--;
    }
    bufinit(L, &b);
    matcherinit(&m, L, s, ls, p, lp);
    if (n < max && !anchored)
        lead = leaditem(&m, p, &lend);
    while (n < max) {
        const char *e, *t = skipto(&m, s, lead, lend);
        if (t == NULL)
            break;
        bufadd(&b, s, (size_t)(t - s));
        s = t;
        m.ncap = 0;
        e = domatch(&m, s, p);
        if (e) {
            n++;
            addreplacement(&m, &b, s, e, kind);
        }
        if (e && e > s)
            s = e;
        else if (s < m.send)
            bufchar(&b, *s++);
        else
            break;
        if (anchored)
            break;
    }
    bufadd(&b, s, (size_t)(m.send - s));
    bufpush(&b);
    tk_pushnumber(L, n);
    return 2;
}

/* ---- format ---- */

#define FMTFLAGS "-+ #0"
#define MAXITEM 512  /* room for any item, such as '%99.99f' of -1e308 */
#define MAXSPEC 32

/* %q: a string quoted so the compiler reads it back. */
TKI_COLD static void addquoted(tk_State *L, Buf *b, int arg)
{
    size_t len;
    const char *s = tkL_checklstring(L, arg, &len);
    bufchar(b, '"');
    for (; len > 0; len--, s++) {
        switch (*s) {
        case '"': case '\\': case '\n':
            bufchar(b, '\\');
            bufchar(b, *s);
            break;
        case '\r':
            bufadd(b, "\\r", 2);
            break;
        case '\0':
            bufadd(b, "\\000", 4);
            break;
        default:
            bufchar(b, *s);
        }
    }
    bufchar(b, '"');
}

/* Reads the flags, width and precision after a '%' into spec ("%...")
   and returns the conversion character's position. */
static const char *readspec(tk_State *L, const char *f, char *spec, size_t *speclen)
{
    const char *p = f;
    while (*p != '\0' && strchr(FMTFLAGS, *p) != NULL)
        p++;
    if ((size_t)(p - f) >= sizeof FMTFLAGS)
        tkL_error(L, "invalid format (repeated flags)");
    if (isdigit((unsigned char)*p))
        p++;
    if (isdigit((unsigned char)*p))
        p++;
    if (*p == '.') {
        p++;
        if (isdigit((unsigned char)*p))
            p++;
        if (isdigit((unsigned char)*p))
            p++;
    }
    if (isdigit((unsigned char)*p))
        tkL_error(L, "invalid format (width or precision too long)");
    *speclen = (size_t)(p - f) + 1;
    spec[0] = '%';
    memcpy(spec + 1, f, *speclen);
    spec[*speclen + 1] = '\0';
    return p;
}

/* "%<flags>ll<c>" for 64-bit integers. */
static void longspec(char *spec, size_t speclen, char c)
{
    spec[speclen] = 'l';
    spec[speclen + 1] = 'l';
    spec[speclen + 2] = c;
    spec[speclen + 3] = '\0';
}

/* A number argument as a 64-bit integer: truncated, saturated (tki_toi64).
   Out of line: format and pack are not hot. */
static long long checkll(tk_State *L, int arg)
{
    return (long long)tki_toi64(tkL_checknumber(L, arg));
}

TKI_NOINLINE TKI_COLD static void checkflags(tk_State *L, const char *spec, const char *allowed, int allowprec)
{
    const char *p = spec + 1;
    while (*p != '\0' && strchr(FMTFLAGS, *p) != NULL) {
        if (strchr(allowed, *p) == NULL)
            tkL_error(L, "invalid format (invalid flag '%c')", *p);
        p++;
    }
    if (!allowprec && strchr(p, '.') != NULL)
        tkL_error(L, "invalid format (precision not allowed)");
}

static int s_format(tk_State *L)
{
    int top = tk_gettop(L), arg = 1;
    size_t lf;
    const char *f = tkL_checklstring(L, 1, &lf), *fend = f + lf;
    Buf b;
    bufinit(L, &b);
    while (f < fend) {
        char spec[MAXSPEC], item[MAXITEM];
        size_t speclen;
        int len = 0;
        char c;
        if (*f != '%') {
            bufchar(&b, *f++);
            continue;
        }
        if (*++f == '%') {
            bufchar(&b, *f++);
            continue;
        }
        if (++arg > top)
            tkL_error(L, "missing argument #%d", arg);
        if (*f == '*') {
            /* Any value, as tostring gives it. */
            size_t k;
            const char *s;
            f++;
            s = tkL_tolstring(L, arg, &k);
            bufadd(&b, s, k);
            tk_pop(L, 1);
            continue;
        }
        f = readspec(L, f, spec, &speclen);
        c = *f++;
        switch (c) {
        case 'c':
            checkflags(L, spec, "-", 0);
            len = snprintf(item, sizeof item, spec, tkL_checkint(L, arg));
            break;
        case 'd': case 'i': {
            long long v = tk_type(L, arg) == TK_TINTEGER ? (long long)tk_tointeger(L, arg)
                                                         : checkll(L, arg);
            checkflags(L, spec, "-+ 0", 1);
            longspec(spec, speclen, c);
            len = snprintf(item, sizeof item, spec, v);
            break;
        }
        case 'o': case 'u': case 'x': case 'X': {
            unsigned long long v;
            checkflags(L, spec, c == 'u' ? "-0" : "-#0", 1);
            if (tk_type(L, arg) == TK_TINTEGER) {
                v = (unsigned long long)tk_tointeger(L, arg);
            } else {
                double d = tkL_checknumber(L, arg);
                v = d < 0 ? (unsigned long long)checkll(L, arg)
                          : d < 18446744073709551616.0 ? (unsigned long long)d : ~0ull;
            }
            longspec(spec, speclen, c);
            len = snprintf(item, sizeof item, spec, v);
            break;
        }
        case 'e': case 'E': case 'f': case 'g': case 'G': case 'a': case 'A':
            checkflags(L, spec, "-+ #0", 1);
            len = snprintf(item, sizeof item, spec, tkL_checknumber(L, arg));
            break;
        case 'q':
            if (speclen != 1)
                tkL_error(L, "'%%q' does not take a form");
            addquoted(L, &b, arg);
            continue;
        case 's': {
            size_t k;
            const char *s = tkL_checklstring(L, arg, &k);
            checkflags(L, spec, "-", 1);
            /* No form, or a long string without a precision: as is. */
            if (spec[2] == '\0' || (!strchr(spec, '.') && k >= 100)) {
                bufadd(&b, s, k);
                continue;
            }
            if (memchr(s, '\0', k) != NULL)
                tkL_argerror(L, arg, "string contains zeros");
            len = snprintf(item, sizeof item, spec, s);
            break;
        }
        case '*':
            tkL_error(L, "'%%*' does not take a form");
            break;
        default:
            tkL_error(L, "invalid option '%%%c' to 'format'", c);
        }
        if (len < 0 || (size_t)len >= sizeof item)
            tkL_error(L, "format result too long");
        bufadd(&b, item, (size_t)len);
    }
    bufpush(&b);
    return 1;
}

/* ---- pack, packsize, unpack. ---- */

#define MAXINTSIZE 16
#define MAXALIGN 8

typedef enum { K_INT, K_UINT, K_FLOAT, K_CHAR, K_STRING, K_ZSTR, K_PAD, K_ALIGN, K_NOP } Kind;

typedef struct Fmt {
    tk_State *L;
    const char *f;
    int little;
    int maxalign;
} Fmt;

static int islittle(void)
{
    const uint16_t one = 1;
    return *(const unsigned char *)&one == 1;
}

static int readnum(Fmt *h, int def)
{
    int a = 0;
    if (!isdigit((unsigned char)*h->f))
        return def;
    do {
        a = a * 10 + (*h->f++ - '0');
    } while (isdigit((unsigned char)*h->f) && a <= (0x7FFFFFFF - 9) / 10);
    if ((size_t)a > MAXSTR || isdigit((unsigned char)*h->f))
        tkL_error(h->L, "size specifier is too large");
    return a;
}

static int readsize(Fmt *h, int def)
{
    int n = readnum(h, def);
    if (n > MAXINTSIZE || n <= 0)
        tkL_error(h->L, "integral size (%d) out of limits [1,%d]", n, MAXINTSIZE);
    return n;
}

TKI_COLD static Kind readoption(Fmt *h, int *size)
{
    int c = *h->f++;
    *size = 0;
    switch (c) {
    case 'b': *size = 1; return K_INT;
    case 'B': *size = 1; return K_UINT;
    case 'h': *size = 2; return K_INT;
    case 'H': *size = 2; return K_UINT;
    case 'l': *size = 8; return K_INT;
    case 'L': *size = 8; return K_UINT;
    case 'j': *size = 4; return K_INT;
    case 'J': *size = 4; return K_UINT;
    case 'T': *size = 4; return K_UINT;
    case 'f': *size = 4; return K_FLOAT;
    case 'd': *size = 8; return K_FLOAT;
    case 'n': *size = 8; return K_FLOAT;
    case 'i': *size = readsize(h, 4); return K_INT;
    case 'I': *size = readsize(h, 4); return K_UINT;
    case 's': *size = readsize(h, 4); return K_STRING;
    case 'c':
        *size = readnum(h, -1);
        if (*size == -1)
            tkL_error(h->L, "missing size for format option 'c'");
        return K_CHAR;
    case 'z': return K_ZSTR;
    case 'x': *size = 1; return K_PAD;
    case 'X': return K_ALIGN;
    case ' ': break;
    case '<': h->little = 1; break;
    case '>': h->little = 0; break;
    case '=': h->little = islittle(); break;
    case '!': h->maxalign = readsize(h, MAXALIGN); break;
    default: tkL_error(h->L, "invalid format option '%c'", c);
    }
    return K_NOP;
}

/* The next option, its size and the padding that aligns it at offset
   total. */
TKI_COLD static Kind nextoption(Fmt *h, size_t total, int *size, int *pad)
{
    Kind k = readoption(h, size);
    int align = *size;
    if (k == K_ALIGN) {
        if (*h->f == '\0' || readoption(h, &align) == K_CHAR || align == 0)
            tkL_argerror(h->L, 1, "invalid next option for option 'X'");
    }
    if (align <= 1 || k == K_CHAR) {
        *pad = 0;
    } else {
        if (align > h->maxalign)
            align = h->maxalign;
        if ((align & (align - 1)) != 0)
            tkL_argerror(h->L, 1, "format asks for alignment not power of 2");
        *pad = (align - (int)(total & (size_t)(align - 1))) & (align - 1);
    }
    return k;
}

static void fmtinit(Fmt *h, tk_State *L, const char *f)
{
    h->L = L;
    h->f = f;
    h->little = islittle();
    h->maxalign = 1;
}

/* Out of line, as copyorder: the packers are not hot, and inlined copies
   of the byte loops cost much code. */
TKI_COLD static TKI_NOINLINE void packint(Buf *b, unsigned long long v, int little, int size, int neg)
{
    char *out = bufroom(b, (size_t)size);
    int i;
    for (i = 0; i < size; i++, v >>= 8) {
        /* Bytes beyond 8 are the sign extension. */
        unsigned char byte = i < 8 ? (unsigned char)v : (unsigned char)(neg ? 0xFF : 0);
        out[little ? i : size - 1 - i] = (char)byte;
    }
    b->n += (size_t)size;
}

/* Copies size bytes, reversing them when the order differs from the
   machine's. */
TKI_COLD static TKI_NOINLINE void copyorder(char *dst, const char *src, int size, int little)
{
    int i;
    if (little == islittle()) {
        memcpy(dst, src, (size_t)size);
    } else {
        for (i = 0; i < size; i++)
            dst[i] = src[size - 1 - i];
    }
}

TKI_COLD static int s_pack(tk_State *L)
{
    Fmt h;
    Buf b;
    size_t total = 0;
    int arg = 1;
    fmtinit(&h, L, tkL_checkstring(L, 1));
    bufinit(L, &b);
    while (*h.f != '\0') {
        int size, pad;
        Kind k = nextoption(&h, total, &size, &pad);
        total += (size_t)pad + (size_t)size;
        while (pad-- > 0)
            bufchar(&b, 0);
        arg++;
        switch (k) {
        case K_INT: {
            long long v = checkll(L, arg);
            if (size < 8) {
                long long lim = (long long)1 << (size * 8 - 1);
                tkL_argcheck(L, -lim <= v && v < lim, arg, "integer overflow");
            }
            packint(&b, (unsigned long long)v, h.little, size, v < 0);
            break;
        }
        case K_UINT: {
            long long v = checkll(L, arg);
            if (size < 8)
                tkL_argcheck(L, (unsigned long long)v < ((unsigned long long)1 << (size * 8)), arg, "unsigned overflow");
            packint(&b, (unsigned long long)v, h.little, size, 0);
            break;
        }
        case K_FLOAT: {
            char out[8];
            double d = tkL_checknumber(L, arg);
            if (size == 4) {
                float x = (float)d;
                copyorder(out, (const char *)&x, 4, h.little);
            } else {
                copyorder(out, (const char *)&d, 8, h.little);
            }
            bufadd(&b, out, (size_t)size);
            break;
        }
        case K_CHAR: {
            size_t len;
            const char *s = tkL_checklstring(L, arg, &len);
            tkL_argcheck(L, len <= (size_t)size, arg, "string longer than given size");
            bufadd(&b, s, len);
            for (; len < (size_t)size; len++)
                bufchar(&b, 0);
            break;
        }
        case K_STRING: {
            size_t len;
            const char *s = tkL_checklstring(L, arg, &len);
            tkL_argcheck(L, size >= (int)sizeof(size_t) || len < ((size_t)1 << (size * 8)), arg,
                         "string length does not fit in given size");
            packint(&b, len, h.little, size, 0);
            bufadd(&b, s, len);
            total += len;
            break;
        }
        case K_ZSTR: {
            size_t len;
            const char *s = tkL_checklstring(L, arg, &len);
            tkL_argcheck(L, strlen(s) == len, arg, "string contains zeros");
            bufadd(&b, s, len);
            bufchar(&b, 0);
            total += len + 1;
            break;
        }
        case K_PAD:
            bufchar(&b, 0);
            arg--;
            break;
        default:
            arg--;
            break;
        }
    }
    bufpush(&b);
    return 1;
}

TKI_COLD static int s_packsize(tk_State *L)
{
    Fmt h;
    size_t total = 0;
    fmtinit(&h, L, tkL_checkstring(L, 1));
    while (*h.f != '\0') {
        int size, pad;
        Kind k = nextoption(&h, total, &size, &pad);
        tkL_argcheck(L, k != K_STRING && k != K_ZSTR, 1, "variable-length format");
        size += pad;
        tkL_argcheck(L, total <= MAXSTR - (size_t)size, 1, "format result too large");
        total += (size_t)size;
    }
    tk_pushnumber(L, (double)total);
    return 1;
}

TKI_COLD static long long unpackint(tk_State *L, const char *s, int little, int size, int issigned)
{
    unsigned long long v = 0;
    int i, n = size <= 8 ? size : 8;
    for (i = n - 1; i >= 0; i--)
        v = (v << 8) | (unsigned char)s[little ? i : size - 1 - i];
    if (size < 8) {
        if (issigned) {
            unsigned long long sign = (unsigned long long)1 << (size * 8 - 1);
            v = (v ^ sign) - sign;
        }
    } else if (size > 8) {
        int fill = !issigned || (long long)v >= 0 ? 0 : 0xFF;
        for (i = 8; i < size; i++)
            if ((unsigned char)s[little ? i : size - 1 - i] != fill)
                tkL_error(L, "%d-byte integer does not fit into an integer", size);
    }
    return (long long)v;
}

TKI_COLD static int s_unpack(tk_State *L)
{
    Fmt h;
    size_t ld;
    const char *fmt = tkL_checkstring(L, 1);
    const char *data = tkL_checklstring(L, 2, &ld);
    int64_t pos = tki_spos(tkL_optint(L, 3, 1), (int64_t)ld) - 1;
    int n = 0;
    if (pos < 0)
        pos = 0;
    tkL_argcheck(L, (size_t)pos <= ld, 3, "initial position out of string");
    fmtinit(&h, L, fmt);
    while (*h.f != '\0') {
        int size, pad;
        Kind k = nextoption(&h, (size_t)pos, &size, &pad);
        tkL_argcheck(L, (size_t)pad + (size_t)size <= ld - (size_t)pos, 2, "data string too short");
        pos += pad;
        if (!tk_checkstack(L, 2))
            tkL_error(L, "too many results");
        n++;
        switch (k) {
        case K_INT:
            tk_pushnumber(L, (double)unpackint(L, data + pos, h.little, size, 1));
            break;
        case K_UINT:
            tk_pushnumber(L, (double)(unsigned long long)unpackint(L, data + pos, h.little, size, 0));
            break;
        case K_FLOAT:
            if (size == 4) {
                float x;
                copyorder((char *)&x, data + pos, 4, h.little);
                tk_pushnumber(L, (double)x);
            } else {
                double d;
                copyorder((char *)&d, data + pos, 8, h.little);
                tk_pushnumber(L, d);
            }
            break;
        case K_CHAR:
            tk_pushlstring(L, data + pos, (size_t)size);
            break;
        case K_STRING: {
            size_t len = (size_t)unpackint(L, data + pos, h.little, size, 0);
            tkL_argcheck(L, len <= ld - (size_t)pos - (size_t)size, 2, "data string too short");
            tk_pushlstring(L, data + pos + size, len);
            pos += (int64_t)len;
            break;
        }
        case K_ZSTR: {
            size_t len = strlen(data + pos);
            tkL_argcheck(L, (size_t)pos + len < ld, 2, "unfinished string for format 'z'");
            tk_pushlstring(L, data + pos, len);
            pos += (int64_t)len + 1;
            break;
        }
        default:
            n--;
            break;
        }
        pos += size;
    }
    tk_pushnumber(L, (double)(pos + 1));
    return n + 1;
}

/* ---- UTF-8: a character is a well-formed scalar, or one byte. ---- */

static size_t charlen(const unsigned char *s, size_t i, size_t n)
{
    unsigned c = s[i];
    size_t k, len;
    unsigned cp, min;
    if (c < 0x80)
        return 1;
    if (c >= 0xC2 && c <= 0xDF) {
        len = 2;
        cp = c & 0x1F;
        min = 0x80;
    } else if (c >= 0xE0 && c <= 0xEF) {
        len = 3;
        cp = c & 0x0F;
        min = 0x800;
    } else if (c >= 0xF0 && c <= 0xF4) {
        len = 4;
        cp = c & 0x07;
        min = 0x10000;
    } else {
        return 1;
    }
    if (i + len > n)
        return 1;
    for (k = 1; k < len; k++) {
        if ((s[i + k] & 0xC0) != 0x80)
            return 1;
        cp = (cp << 6) | (s[i + k] & 0x3F);
    }
    if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
        return 1;
    return len;
}

static unsigned decode(const unsigned char *s, size_t i, size_t len)
{
    unsigned cp;
    size_t k;
    if (len == 1)
        return s[i];
    cp = s[i] & (len == 2 ? 0x1F : len == 3 ? 0x0F : 0x07);
    for (k = 1; k < len; k++)
        cp = (cp << 6) | (s[i + k] & 0x3F);
    return cp;
}

/* ---- Methods by characters (docs/library/README.md#string-methods): the
   string is argument 1. ---- */

static size_t nchars(const unsigned char *s, size_t n)
{
    size_t i = 0, c = 0;
    while (i < n) {
        i += charlen(s, i, n);
        c++;
    }
    return c;
}

static const unsigned char *checkstr(tk_State *L, size_t *n)
{
    return (const unsigned char *)tkL_checklstring(L, 1, n);
}

static int scount(tk_State *L)
{
    size_t n;
    const unsigned char *s = checkstr(L, &n);
    tk_pushnumber(L, (double)nchars(s, n));
    return 1;
}

/* ASCII case: 1 upper, 0 lower. */
static int recase(tk_State *L, int mode)
{
    size_t n, i;
    const char *s = tkL_checklstring(L, 1, &n);
    tkL_Strbuf b;
    char *o = tkL_buffinitsize(L, &b, n);
    for (i = 0; i < n; i++) {
        int c = (unsigned char)s[i];
        if (mode == 1 && c >= 'a' && c <= 'z')
            c -= 32;
        else if (mode == 0 && c >= 'A' && c <= 'Z')
            c += 32;
        o[i] = (char)c;
    }
    tkL_pushresultsize(&b, n);
    return 1;
}

static int slower(tk_State *L) { return recase(L, 0); }
static int supper(tk_State *L) { return recase(L, 1); }

static int sreversed(tk_State *L)
{
    size_t n, i = 0;
    const unsigned char *s = checkstr(L, &n);
    tkL_Strbuf b;
    char *o = tkL_buffinitsize(L, &b, n);
    while (i < n) {
        size_t len = charlen(s, i, n);
        memcpy(o + n - i - len, s + i, len);
        i += len;
    }
    tkL_pushresultsize(&b, n);
    return 1;
}

/* The code points, as a table. */
static int sscalars(tk_State *L)
{
    size_t n, i = 0;
    const unsigned char *s = checkstr(L, &n);
    int64_t k = 0;
    tk_createtable(L, (int)(n < 1 << 20 ? n : 0), 0);
    while (i < n) {
        size_t len = charlen(s, i, n);
        tk_pushnumber(L, decode(s, i, len));
        tk_rawseti(L, -2, ++k);
        i += len;
    }
    return 1;
}


/* firstRange(of: text, from: i): the first plain occurrence at or after i. */
static int s_firstrange(tk_State *L)
{
    tk_settop(L, 3);
    tk_pushboolean(L, 1);
    return findormatch(L, 1);
}

/* Buffer(packing: f, ...): pack's bytes in a buffer. */
TKI_COLD static int b_packing(tk_State *L)
{
    size_t n;
    const char *s;
    s_pack(L);
    s = tk_tolstring(L, -1, &n);
    memcpy(tk_newbuffer(L, n), s, n);
    return 1;
}

/* b.unpacked(format: f, at: o): unpack from the buffer's bytes, at a 0-based
   offset, ending with the offset after them. */
TKI_COLD static int b_unpacked(tk_State *L)
{
    size_t n;
    const char *data = (const char *)tk_tobuffer(L, 1, &n);
    double off;
    int r;
    if (data == NULL)
        tkL_typeerror(L, 1, "buffer");
    tkL_checkstring(L, 2);
    off = tkL_optnumber(L, 3, 0);
    tkL_argcheck(L, off >= 0 && off <= (double)n && (double)(size_t)off == off, 3, "offset out of range");
    tk_settop(L, 3);
    tk_pushvalue(L, 2);
    tk_pushlstring(L, data, n);
    tk_pushnumber(L, off + 1);
    tk_replace(L, 3);
    tk_replace(L, 2);
    tk_replace(L, 1);
    r = s_unpack(L);
    tk_pushnumber(L, tk_tonumber(L, -1) - 1);
    tk_replace(L, -2);
    return r;
}

/* Basic scalar/text methods, formerly installed by Foundation. Shared
   decoding, counting and plain-search helpers above retain their contracts. */
/* The byte offset where character k + 1 starts, or n. */
static size_t offsetof_(const unsigned char *s, size_t n, double k)
{
    size_t i = 0;
    while (k > 0 && i < n) {
        i += charlen(s, i, n);
        k--;
    }
    return i;
}

static int shasprefix(tk_State *L)
{
    size_t n, k;
    const char *s = tkL_checklstring(L, 1, &n), *p = tkL_checklstring(L, 2, &k);
    tk_pushboolean(L, k <= n && memcmp(s, p, k) == 0);
    return 1;
}

static int shassuffix(tk_State *L)
{
    size_t n, k;
    const char *s = tkL_checklstring(L, 1, &n), *p = tkL_checklstring(L, 2, &k);
    tk_pushboolean(L, k <= n && memcmp(s + n - k, p, k) == 0);
    return 1;
}

static int scontains(tk_State *L)
{
    size_t n, k;
    const char *s = tkL_checklstring(L, 1, &n), *p = tkL_checklstring(L, 2, &k);
    tk_pushboolean(L, findplain(s, n, p, k) != NULL);
    return 1;
}

static int sisempty(tk_State *L)
{
    size_t n;
    checkstr(L, &n);
    tk_pushboolean(L, n == 0);
    return 1;
}

static int isspace_(int c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static int strimmed(tk_State *L)
{
    size_t n, a = 0;
    const char *s = tkL_checklstring(L, 1, &n);
    while (a < n && isspace_((unsigned char)s[a]))
        a++;
    while (n > a && isspace_((unsigned char)s[n - 1]))
        n--;
    tk_pushlstring(L, s + a, n - a);
    return 1;
}

/* Capitalized words, ASCII. */
static int scapitalized(tk_State *L)
{
    size_t n, i;
    const char *s = tkL_checklstring(L, 1, &n);
    tkL_Strbuf b;
    char *o = tkL_buffinitsize(L, &b, n);
    int start = 1;
    for (i = 0; i < n; i++) {
        int c = (unsigned char)s[i];
        int up = start;
        if (up && c >= 'a' && c <= 'z')
            c -= 32;
        else if (!up && c >= 'A' && c <= 'Z')
            c += 32;
        o[i] = (char)c;
        start = isspace_(c);
    }
    tkL_pushresultsize(&b, n);
    return 1;
}


static int sreplacing(tk_State *L)
{
    size_t n, k, w, at = 0;
    const char *s = tkL_checklstring(L, 1, &n), *p = tkL_checklstring(L, 2, &k);
    const char *with = tkL_checklstring(L, 3, &w);
    const char *q;
    tkL_Strbuf b;
    if (k == 0 || (q = findplain(s, n, p, k)) == NULL) {
        tk_settop(L, 1);
        return 1;
    }
    tkL_buffinit(L, &b);
    do {
        tkL_addlstring(&b, s + at, (size_t)(q - s) - at);
        tkL_addlstring(&b, with, w);
        at = (size_t)(q - s) + k;
    } while ((q = findplain(s + at, n - at, p, k)) != NULL);
    tkL_addlstring(&b, s + at, n - at);
    tkL_pushresult(&b);
    return 1;
}

static int sprefix(tk_State *L)
{
    size_t n;
    const unsigned char *s = checkstr(L, &n);
    tk_pushlstring(L, (const char *)s, offsetof_(s, n, tkL_checknumber(L, 2)));
    return 1;
}

static int sdropfirst(tk_State *L)
{
    size_t n, at;
    const unsigned char *s = checkstr(L, &n);
    at = offsetof_(s, n, tkL_optnumber(L, 2, 1));
    tk_pushlstring(L, (const char *)s + at, n - at);
    return 1;
}

static int ssuffix(tk_State *L)
{
    size_t n, c, at;
    const unsigned char *s = checkstr(L, &n);
    double k = tkL_checknumber(L, 2);
    c = nchars(s, n);
    at = k >= (double)c ? 0 : offsetof_(s, n, (double)c - k);
    tk_pushlstring(L, (const char *)s + at, n - at);
    return 1;
}

static int sdroplast(tk_State *L)
{
    size_t n, c;
    const unsigned char *s = checkstr(L, &n);
    double k = tkL_optnumber(L, 2, 1);
    c = nchars(s, n);
    tk_pushlstring(L, (const char *)s, k >= (double)c ? 0 : offsetof_(s, n, (double)c - k));
    return 1;
}

/* The characters as strings. */
static int scharacters(tk_State *L)
{
    size_t n, i = 0;
    const unsigned char *s = checkstr(L, &n);
    int64_t k = 0;
    tk_createtable(L, (int)(n < 1 << 20 ? n : 0), 0);
    while (i < n) {
        size_t len = charlen(s, i, n);
        tk_pushlstring(L, (const char *)s + i, len);
        tk_rawseti(L, -2, ++k);
        i += len;
    }
    return 1;
}


TKI_COLD static int spadding(tk_State *L)
{
    size_t n, pn, c, pc, i = 0;
    const unsigned char *s = checkstr(L, &n);
    double len = tkL_checknumber(L, 2);
    const unsigned char *pad = (const unsigned char *)tkL_optlstring(L, 3, " ", &pn);
    tkL_Strbuf b;
    c = nchars(s, n);
    tkL_argcheck(L, len == len, 2, "length must not be NaN");
    if ((double)c >= len) {
        tk_pushlstring(L, (const char *)s, offsetof_(s, n, len));
        return 1;
    }
    if (len > (double)MAXSTR)
        tkL_error(L, "resulting string too large");
    pc = nchars(pad, pn);
    tkL_argcheck(L, pc > 0, 3, "the pad must not be empty");
    tkL_buffinit(L, &b);
    tkL_addlstring(&b, (const char *)s, n);
    for (; (double)c < len; c++) {
        size_t l = charlen(pad, i, pn);
        if ((c & 1023) == 0)
            matchinterrupt(L);
        tkL_addlstring(&b, (const char *)pad + i, l);
        i += l;
        if (i >= pn)
            i = 0;
    }
    tkL_pushresult(&b);
    return 1;
}

static const tkL_Reg promotedmethods[] = {
    {"hasPrefix", shasprefix},
    {"hasSuffix", shassuffix},
    {"contains", scontains},
    {"isEmpty", sisempty},
    {"trimmed", strimmed},
    {"capitalized", scapitalized},
    {"replacing", sreplacing},
    {"prefix", sprefix},
    {"suffix", ssuffix},
    {"dropFirst", sdropfirst},
    {"dropLast", sdroplast},
    {"characters", scharacters},
    {"padding", spadding},
    {NULL, NULL},
};

static const tkL_Reg strmethods[] = {
    {"bytes", s_byte},
    {"count", scount},
    {"firstMatch", s_match},
    {"firstRange", s_firstrange},
    {"lowercased", slower},
    {"matches", s_gmatch},
    {"rangeOfFirstMatch", s_find},
    {"replacingMatches", s_gsub},
    {"reversed", sreversed},
    {"split", s_split},
    {"substring", s_sub},
    {"unicodeScalars", sscalars},
    {"uppercased", supper},
    {NULL, NULL}
};

static const tkL_Reg strstatics[] = {
    {"bytes", s_char},
    {"format", s_format},
    {"repeating", s_rep},
    {NULL, NULL}
};

int tk_openstring(tk_State *L)
{
    /* Strings index their method table: s.uppercased(). */
    tki_methodtable(L, TK_TSTRING);
    tkL_register(L, NULL, strmethods);
    {
        const tkL_Reg *r;
        for (r = promotedmethods; r->name; r++) {
            if (tk_getfield(L, -1, r->name) == TK_TNIL) {
                tk_pushcfunction(L, r->func, r->name);
                tk_setfield(L, -3, r->name);
            }
            tk_pop(L, 1);
        }
    }
    tki_registerbuiltins(L, "@string");
    tk_pop(L, 1);
    tki_typevalue(L, "String", NULL);
    tkL_register(L, NULL, strstatics);
    tki_registerbuiltins(L, "String");
    tk_pop(L, 1);
    /* Packing belongs with binary data (docs/library/README.md#buffer-methods). */
    tki_typevalue(L, "Buffer", NULL);
    tk_pushcfunction(L, b_packing, "packing");
    tk_setfield(L, -2, "packing");
    tk_pushcfunction(L, s_packsize, "packedSize");
    tk_setfield(L, -2, "packedSize");
    tk_pop(L, 1);
    tki_methodtable(L, TK_TBUFFER);
    tk_pushcfunction(L, b_unpacked, "unpacked");
    tk_setfield(L, -2, "unpacked");
    tk_pop(L, 1);
    return 0;
}

#endif
