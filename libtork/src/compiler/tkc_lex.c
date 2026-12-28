/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Lexer (docs/language/lexical.md). Newlines are not tokens: each token records whether
** a newline comes before it, and the parser applies the statement rules of
** docs/language/lexical.md. A string with interpolations is split into pieces around
** the expressions; the lexer resumes the string at the `)` that closes each
** one.
*/
#include <stdlib.h>

#include "tkc_lex.h"

#ifndef TORK_NO_COMPILER

#define CL_IDENT 1
#define CL_DIGIT 2
#define CL_HEX 4
#define CL_SPACE 8
#define CL_ALPHA 16

static const uint8_t cls[256] = {
     0,  0,  0,  0,  0,  0,  0,  0,  0,  8,  0,  8,  8,  0,  0,  0,
     0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
     8,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
     7,  7,  7,  7,  7,  7,  7,  7,  7,  7,  0,  0,  0,  0,  0,  0,
     0, 21, 21, 21, 21, 21, 21, 17, 17, 17, 17, 17, 17, 17, 17, 17,
    17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17,  0,  0,  0,  0, 17,
     0, 21, 21, 21, 21, 21, 21, 17, 17, 17, 17, 17, 17, 17, 17, 17,
    17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 17,  0,  0,  0,  0,  0,
};

#define is(c, k) (cls[(uint8_t)(c)] & (k))

static const char *const toknames[TKC_NTOKENS] = {
    "<eof>", "name", "number", "integer", "string", "string", "string",
    "string", "$",
    "as", "async", "await", "break", "case", "catch", "class", "continue",
    "default", "deinit", "do", "else", "enum", "extension", "false", "for",
    "func", "guard", "if", "import", "in", "init", "is", "let", "nil",
    "override", "prefix", "private", "protocol", "public", "repeat", "return",
    "self", "static", "struct", "subscript", "super", "switch", "throw",
    "true", "try", "typealias", "var", "where", "while",
    "+", "-", "*", "/", "~/", "%", "^", "..", "#", "==", "!=", "<", "<=", ">",
    ">=", "&&", "||", "!", "??", "?", "?.", ".", "...", "..<", "=", "+=",
    "-=", "*=", "/=", "~/=", "%=", "^=", "..=", "?\?=", "(", ")", "[", "]",
    "{", "}", ",", ":", ";", "->", "=>", "&", "|", "@"
};

const char *tkc_tokname(int t)
{
    return t >= 0 && t < TKC_NTOKENS ? toknames[t] : "?";
}

void tkc_lexkeywords(tkc_C *C)
{
    int t;
    for (t = TKC_FIRSTKW; t <= TKC_LASTKW; t++)
        tkc_intern(C, toknames[t], strlen(toknames[t]))->kw = (uint8_t)t;
}

#define OFF(lx, p) ((uint32_t)((p) - (lx)->src))

TKC_NORETURN static void lexerr(tkc_Lex *lx, unsigned code, const char *at, const char *msg)
{
    tkc_errorcode(lx->C, code, OFF(lx, at), "%s", msg);
}

/* Consumes one newline (\n, \r\n or \r) and records the next line. */
static const char *newline(tkc_Lex *lx, const char *p)
{
    if (*p++ == '\r' && p < lx->end && *p == '\n')
        p++;
    tkc_addline(lx->C, OFF(lx, p));
    return p;
}

/* ---- Numbers (docs/language/lexical.md). ---- */

static const double pow10tab[23] = {
    1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11, 1e12,
    1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22
};

/* Converts the spelling [s, e) without underscores, with the C library. */
static double slowdouble(tkc_Lex *lx, const char *s, const char *e)
{
    tkc_C *C = lx->C;
    C->buflen = 0;
    for (; s < e; s++)
        if (*s != '_')
            tkc_putc(C, *s);
    tkc_putc(C, 0);
    return strtod(C->buf, NULL);
}

static const char *endnumber(tkc_Lex *lx, const char *start, const char *p)
{
    if (p < lx->end && is(*p, CL_IDENT))
        lexerr(lx, E1051, start, "malformed number");
    return p;
}

/* 0x and 0b literals: integer bit patterns, or hexadecimal floats. */
static const char *lexradix(tkc_Lex *lx, tkc_Token *t, const char *p, int bits)
{
    const char *start = p, *end = lx->end;
    uint64_t m = 0;
    int digits = 0, over = 0, isfloat = 0;
    for (p += 2; p < end; p++) {
        unsigned d;
        char c = *p;
        if (c == '_')
            continue;
        if (bits == 4 ? !is(c, CL_HEX) : (c != '0' && c != '1'))
            break;
        d = is(c, CL_DIGIT) ? (unsigned)(c - '0') : (unsigned)((c | 32) - 'a' + 10);
        if (m >> (64 - bits))
            over = 1;
        m = m << bits | d;
        digits++;
    }
    if (digits == 0)
        lexerr(lx, E1051, start, "malformed number");
    if (bits == 4) {
        if (p + 1 < end && *p == '.' && is(p[1], CL_HEX)) {
            isfloat = 1;
            for (p++; p < end && (is(*p, CL_HEX) || *p == '_'); p++)
                ;
        }
        if (p < end && (*p | 32) == 'p') {
            const char *q = p + 1;
            if (q < end && (*q == '+' || *q == '-'))
                q++;
            if (q >= end || !is(*q, CL_DIGIT))
                lexerr(lx, E1051, start, "malformed number");
            for (p = q; p < end && (is(*p, CL_DIGIT) || *p == '_'); p++)
                ;
            isfloat = 1;
        }
    }
    if (isfloat) {
        t->t = TKC_NUMBER;
        t->v.n = slowdouble(lx, start, p);
    } else if (p < end && *p == 'i') {
        if (over)
            lexerr(lx, E1052, start, "integer literal is too large");
        t->t = TKC_INTEGER;
        t->v.i = (int64_t)m;
        p++;
    } else {
        /* A pattern wider than 64 bits saturates. */
        t->t = TKC_NUMBER;
        t->v.n = over ? 18446744073709551615.0 : (double)m;
    }
    return endnumber(lx, start, p);
}

static const char *lexnumber(tkc_Lex *lx, tkc_Token *t, const char *p)
{
    const char *start = p, *end = lx->end;
    uint64_t m = 0;
    int sig = 0, exact = 1, isfloat = 0;
    long e = 0;
    if (*p == '0' && p + 1 < end && (p[1] | 32) == 'x')
        return lexradix(lx, t, p, 4);
    if (*p == '0' && p + 1 < end && (p[1] | 32) == 'b')
        return lexradix(lx, t, p, 1);

    /* Mantissa digits: up to 19 significant ones are exact in m. */
    for (; p < end; p++) {
        char c = *p;
        if (c == '_')
            continue;
        if (!is(c, CL_DIGIT))
            break;
        if (sig < 19) {
            m = m * 10 + (unsigned)(c - '0');
            if (m)
                sig++;
        } else {
            exact = 0;
        }
    }
    if (p + 1 < end && *p == '.' && is(p[1], CL_DIGIT)) {
        isfloat = 1;
        for (p++; p < end; p++) {
            char c = *p;
            if (c == '_')
                continue;
            if (!is(c, CL_DIGIT))
                break;
            if (sig < 19) {
                m = m * 10 + (unsigned)(c - '0');
                if (m)
                    sig++;
                e--;
            } else {
                exact = 0;
            }
        }
    }
    if (p < end && (*p | 32) == 'e') {
        const char *q = p + 1;
        long x = 0;
        int neg = 0;
        if (q < end && (*q == '+' || *q == '-'))
            neg = *q++ == '-';
        if (q >= end || !is(*q, CL_DIGIT))
            lexerr(lx, E1051, start, "malformed number");
        for (p = q; p < end && (is(*p, CL_DIGIT) || *p == '_'); p++) {
            if (*p != '_') {
                if (x < 100000)
                    x = x * 10 + (*p - '0');
                else
                    exact = 0;
            }
        }
        e += neg ? -x : x;
        isfloat = 1;
    }

    if (p < end && *p == 'i' && !isfloat) {
        const char *s;
        uint64_t v = 0;
        for (s = start; s < p; s++) {
            if (*s == '_')
                continue;
            if (v > (UINT64_C(0x7FFFFFFFFFFFFFFF) - (unsigned)(*s - '0')) / 10)
                lexerr(lx, E1052, start, "integer literal is too large");
            v = v * 10 + (unsigned)(*s - '0');
        }
        t->t = TKC_INTEGER;
        t->v.i = (int64_t)v;
        return endnumber(lx, start, p + 1);
    }

    t->t = TKC_NUMBER;
    /* Exact when the mantissa and the power of ten are both exact doubles:
       one correctly rounded operation. */
    if (exact && sig <= 15 && e >= -22 && e <= 22)
        t->v.n = e < 0 ? (double)m / pow10tab[-e] : (double)m * pow10tab[e];
    else
        t->v.n = slowdouble(lx, start, p);
    return endnumber(lx, start, p);
}

/* ---- Strings (docs/language/lexical.md). ---- */

static int hexval(char c)
{
    return is(c, CL_DIGIT) ? c - '0' : (c | 32) - 'a' + 10;
}

static void pututf8(tkc_C *C, uint32_t x)
{
    if (x < 0x80) {
        tkc_putc(C, (char)x);
    } else if (x < 0x800) {
        tkc_putc(C, (char)(0xC0 | x >> 6));
        tkc_putc(C, (char)(0x80 | (x & 63)));
    } else if (x < 0x10000) {
        tkc_putc(C, (char)(0xE0 | x >> 12));
        tkc_putc(C, (char)(0x80 | (x >> 6 & 63)));
        tkc_putc(C, (char)(0x80 | (x & 63)));
    } else {
        tkc_putc(C, (char)(0xF0 | x >> 18));
        tkc_putc(C, (char)(0x80 | (x >> 12 & 63)));
        tkc_putc(C, (char)(0x80 | (x >> 6 & 63)));
        tkc_putc(C, (char)(0x80 | (x & 63)));
    }
}

static int hashesat(const char *p, const char *end, int hashes)
{
    int i;
    if (end - p < hashes)
        return 0;
    for (i = 0; i < hashes; i++)
        if (p[i] != '#')
            return 0;
    return 1;
}

static int tripleat(const char *p, const char *end)
{
    return end - p >= 3 && p[0] == '"' && p[1] == '"' && p[2] == '"';
}

/* At the start of a content line of a """ string: strips the closing line's
   indentation. A line holding only whitespace may be shorter. */
static const char *stripindent(tkc_Lex *lx, const char *p, const char *close, uint32_t indent)
{
    const char *end = lx->end, *q;
    uint32_t k;
    for (k = 0; k < indent && p < end && *p == close[k]; k++)
        p++;
    if (k == indent)
        return p;
    for (q = p; q < end && (*q == ' ' || *q == '\t'); q++)
        ;
    if (q < end && *q != '\n' && *q != '\r')
        lexerr(lx, E1053, p, "line in multi-line string is indented less than its closing delimiter");
    return q;
}

/* At the closing line of a """ string: skips the indentation and the
   delimiter. */
static const char *endmulti(const char *p, uint32_t indent, int hashes)
{
    return p + indent + 3 + hashes;
}

/* Reads string text into C->buf. Returns 1 after the closing delimiter, or
   0 after the "\(" that opens an interpolation. close is the closing line
   of a """ string, or NULL; hashes > 0 for a raw string. */
static int readtext(tkc_Lex *lx, const char **pp, const char *close, uint32_t indent, int hashes)
{
    tkc_C *C = lx->C;
    const char *p = *pp, *end = lx->end;
    for (;;) {
        char c;
        if (p >= end)
            lexerr(lx, E1054, p, "unfinished string");
        c = *p;
        if (c == '"') {
            if (close == NULL) {
                if (hashesat(p + 1, end, hashes)) {
                    *pp = p + 1 + hashes;
                    return 1;
                }
            } else if (tripleat(p, end) && hashesat(p + 3, end, hashes)) {
                lexerr(lx, E1055, p, "multi-line string delimiter must begin a new line");
            }
            tkc_putc(C, c);
            p++;
            continue;
        }
        if (c == '\n' || c == '\r') {
            if (close == NULL)
                lexerr(lx, E1054, p, "unfinished string");
            p = newline(lx, p);
            if (p == close) {
                *pp = endmulti(p, indent, hashes);
                return 1;
            }
            tkc_putc(C, '\n');
            p = stripindent(lx, p, close, indent);
            continue;
        }
        if (c != '\\' || hashes > 0) {
            tkc_putc(C, c);
            p++;
            continue;
        }

        /* An escape. */
        if (++p >= end)
            lexerr(lx, E1054, p, "unfinished string");
        c = *p;
        switch (c) {
        case 'n': tkc_putc(C, '\n'); p++; break;
        case 't': tkc_putc(C, '\t'); p++; break;
        case 'r': tkc_putc(C, '\r'); p++; break;
        case 'a': tkc_putc(C, '\a'); p++; break;
        case 'b': tkc_putc(C, '\b'); p++; break;
        case 'f': tkc_putc(C, '\f'); p++; break;
        case 'v': tkc_putc(C, '\v'); p++; break;
        case '\\': case '"': case '\'':
            tkc_putc(C, c);
            p++;
            break;
        case '(':
            *pp = p + 1;
            return 0;
        case 'x':
            if (end - p < 3 || !is(p[1], CL_HEX) || !is(p[2], CL_HEX))
                lexerr(lx, E1056, p - 1, "invalid hexadecimal escape");
            tkc_putc(C, (char)(hexval(p[1]) * 16 + hexval(p[2])));
            p += 3;
            break;
        case 'u': {
            uint32_t x = 0;
            int n = 0;
            const char *at = p - 1;
            if (++p >= end || *p != '{')
                lexerr(lx, E1057, at, "invalid unicode escape");
            for (p++; p < end && is(*p, CL_HEX) && n < 8; p++, n++)
                x = x * 16 + (uint32_t)hexval(*p);
            if (n == 0 || p >= end || *p != '}' || x > 0x10FFFF || (x >= 0xD800 && x <= 0xDFFF))
                lexerr(lx, E1057, at, "invalid unicode escape");
            p++;
            pututf8(C, x);
            break;
        }
        case 'z':
            /* Skips whitespace and newlines. */
            for (p++; p < end; ) {
                if (*p == '\n' || *p == '\r') {
                    p = newline(lx, p);
                    if (p == close) {
                        *pp = endmulti(p, indent, hashes);
                        return 1;
                    }
                } else if (is(*p, CL_SPACE)) {
                    p++;
                } else {
                    break;
                }
            }
            break;
        case '\n': case '\r':
            /* Line continuation in a """ string, as in Swift. */
            if (close == NULL)
                lexerr(lx, E1054, p, "unfinished string");
            p = newline(lx, p);
            if (p == close) {
                *pp = endmulti(p, indent, hashes);
                return 1;
            }
            p = stripindent(lx, p, close, indent);
            break;
        default:
            if (is(c, CL_DIGIT)) {
                /* \ddd: up to three decimal digits. */
                unsigned x = 0;
                int n;
                const char *at = p - 1;
                for (n = 0; n < 3 && p < end && is(*p, CL_DIGIT); n++, p++)
                    x = x * 10 + (unsigned)(*p - '0');
                if (x > 255)
                    lexerr(lx, E1058, at, "decimal escape is too large");
                tkc_putc(C, (char)x);
                break;
            }
            lexerr(lx, E1059, p - 1, "invalid escape sequence");
        }
    }
}

/* p is at the first quote; hashes counts the # before it. */
static const char *lexstring(tkc_Lex *lx, tkc_Token *t, const char *p, int hashes)
{
    tkc_C *C = lx->C;
    const char *end = lx->end, *close = NULL, *open = p;
    uint32_t indent = 0;
    int done;
    C->buflen = 0;
    if (tripleat(p, end)) {
        const char *q;
        /* The content starts on the next line (Swift's rule). */
        for (p += 3; p < end && (*p == ' ' || *p == '\t'); p++)
            ;
        if (p >= end || (*p != '\n' && *p != '\r'))
            lexerr(lx, E1060, open, "multi-line string content must begin on a new line");
        p = newline(lx, p);
        /* The closing line is the first one that starts with the delimiter
           after its indentation. */
        for (q = p;;) {
            const char *ls = q;
            while (q < end && (*q == ' ' || *q == '\t'))
                q++;
            if (tripleat(q, end) && hashesat(q + 3, end, hashes)) {
                close = ls;
                indent = (uint32_t)(q - ls);
                break;
            }
            while (q < end && *q != '\n' && *q != '\r')
                q++;
            if (q >= end)
                lexerr(lx, E1054, open, "unfinished string");
            q += (*q == '\r' && q + 1 < end && q[1] == '\n') ? 2 : 1;
        }
        if (p == close) {
            p = endmulti(p, indent, hashes);
            done = 1;
        } else {
            p = stripindent(lx, p, close, indent);
            done = readtext(lx, &p, close, indent, hashes);
        }
    } else {
        p++;
        done = readtext(lx, &p, NULL, 0, hashes);
    }
    t->v.s = tkc_intern(C, C->buf, C->buflen);
    if (done) {
        t->t = TKC_STRING;
    } else {
        tkc_Interp *in;
        if (lx->nint == lx->capint) {
            tkc_Interp *grown = (tkc_Interp *)tkc_arena(lx->C, (size_t)lx->capint * 2 * sizeof *grown);
            memcpy(grown, lx->ints, (size_t)lx->nint * sizeof *grown);
            lx->ints = grown;
            lx->capint *= 2;
        }
        (void)open;
        in = &lx->ints[lx->nint++];
        in->depth = 0;
        in->indent = indent;
        in->close = close;
        t->t = TKC_ISTART;
    }
    return p;
}

/* At the `)` that ends an interpolation: the rest of the string. */
static const char *resume(tkc_Lex *lx, tkc_Token *t, const char *p)
{
    tkc_C *C = lx->C;
    tkc_Interp *in = &lx->ints[lx->nint - 1];
    C->buflen = 0;
    if (readtext(lx, &p, in->close, in->indent, 0)) {
        lx->nint--;
        t->t = TKC_IEND;
    } else {
        t->t = TKC_IMID;
    }
    t->v.s = tkc_intern(C, C->buf, C->buflen);
    return p;
}

/* ---- Tokens. ---- */

static void lexone(tkc_Lex *lx, tkc_Token *t);

static void lex(tkc_Lex *lx, tkc_Token *t)
{
    lexone(lx, t);
    if (tkc_unlikely(lx->C->onlex != NULL))
        lx->C->onlex(lx->C->onlexud, t->t, t->pos, OFF(lx, lx->p), t->flags);
}

static void lexone(tkc_Lex *lx, tkc_Token *t)
{
    const char *p = lx->p, *end = lx->end;
    uint8_t flags = 0;
    char c;

    /* Whitespace and comments. */
    for (;;) {
        if (p >= end) {
            if (lx->nint)
                lexerr(lx, E1054, p, "unfinished string");
            t->t = TKC_EOF;
            t->flags = flags | TKC_TF_NL;
            t->pos = OFF(lx, p);
            lx->p = p;
            return;
        }
        c = *p;
        if (c == ' ' || c == '\t') {
            /* Indentation comes in runs. */
            do
                p++;
            while (p < end && (*p == ' ' || *p == '\t'));
            flags |= TKC_TF_SP;
        } else if (is(c, CL_SPACE)) {
            p++;
            flags |= TKC_TF_SP;
        } else if (c == '\n' || c == '\r') {
            p = newline(lx, p);
            flags |= TKC_TF_SP | TKC_TF_NL;
        } else if (c == '/' && p + 1 < end && p[1] == '/') {
            const char *open = p;
            for (p += 2; p < end && *p != '\n' && *p != '\r'; p++)
                ;
            flags |= TKC_TF_SP;
            if (tkc_unlikely(lx->C->onlex != NULL))
                lx->C->onlex(lx->C->onlexud, TKC_COMMENT, OFF(lx, open), OFF(lx, p), flags);
        } else if (c == '/' && p + 1 < end && p[1] == '*') {
            /* Block comments nest, as in Swift. */
            const char *open = p;
            int depth = 1;
            for (p += 2; depth > 0;) {
                if (p >= end)
                    lexerr(lx, E1061, open, "unfinished comment");
                if (*p == '\n' || *p == '\r') {
                    p = newline(lx, p);
                    flags |= TKC_TF_NL;
                } else if (*p == '*' && p + 1 < end && p[1] == '/') {
                    depth--;
                    p += 2;
                } else if (*p == '/' && p + 1 < end && p[1] == '*') {
                    depth++;
                    p += 2;
                } else {
                    p++;
                }
            }
            flags |= TKC_TF_SP;
            if (tkc_unlikely(lx->C->onlex != NULL))
                lx->C->onlex(lx->C->onlexud, TKC_COMMENT, OFF(lx, open), OFF(lx, p), flags);
        } else {
            break;
        }
    }

    t->flags = flags;
    t->pos = OFF(lx, p);

    if (is(c, CL_ALPHA)) {
        const char *s = p;
        tkc_Name *n;
        for (p++; p < end && is(*p, CL_IDENT); p++)
            ;
        n = tkc_intern(lx->C, s, (size_t)(p - s));
        t->t = n->kw ? n->kw : TKC_NAME;
        t->v.s = n;
        lx->p = p;
        return;
    }
    if (is(c, CL_DIGIT) || (c == '.' && p + 1 < end && is(p[1], CL_DIGIT))) {
        lx->p = lexnumber(lx, t, p);
        return;
    }

#define NEXT(k) (p + (k) < end ? p[k] : 0)
#define TOK(type, n) do { t->t = (type); p += (n); } while (0)
    switch (c) {
    case '+': if (NEXT(1) == '=') TOK(TKC_ADDEQ, 2); else TOK(TKC_PLUS, 1); break;
    case '-':
        if (NEXT(1) == '=') TOK(TKC_SUBEQ, 2);
        else if (NEXT(1) == '>') TOK(TKC_ARROW, 2);
        else TOK(TKC_MINUS, 1);
        break;
    case '*': if (NEXT(1) == '=') TOK(TKC_MULEQ, 2); else TOK(TKC_STAR, 1); break;
    case '/': if (NEXT(1) == '=') TOK(TKC_DIVEQ, 2); else TOK(TKC_SLASH, 1); break;
    case '%': if (NEXT(1) == '=') TOK(TKC_MODEQ, 2); else TOK(TKC_PERCENT, 1); break;
    case '^': if (NEXT(1) == '=') TOK(TKC_POWEQ, 2); else TOK(TKC_CARET, 1); break;
    case '~':
        if (NEXT(1) != '/')
            lexerr(lx, E1062, p, "unexpected '~' (floor division is '~/')");
        if (NEXT(2) == '=') TOK(TKC_IDIVEQ, 3); else TOK(TKC_IDIV, 2);
        break;
    case '.':
        if (NEXT(1) == '.') {
            if (NEXT(2) == '.') TOK(TKC_ELLIPSIS, 3);
            else if (NEXT(2) == '<') TOK(TKC_RANGE, 3);
            else if (NEXT(2) == '=') TOK(TKC_CONCATEQ, 3);
            else TOK(TKC_CONCAT, 2);
        } else {
            TOK(TKC_DOT, 1);
        }
        break;
    case '#': {
        int h = 1;
        if (p == lx->src && NEXT(1) == '!') {
            /* Shebang (docs/language/lexical.md): skip the line, then lex again. */
            while (p < end && *p != '\n' && *p != '\r')
                p++;
            lx->p = p;
            lexone(lx, t);
            return;
        }
        while (h < 256 && NEXT(h) == '#')
            h++;
        if (NEXT(h) == '"') {
            lx->p = lexstring(lx, t, p + h, h);
            return;
        }
        TOK(TKC_HASH, 1);
        break;
    }
    case '=':
        if (NEXT(1) == '=') TOK(TKC_EQ, 2);
        else if (NEXT(1) == '>') TOK(TKC_FATARROW, 2);
        else TOK(TKC_ASSIGN, 1);
        break;
    case '!': if (NEXT(1) == '=') TOK(TKC_NE, 2); else TOK(TKC_NOT, 1); break;
    case '<': if (NEXT(1) == '=') TOK(TKC_LE, 2); else TOK(TKC_LT, 1); break;
    case '>': if (NEXT(1) == '=') TOK(TKC_GE, 2); else TOK(TKC_GT, 1); break;
    case '&': if (NEXT(1) == '&') TOK(TKC_AND, 2); else TOK(TKC_AMP, 1); break;
    case '|': if (NEXT(1) == '|') TOK(TKC_OR, 2); else TOK(TKC_PIPE, 1); break;
    case '?':
        if (NEXT(1) == '?') {
            if (NEXT(2) == '=') TOK(TKC_COALESCEEQ, 3); else TOK(TKC_COALESCE, 2);
        } else if (NEXT(1) == '.' && !is(NEXT(2), CL_DIGIT)) {
            TOK(TKC_QDOT, 2);
        } else {
            TOK(TKC_QUESTION, 1);
        }
        break;
    case '(':
        if (lx->nint)
            lx->ints[lx->nint - 1].depth++;
        TOK(TKC_LPAREN, 1);
        break;
    case ')':
        if (lx->nint) {
            if (lx->ints[lx->nint - 1].depth == 0) {
                lx->p = resume(lx, t, p + 1);
                return;
            }
            lx->ints[lx->nint - 1].depth--;
        }
        TOK(TKC_RPAREN, 1);
        break;
    case '[': TOK(TKC_LBRACKET, 1); break;
    case ']': TOK(TKC_RBRACKET, 1); break;
    case '{': TOK(TKC_LBRACE, 1); break;
    case '}': TOK(TKC_RBRACE, 1); break;
    case ',': TOK(TKC_COMMA, 1); break;
    case ':': TOK(TKC_COLON, 1); break;
    case ';': TOK(TKC_SEMI, 1); break;
    case '"':
        lx->p = lexstring(lx, t, p, 0);
        return;
    case '@': {
        const char *s = p + 1;
        if (s >= end || !is(*s, CL_ALPHA))
            lexerr(lx, E1065, p, "expected an attribute name after '@'");
        for (p = s + 1; p < end && is(*p, CL_IDENT); p++)
            ;
        t->t = TKC_ATTR;
        t->v.s = tkc_intern(lx->C, s, (size_t)(p - s));
        lx->p = p;
        return;
    }
    case '$': {
        int64_t x = 0;
        const char *s = p;
        if (!is(NEXT(1), CL_DIGIT))
            lexerr(lx, E1063, p, "expected a digit after '$'");
        for (p++; p < end && is(*p, CL_DIGIT); p++) {
            x = x * 10 + (*p - '0');
            if (x > 255)
                lexerr(lx, E1064, s, "closure parameter number is too large");
        }
        t->t = TKC_DOLLAR;
        t->v.i = x;
        lx->p = endnumber(lx, s, p);
        return;
    }
    default:
        lexerr(lx, E1065, p, "unexpected character");
    }
#undef NEXT
#undef TOK
    lx->p = p;
}

void tkc_lexinit(tkc_Lex *lx, tkc_C *C, const char *src, size_t len)
{
    lx->C = C;
    lx->src = lx->p = src;
    lx->end = src + len;
    lx->hasahead = 0;
    lx->nint = 0;
    lx->capint = TKC_LOCALINTERP;
    lx->ints = lx->local;
    if (len > 0xFFFFFFF0u)
        tkc_errorcode(C, E1066, 0, "source is too large");
    lex(lx, &lx->tok);
}

void tkc_next(tkc_Lex *lx)
{
    if (lx->hasahead) {
        lx->tok = lx->ahead;
        lx->hasahead = 0;
    } else {
        lex(lx, &lx->tok);
    }
}

const tkc_Token *tkc_peek(tkc_Lex *lx)
{
    if (!lx->hasahead) {
        lex(lx, &lx->ahead);
        lx->hasahead = 1;
    }
    return &lx->ahead;
}

void tkc_lexsave(tkc_Lex *lx, tkc_LexState *st)
{
    st->lx = *lx;
    st->saved = NULL;
    if (lx->ints != lx->local && lx->nint > 0) {
        st->saved = (tkc_Interp *)tkc_arena(lx->C, (size_t)lx->nint * sizeof *st->saved);
        memcpy(st->saved, lx->ints, (size_t)lx->nint * sizeof *st->saved);
    }
}

void tkc_lexrestore(tkc_Lex *lx, const tkc_LexState *st)
{
    *lx = st->lx;
    /* The local stack came back with the copy; point at it again. */
    if (st->lx.ints == st->lx.local)
        lx->ints = lx->local;
    else if (st->saved)
        memcpy(lx->ints, st->saved, (size_t)lx->nint * sizeof *st->saved);
}

#endif
