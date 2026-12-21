/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** tork fmt (docs/toolchain/fmt.md): re-indents and respaces
** the tokens the parser recorded. Only the whitespace between tokens
** changes, and never a line break, so the result means what the source
** meant.
*/
#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>

#include "tkt_front.h"
#include "tkt_tools.h"

/* An open bracket. */
typedef struct Open {
    uint8_t t;                  /* TKC_LBRACE, TKC_LPAREN, TKC_LBRACKET */
    uint8_t isswitch;
    uint8_t istype;             /* a `{` listing items: a table type's (after `:`, `&`, `|`,
                                   `->` or a typealias's `=`) or an import group's (after `.`) */
    uint32_t level;             /* the level of the line it is on */
    uint32_t ternary;           /* `?` of ternaries waiting for their `:` */
} Open;

typedef struct Fmt {
    const tkt_Src *S;
    const tkt_Format *opt;
    tkt_Write out;
    void *ud;
    Open *open;                 /* open[0] is the file, never popped */
    uint32_t nopen, capopen;
    int switchat;
    int binop;                  /* the last `+` or `-` was binary */               /* stack depth where `switch` waits for its `{`, or -1 */
    int oom;
    uint32_t alias;             /* the depth where a `typealias` waits for its `=`, or 0 */
    const tkt_Item *aliaseq;    /* the last typealias's `=` */
    uint32_t from;              /* source bytes from here are not written yet */
    char *lbuf;                 /* a line gap being built */
    size_t caplbuf;
    size_t nbuf;
    char buf[16384];            /* output, written in large pieces */
} Fmt;

static void flush(Fmt *F)
{
    if (F->nbuf > 0)
        F->out(F->ud, F->buf, F->nbuf);
    F->nbuf = 0;
}

static void put(Fmt *F, const char *s, size_t len)
{
    char *d;
    if (F->nbuf + len > sizeof F->buf) {
        flush(F);
        if (len > sizeof F->buf) {
            F->out(F->ud, s, len);
            return;
        }
    }
    d = F->buf + F->nbuf;
    F->nbuf += len;
    if (len > 16) {
        memcpy(d, s, len);
        return;
    }
    while (len-- > 0)
        *d++ = *s++;
}

static void push(Fmt *F, uint8_t t, uint32_t level)
{
    Open *o;
    if (F->nopen == F->capopen) {
        uint32_t cap = F->capopen * 2;
        Open *p = (Open *)realloc(F->open, cap * sizeof *p);
        if (p == NULL) {
            F->oom = 1;
            return;
        }
        F->open = p;
        F->capopen = cap;
    }
    o = &F->open[F->nopen++];
    o->t = t;
    o->isswitch = F->switchat == (int)F->nopen - 1;
    if (o->isswitch)
        F->switchat = -1;
    o->level = level;
    o->ternary = 0;
    o->istype = 0;
}

/* Token classes. */
#define C_OPEN 1        /* { ( [ */
#define C_CLOSE 2       /* } ) ] */
#define C_SPACED 4      /* always one space on each side */
#define C_BINARY 8      /* a binary operator (docs/language/lexical.md) */
#define C_OPERAND 16    /* ends an operand: a `+` or `-` after it is binary */
#define C_TRACK 32      /* changes what track() follows */

static uint8_t classes[TKC_COMMENT + 1];

static void initclasses(void)
{
    static const uint8_t spaced[] = {
        TKC_ASSIGN, TKC_ADDEQ, TKC_SUBEQ, TKC_MULEQ, TKC_DIVEQ, TKC_IDIVEQ, TKC_MODEQ, TKC_POWEQ,
        TKC_CONCATEQ, TKC_COALESCEEQ, TKC_EQ, TKC_NE, TKC_LE, TKC_GE, TKC_AND, TKC_OR,
        TKC_COALESCE, TKC_ARROW, TKC_FATARROW, TKC_CONCAT, TKC_STAR, TKC_SLASH, TKC_IDIV, TKC_PERCENT, TKC_CARET
    };
    static const uint8_t binary[] = {TKC_PLUS, TKC_MINUS, TKC_LT, TKC_GT, TKC_PIPE, TKC_AMP};
    static const uint8_t operand[] = {
        TKC_NAME, TKC_NUMBER, TKC_INTEGER, TKC_STRING, TKC_IEND, TKC_DOLLAR, TKC_RPAREN,
        TKC_RBRACKET, TKC_RBRACE, TKC_TRUE, TKC_FALSE, TKC_NIL, TKC_SELF, TKC_SUPER
    };
    size_t i;
    if (classes[TKC_LBRACE])
        return;
    for (i = 0; i < sizeof spaced; i++)
        classes[spaced[i]] |= C_SPACED | C_BINARY;
    for (i = 0; i < sizeof binary; i++)
        classes[binary[i]] |= C_BINARY;
    for (i = 0; i < sizeof operand; i++)
        classes[operand[i]] |= C_OPERAND;
    classes[TKC_LPAREN] |= C_OPEN;
    classes[TKC_LBRACKET] |= C_OPEN;
    classes[TKC_RPAREN] |= C_CLOSE;
    classes[TKC_RBRACKET] |= C_CLOSE;
    classes[TKC_RBRACE] |= C_CLOSE;
    classes[TKC_LBRACE] |= C_OPEN;
    for (i = 0; i <= TKC_COMMENT; i++)
        if (classes[i] & (C_OPEN | C_CLOSE))
            classes[i] |= C_TRACK;
    classes[TKC_SWITCH] |= C_TRACK;
    classes[TKC_TYPEALIAS] |= C_TRACK;
    classes[TKC_ASSIGN] |= C_TRACK;
    classes[TKC_QUESTION] |= C_TRACK;
    classes[TKC_COLON] |= C_TRACK;
    classes[TKC_PLUS] |= C_TRACK;
    classes[TKC_MINUS] |= C_TRACK;
}

#define isopen(t) (classes[t] & C_OPEN)
#define isclose(t) (classes[t] & C_CLOSE)
#define spaced(t) (classes[t] & C_SPACED)
#define binary(t) (classes[t] & C_BINARY)
#define operand(t) (classes[t] & C_OPERAND)

/* Whether a line ending in item a continues on the next. */
static int contafter(const Fmt *F, const tkt_Item *a)
{
    int t = a->t;
    if (t == TKC_COMMA) {
        const Open *inner = &F->open[F->nopen - 1];
        return inner->t != TKC_LPAREN && inner->t != TKC_LBRACKET && !inner->istype;
    }
    if (t == TKC_QUESTION)
        return (a->flags & TKC_TF_SP) != 0; /* a ternary's, not T? */
    return t == TKC_DOT || binary(t);
}

/* Whether a line starting with item b continues the line before. */
static int contbefore(int t)
{
    return t == TKC_DOT || t == TKC_QDOT || (binary(t) && t != TKC_MINUS);
}

/* The level of a line whose first code item is b (TKC_EOF at the end),
   after a code item prev (NULL at the start). */
static uint32_t linelevel(const Fmt *F, const tkt_Item *prev, int b, int comment)
{
    const Open *top = &F->open[F->nopen - 1];
    uint32_t base = F->nopen > 1 ? top->level + 1 : 0;
    if (isclose(b) && F->nopen > 1)
        return comment ? base : top->level;
    if ((b == TKC_CASE || b == TKC_DEFAULT) && top->isswitch)
        return top->level;
    if (prev && contafter(F, prev))
        return base + 1;
    /* After a `,`, `(`, `[` or `:`, a `.` starts an implicit member. */
    if (contbefore(b) && !(prev && (prev->t == TKC_COMMA || prev->t == TKC_LPAREN ||
                                    prev->t == TKC_LBRACKET || prev->t == TKC_COLON) && b == TKC_DOT))
        return base + 1;
    return base;
}

/* The space between two items on one line, by their types. */
enum { SP_NONE, SP_ONE, SP_KEEP, SP_COLON, SP_AFTERSIGN, SP_GAP };

static uint8_t pairs[TKC_COMMENT + 1][TKC_COMMENT + 1];

static int pairrule(int x, int y)
{
    if (y == TKC_COMMENT)
        return x == TKC_COMMENT ? SP_KEEP : SP_GAP; /* aligned comments stay aligned */
    if (x == TKC_COMMENT)
        return SP_KEEP;
    if (y == TKC_RPAREN || y == TKC_RBRACKET || y == TKC_IMID || y == TKC_IEND)
        return SP_NONE;
    if (x == TKC_LPAREN || x == TKC_LBRACKET || x == TKC_ISTART || x == TKC_IMID)
        return SP_NONE;
    if (y == TKC_COMMA || y == TKC_SEMI)
        return SP_NONE;
    if (y == TKC_COLON)
        return SP_COLON;                            /* one before a ternary's */
    if (x == TKC_DOT || x == TKC_QDOT)
        return SP_NONE;
    if (x == TKC_COMMA || x == TKC_COLON)
        return SP_ONE;
    if (spaced(x) || spaced(y))
        return SP_ONE;
    if ((y == TKC_PLUS || y == TKC_MINUS) && operand(x))
        return SP_ONE;
    if (x == TKC_PLUS || x == TKC_MINUS)
        return SP_AFTERSIGN;                        /* one after a binary one */
    if (x == TKC_LBRACE)
        return y == TKC_RBRACE ? SP_KEEP : SP_ONE;
    if (y == TKC_LBRACE || y == TKC_RBRACE)
        return SP_ONE;
    return SP_KEEP;
}

static void initpairs(void)
{
    int x, y;
    initclasses();
    if (pairs[TKC_COMMA][TKC_NAME] == SP_ONE)
        return;
    for (x = 0; x <= TKC_COMMENT; x++)
        for (y = 0; y <= TKC_COMMENT; y++)
            pairs[x][y] = (uint8_t)pairrule(x, y);
}

/* Updates the brackets after item it, on a line of the given level. */
static void track(Fmt *F, const tkt_Item *it, uint32_t level, const tkt_Item *prevcode)
{
    int t = it->t;
    if (t == TKC_PLUS || t == TKC_MINUS) {
        F->binop = prevcode != NULL && operand(prevcode->t);
    } else if (isopen(t)) {
        push(F, (uint8_t)t, level);
        if (t == TKC_LBRACE && prevcode && !F->oom)
            F->open[F->nopen - 1].istype = prevcode->t == TKC_COLON || prevcode->t == TKC_AMP ||
                                           prevcode->t == TKC_PIPE || prevcode->t == TKC_ARROW ||
                                           prevcode->t == TKC_DOT || prevcode == F->aliaseq;
    } else if (isclose(t)) {
        if (F->nopen > 1)
            F->nopen--;
    } else if (t == TKC_SWITCH) {
        F->switchat = (int)F->nopen;
    } else if (t == TKC_TYPEALIAS) {
        F->alias = F->nopen;
    } else if (t == TKC_ASSIGN && F->alias == F->nopen) {
        /* A typealias's `=`: generic parameters have none before it. */
        F->aliaseq = it;
        F->alias = 0;
    } else if (t == TKC_QUESTION && (it->flags & TKC_TF_SP)) {
        F->open[F->nopen - 1].ternary++;
    } else if (t == TKC_COLON && F->open[F->nopen - 1].ternary > 0) {
        F->open[F->nopen - 1].ternary--;
    }
}

/* Output is the source with some gaps between items replaced: the bytes
   from F->from on are copied when a gap changes, so a formatted stretch is
   copied in one piece. Replaces [a, b) with rep. */
static void gapslow(Fmt *F, uint32_t a, uint32_t b, const char *rep, size_t n)
{
    const char *src = F->S->src;
    if (b - a == n && memcmp(src + a, rep, n) == 0)
        return;
    put(F, src + F->from, a - F->from);
    put(F, rep, n);
    F->from = b;
}

static TKC_INLINE void gap(Fmt *F, uint32_t a, uint32_t b, const char *rep, size_t n)
{
    if (b - a == n && (n == 0 || (n == 1 && F->S->src[a] == rep[0])))
        return;
    gapslow(F, a, b, rep, n);
}

/* The gap before the first item of a line: one or two newlines (none at
   the start of the file) and the indentation. */
static void linegap(Fmt *F, uint32_t a, uint32_t b, int newlines, uint32_t level)
{
    size_t width = F->opt->tabs ? level : (size_t)level * (size_t)(F->opt->indent > 0 ? F->opt->indent : 0);
    size_t n = (size_t)newlines + width;
    char *p;
    if (n == 0) {
        gap(F, a, b, "", 0);
        return;
    }
    if (n > F->caplbuf) {
        char *np = (char *)realloc(F->lbuf, n);
        if (np == NULL) {
            F->oom = 1;
            return;
        }
        F->lbuf = np;
        F->caplbuf = n;
    }
    p = F->lbuf;
    memset(p, '\n', (size_t)newlines);
    memset(p + newlines, F->opt->tabs ? '\t' : ' ', width);
    gap(F, a, b, p, n);
}

/* The newlines in src[from, to). */
static int newlines(const char *src, uint32_t from, uint32_t to)
{
    int n = 0;
    for (; from < to; from++)
        if (src[from] == '\n' || (src[from] == '\r' && (from + 1 == to || src[from + 1] != '\n')))
            n++;
    return n;
}

/* The checker's type hook, unused: its presence selects a definition
   file's syntax (tkc_C.typedefs). */
static void defnotype(void *ud, int what, uint32_t pos, void *info)
{
    (void)ud;
    (void)what;
    (void)pos;
    (void)info;
}

int tkt_format(const char *src, size_t len, const tkt_Format *opt, tkt_Write out, void *ud,
               char *err, size_t errcap)
{
    tkt_Src S;
    Fmt F;
    const tkt_Item *prev = NULL, *prevcode = NULL;
    uint32_t i, level = 0, from = 0;
    int ok = tkt_open(&S, src, len, "=fmt", 0, err, errcap);
    if (!ok) {
        /* A definition file (docs/toolchain/fmt.md): read with its syntax,
           keeping the first message when that fails too. */
        char err2[256];
        tkt_close(&S);
        ok = tkt_openhook(&S, src, len, "=fmt", 0, 0, defnotype, NULL, NULL, err2, sizeof err2);
        if (!ok) {
            tkt_close(&S);
            return 0;
        }
    }
    initpairs();
    memset(&F, 0, offsetof(Fmt, buf));
    F.S = &S;
    F.opt = opt;
    F.out = out;
    F.ud = ud;
    F.switchat = -1;
    F.capopen = 16;
    F.open = (Open *)malloc(F.capopen * sizeof *F.open);
    if (F.open == NULL) {
        tkt_close(&S);
        snprintf(err, errcap, "not enough memory");
        return 0;
    }
    F.nopen = 1;
    F.open[0].t = 0;
    F.open[0].isswitch = 0;
    F.open[0].level = 0;
    F.open[0].ternary = 0;

    /* A #! line is kept as it is, with a blank line after it if it had one. */
    if (len >= 2 && src[0] == '#' && src[1] == '!')
        while (from < len && src[from] != '\n' && src[from] != '\r')
            from++;

    for (i = 0; i < S.n && S.items[i].t != TKC_EOF; i++) {
        const tkt_Item *it = &S.items[i];
        uint32_t end = prev ? prev->end : from;
        uint32_t g = it->pos - end;
        int nl = g == 0 || (g == 1 && src[end] == ' ') ? 0 : newlines(src, end, it->pos);
        if (prev == NULL || nl > 0) {
            /* The first item of a line: a comment takes the level of the
               code it comes before. */
            const tkt_Item *code = it;
            uint32_t j = i;
            while (code->t == TKC_COMMENT && j + 1 < S.n)
                code = &S.items[++j];
            level = linelevel(&F, prevcode, code->t, it->t == TKC_COMMENT);
            linegap(&F, end, it->pos, from > 0 || prev ? (nl > 1 ? 2 : 1) : 0, level);
        } else {
            switch (pairs[prev->t][it->t]) {
            case SP_NONE: gap(&F, end, it->pos, "", 0); break;
            case SP_ONE: gap(&F, end, it->pos, " ", 1); break;
            case SP_KEEP: if (g > 0) gap(&F, end, it->pos, " ", 1); break;
            case SP_COLON: gap(&F, end, it->pos, " ", F.open[F.nopen - 1].ternary > 0); break;
            case SP_AFTERSIGN: if (F.binop || g > 0) gap(&F, end, it->pos, " ", 1); break;
            case SP_GAP: if (g == 0) gap(&F, end, it->pos, " ", 1); break;
            default: break;
            }
        }
        if (it->t == TKC_COMMENT) {
            /* A line comment loses its trailing blanks. */
            uint32_t e = it->end;
            if (src[it->pos + 1] == '/')
                while (e > it->pos + 2 && (src[e - 1] == ' ' || src[e - 1] == '\t'))
                    e--;
            gap(&F, e, it->end, "", 0);
        } else {
            if (classes[it->t] & C_TRACK)
                track(&F, it, level, prevcode);
            prevcode = it;
        }
        prev = it;
        if (F.oom)
            break;
    }
    if (prev != NULL || from > 0)
        gap(&F, prev ? prev->end : from, (uint32_t)len, "\n", 1);
    else
        gap(&F, 0, (uint32_t)len, "", 0);
    put(&F, src + F.from, len - F.from);
    flush(&F);
    free(F.open);
    free(F.lbuf);
    tkt_close(&S);
    if (F.oom) {
        snprintf(err, errcap, "not enough memory");
        return 0;
    }
    return 1;
}
