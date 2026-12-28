/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Lexer (docs/language/lexical.md, docs/internals/compiler.md): one token of lookahead, newline
** tracking for the statement rules, string interpolation.
*/
#ifndef TKC_LEX_H
#define TKC_LEX_H

#include "tkc_comp.h"

enum {
    TKC_EOF,
    TKC_NAME,       /* v.s */
    TKC_NUMBER,     /* v.n */
    TKC_INTEGER,    /* v.i: 42i */
    TKC_STRING,     /* v.s: contents, escapes applied */
    TKC_ISTART,     /* v.s: text before the first \( */
    TKC_IMID,       /* v.s: text between two interpolations */
    TKC_IEND,       /* v.s: text after the last interpolation */
    TKC_DOLLAR,     /* v.i: $0, $1, ... */

    /* Keywords (docs/language/lexical.md), in order. */
    TKC_AS, TKC_ASYNC, TKC_AWAIT, TKC_BREAK, TKC_CASE, TKC_CATCH, TKC_CLASS,
    TKC_CONTINUE, TKC_DEFAULT, TKC_DEINIT, TKC_DO, TKC_ELSE, TKC_ENUM,
    TKC_EXTENSION, TKC_FALSE, TKC_FOR, TKC_FUNC, TKC_GUARD, TKC_IF,
    TKC_IMPORT, TKC_IN, TKC_INIT, TKC_IS, TKC_LET, TKC_NIL, TKC_OVERRIDE,
    TKC_PREFIX, TKC_PRIVATE, TKC_PROTOCOL, TKC_PUBLIC, TKC_REPEAT,
    TKC_RETURN, TKC_SELF, TKC_STATIC, TKC_STRUCT, TKC_SUBSCRIPT, TKC_SUPER,
    TKC_SWITCH, TKC_THROW, TKC_TRUE, TKC_TRY, TKC_TYPEALIAS, TKC_VAR,
    TKC_WHERE, TKC_WHILE,

    /* Operators and punctuation (docs/language/lexical.md). */
    TKC_PLUS, TKC_MINUS, TKC_STAR, TKC_SLASH, TKC_IDIV, TKC_PERCENT,
    TKC_CARET, TKC_CONCAT, TKC_HASH, TKC_EQ, TKC_NE, TKC_LT, TKC_LE, TKC_GT,
    TKC_GE, TKC_AND, TKC_OR, TKC_NOT, TKC_COALESCE, TKC_QUESTION, TKC_QDOT,
    TKC_DOT, TKC_ELLIPSIS, TKC_RANGE, TKC_ASSIGN, TKC_ADDEQ, TKC_SUBEQ,
    TKC_MULEQ, TKC_DIVEQ, TKC_IDIVEQ, TKC_MODEQ, TKC_POWEQ, TKC_CONCATEQ,
    TKC_COALESCEEQ, TKC_LPAREN, TKC_RPAREN, TKC_LBRACKET, TKC_RBRACKET,
    TKC_LBRACE, TKC_RBRACE, TKC_COMMA, TKC_COLON, TKC_SEMI, TKC_ARROW,
    TKC_FATARROW, TKC_AMP, TKC_PIPE,
    TKC_ATTR,       /* v.s: the name of @name (docs/language/lexical.md) */

    TKC_NTOKENS,
    TKC_COMMENT     /* only to tkc_C.onlex */
};

#define TKC_FIRSTKW TKC_AS
#define TKC_LASTKW TKC_WHILE

/* Token flags. */
#define TKC_TF_NL 1 /* a newline comes before the token */
#define TKC_TF_SP 2 /* whitespace or a comment comes before the token */

typedef struct tkc_Token {
    uint8_t t;
    uint8_t flags;
    uint32_t pos;               /* byte offset */
    union {
        double n;
        int64_t i;
        tkc_Name *s;
    } v;
} tkc_Token;

/* An open string interpolation: the lexer resumes the string at the `)`
   that closes it. */
typedef struct tkc_Interp {
    uint32_t depth;             /* open parentheses inside the interpolation */
    uint32_t indent;            /* """ strings: indentation to strip */
    const char *close;          /* """ strings: start of the closing line */
} tkc_Interp;

/* Interpolations nest without a fixed limit
   (docs/internals/tables.md): the stack starts in the lexer and grows in the arena. */
#define TKC_LOCALINTERP 8

typedef struct tkc_Lex {
    tkc_C *C;
    const char *src, *p, *end;
    tkc_Token tok;              /* current token */
    tkc_Token ahead;            /* lookahead, when hasahead */
    int hasahead;
    int nint, capint;
    tkc_Interp *ints;           /* local, or an arena block once it grew */
    tkc_Interp local[TKC_LOCALINTERP];
} tkc_Lex;

void tkc_lexkeywords(tkc_C *C);
void tkc_lexinit(tkc_Lex *lx, tkc_C *C, const char *src, size_t len);
void tkc_next(tkc_Lex *lx);
const tkc_Token *tkc_peek(tkc_Lex *lx);

/* Saving and restoring the lexer, for the closure-parameter lookahead. A
   grown interpolation stack is copied too, as the lookahead may change it. */
typedef struct tkc_LexState {
    tkc_Lex lx;
    tkc_Interp *saved;
} tkc_LexState;
void tkc_lexsave(tkc_Lex *lx, tkc_LexState *st);
void tkc_lexrestore(tkc_Lex *lx, const tkc_LexState *st);

/* The spelling of a token type, for messages and dumps. */
const char *tkc_tokname(int t);

#endif
