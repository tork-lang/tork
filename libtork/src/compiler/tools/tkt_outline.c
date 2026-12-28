/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The language server's outline and folding ranges (docs/toolchain/lsp.md):
** the declarations of the parsed AST with their ranges from the recorded
** tokens, and the ranges of brackets, comments, multi-line strings and
** imports that span lines. A syntax error is passed over, so the rest of
** the file still has both.
*/
#include <stdio.h>
#include <stdlib.h>

#include "tkt_front.h"
#include "tkt_tools.h"

/* Declarations the parser reports only to the tools: typealias and type
   func, at their keyword. */
typedef struct Hooked {
    uint32_t *pos;
    uint8_t *kind;
    uint32_t n, cap;
    int oom;
} Hooked;

static void onann(void *ud, int what, uint32_t pos, void *info)
{
    Hooked *h = (Hooked *)ud;
    (void)info;
    if (what != TKC_ANN_ALIAS && what != TKC_ANN_TYPEFUNC)
        return;
    if (h->n == h->cap) {
        uint32_t cap = h->cap ? h->cap * 2 : 16;
        uint32_t *p = (uint32_t *)realloc(h->pos, cap * sizeof *p);
        uint8_t *k = p ? (uint8_t *)realloc(h->kind, cap) : NULL;
        if (p)
            h->pos = p;
        if (k == NULL) {
            h->oom = 1;
            return;
        }
        h->kind = k;
        h->cap = cap;
    }
    h->pos[h->n] = pos;
    h->kind[h->n++] = (uint8_t)(what == TKC_ANN_ALIAS ? TKT_SYMALIAS : TKT_SYMTYPEFUNC);
}

static void onerror(void *ud, unsigned code, uint32_t pos, const char *msg)
{
    (void)ud;
    (void)pos;
    (void)msg;
    (void)code;
}

static int opens(int t)
{
    return t == TKC_LPAREN || t == TKC_LBRACKET || t == TKC_LBRACE || t == TKC_ISTART;
}

static int closes(int t)
{
    return t == TKC_RPAREN || t == TKC_RBRACKET || t == TKC_RBRACE || t == TKC_IEND;
}

/* Tokens that may come before a declaration's name. */
static int modifier(int t)
{
    switch (t) {
    case TKC_PUBLIC: case TKC_PRIVATE: case TKC_STATIC: case TKC_OVERRIDE: case TKC_PREFIX:
    case TKC_ASYNC: case TKC_LET: case TKC_VAR: case TKC_FUNC: case TKC_CLASS: case TKC_STRUCT:
    case TKC_ENUM: case TKC_PROTOCOL: case TKC_EXTENSION: case TKC_TYPEALIAS: case TKC_CASE:
    case TKC_INIT: case TKC_DEINIT: case TKC_SUBSCRIPT:
        return 1;
    default:
        return 0;
    }
}

/* The first token of the declaration whose name or keyword is item i. */
static uint32_t declstart(const tkt_Src *S, uint32_t i)
{
    while (i > 0 && (modifier(S->items[i - 1].t) ||
                     (S->items[i - 1].t == TKC_NAME && i < S->n && S->items[i].t == TKC_FUNC)))
        i--;
    return i;
}

/* The end of the statement starting at item i: the last token before a
   new line, `;` or `,` (when commas end it) outside brackets, or the
   enclosing block's `}`. */
static uint32_t stmtend(const tkt_Src *S, uint32_t i, int commas)
{
    int depth = 0;
    uint32_t last = i, j;
    for (j = i; j < S->n && S->items[j].t != TKC_EOF; j++) {
        const tkt_Item *it = &S->items[j];
        if (it->t == TKC_COMMENT)
            continue;
        if (j > i && depth == 0 && ((it->flags & TKC_TF_NL) || it->t == TKC_SEMI || (commas && it->t == TKC_COMMA)))
            break;
        if (opens(it->t)) {
            depth++;
        } else if (closes(it->t)) {
            if (depth == 0)
                break;
            depth--;
        }
        last = j;
    }
    return S->items[last].end;
}

/* The end of the signature from item i: before the body's `{` or `=`, or
   at the end of the line, outside brackets. */
static uint32_t sigend(const tkt_Src *S, uint32_t i)
{
    int depth = 0;
    uint32_t last = i, j;
    for (j = i; j < S->n && S->items[j].t != TKC_EOF; j++) {
        const tkt_Item *it = &S->items[j];
        if (it->t == TKC_COMMENT)
            continue;
        if (j > i && depth == 0 && ((it->flags & TKC_TF_NL) || it->t == TKC_LBRACE || it->t == TKC_ASSIGN ||
                                    it->t == TKC_SEMI))
            break;
        if (opens(it->t))
            depth++;
        else if (closes(it->t) && depth-- == 0)
            break;
        last = j;
    }
    return S->items[last].end;
}

typedef struct Emit {
    const tkt_Src *S;
    void (*each)(void *ud, const tkt_Symbol *s);
    void *ud;
} Emit;

/* A declaration whose name is item at: its range from item from (or, when
   from is past the end, its first modifier), its name's range up to item
   last. */
static void emitfrom(Emit *E, int kind, int depth, uint32_t at, uint32_t last, int commas, uint32_t from)
{
    const tkt_Src *S = E->S;
    tkt_Symbol s;
    uint32_t start = from < S->n ? from : declstart(S, at);
    if (at >= S->n || last >= S->n)
        return;
    s.kind = kind;
    s.depth = depth;
    s.name = S->src + S->items[at].pos;
    s.namelen = S->items[last].end - S->items[at].pos;
    s.namestart = S->items[at].pos;
    s.nameend = S->items[last].end;
    s.start = S->items[start].pos;
    s.end = stmtend(S, kind == TKT_SYMCASE ? at : start, commas);
    s.sigend = sigend(S, kind == TKT_SYMCASE ? at : start);
    if (s.end < s.nameend)
        s.end = s.nameend;
    if (s.sigend < s.nameend)
        s.sigend = s.nameend;
    E->each(E->ud, &s);
}

static void emit(Emit *E, int kind, int depth, uint32_t at, uint32_t last, int commas)
{
    emitfrom(E, kind, depth, at, last, commas, (uint32_t)-1);
}

/* The item of the name token at or after pos (within a few tokens). */
static uint32_t nameat(const tkt_Src *S, uint32_t pos)
{
    uint32_t i = tkt_find(S, pos), j;
    for (j = i; j < S->n && j < i + 4; j++)
        if (S->items[j].t == TKC_NAME)
            return j;
    return i;
}

static void members(Emit *E, const tkc_SType *x)
{
    const tkt_Src *S = E->S;
    uint32_t i;
    for (i = 0; i < x->nmem; i++) {
        const tkc_Member *m = &x->mems[i];
        uint32_t at = tkt_find(S, m->pos), j;
        int kind;
        switch (m->kind) {
        case TKC_MPROP:
            emit(E, TKT_SYMPROPERTY, 1, nameat(S, m->pos), nameat(S, m->pos), 0);
            continue;
        case TKC_MCASE:
            at = nameat(S, m->pos);
            emit(E, TKT_SYMCASE, 1, at, at, 1);
            continue;
        case TKC_MINIT: kind = TKT_SYMINIT; break;
        case TKC_MDEINIT: kind = TKT_SYMDEINIT; break;
        case TKC_MSUBSCRIPT: kind = TKT_SYMSUBSCRIPT; break;
        case TKC_MOP:
            /* The operator, after `func`. */
            for (j = declstart(S, at); j < S->n && S->items[j].t != TKC_FUNC; j++)
                ;
            if (j + 1 < S->n)
                emit(E, TKT_SYMOPERATOR, 1, j + 1, j + 1, 0);
            continue;
        default:
            emit(E, TKT_SYMMETHOD, 1, nameat(S, m->pos), nameat(S, m->pos), 0);
            continue;
        }
        /* init, deinit, subscript: the keyword is the name. */
        for (j = at; j < S->n && j < at + 4; j++)
            if (S->items[j].t == TKC_INIT || S->items[j].t == TKC_DEINIT || S->items[j].t == TKC_SUBSCRIPT)
                break;
        emit(E, kind, 1, j < S->n ? j : at, j < S->n ? j : at, 0);
    }
}

int tkt_symbols(const char *src, size_t len, void (*each)(void *ud, const tkt_Symbol *s), void *ud)
{
    tkt_Src S;
    Hooked h;
    Emit E;
    const tkc_EList *body;
    uint32_t i, k;
    char err[300];
    memset(&h, 0, sizeof h);
    if (!tkt_openhook(&S, src, len, "=outline", 0, 0, onann, onerror, &h, err, sizeof err) || S.main == NULL ||
        h.oom) {
        tkt_close(&S);
        free(h.pos);
        free(h.kind);
        return 0;
    }
    E.S = &S;
    E.each = each;
    E.ud = ud;
    body = (const tkc_EList *)(const void *)S.main->body;
    k = 0;
    for (i = 0; body && i < body->n; i++) {
        const tkc_Node *s = body->items[i];
        /* The tools' declarations before this statement, in order. */
        for (; k < h.n && h.pos[k] < s->pos; k++)
            emit(&E, h.kind[k], 0, nameat(&S, h.pos[k] + 1), nameat(&S, h.pos[k] + 1), 0);
        switch (s->kind) {
        case TKC_SLOCAL: {
            const tkc_SLocal *x = (const tkc_SLocal *)(const void *)s;
            uint32_t t;
            /* At its let or var. */
            int kind = S.items[tkt_find(&S, s->pos)].t == TKC_VAR ? TKT_SYMVAR : TKT_SYMLET;
            for (t = 0; t < x->nt; t++)
                if (x->targets[t].name)
                    emit(&E, kind, 0, nameat(&S, x->targets[t].pos), nameat(&S, x->targets[t].pos), 0);
            break;
        }
        case TKC_SFUNC: {
            const tkc_SFunc *x = (const tkc_SFunc *)(const void *)s;
            uint32_t at = nameat(&S, x->b.pos), last = at;
            while (last + 2 < S.n && S.items[last + 1].t == TKC_DOT && S.items[last + 2].t == TKC_NAME)
                last += 2;
            emit(&E, x->npath > 1 ? TKT_SYMMETHOD : TKT_SYMFUNC, 0, at, last, 0);
            break;
        }
        case TKC_SIMPORT: {
            const tkc_SImport *x = (const tkc_SImport *)(const void *)s;
            /* The name it binds: the module's, or the one after `as`. */
            uint32_t at = tkt_find(&S, x->b.pos);
            if (at < S.n && S.items[at].t == TKC_NAME)
                emitfrom(&E, TKT_SYMIMPORT, 0, at, at, 0, tkt_find(&S, s->pos));
            break;
        }
        case TKC_STYPE: {
            const tkc_SType *x = (const tkc_SType *)(const void *)s;
            static const int kinds[] = {TKT_SYMCLASS, TKT_SYMENUM, TKT_SYMEXTENSION, TKT_SYMPROTOCOL};
            int knd = (x->h.op == TKC_TCLASS && x->is_value) ? TKT_SYMSTRUCT : kinds[x->h.op];
            uint32_t at = nameat(&S, x->b.pos);
            emit(&E, knd, 0, at, at, 0);
            members(&E, x);
            break;
        }
        default:
            break;
        }
    }
    for (; k < h.n; k++)
        emit(&E, h.kind[k], 0, nameat(&S, h.pos[k] + 1), nameat(&S, h.pos[k] + 1), 0);
    tkt_close(&S);
    free(h.pos);
    free(h.kind);
    return 1;
}

/* ---- Folding ranges. ---- */

static int isline(const tkt_Src *S, const tkt_Item *it)
{
    return it->t == TKC_COMMENT && it->end - it->pos >= 2 && S->src[it->pos + 1] == '/';
}

static int nls(const char *s, uint32_t a, uint32_t b)
{
    int n = 0;
    for (; a < b; a++)
        n += s[a] == '\n';
    return n;
}

int tkt_folds(const char *src, size_t len, void (*each)(void *ud, uint32_t start, uint32_t end, int kind), void *ud)
{
    tkt_Src S;
    Hooked h;
    char err[300];
    uint32_t *stack, top = 0, i;
    memset(&h, 0, sizeof h);
    /* The tokens are recorded even when the parse stops. */
    (void)tkt_openhook(&S, src, len, "=folds", 0, 0, NULL, onerror, &h, err, sizeof err);
    stack = (uint32_t *)malloc((S.n + 1) * sizeof *stack);
    if (stack == NULL || S.oom) {
        free(stack);
        tkt_close(&S);
        return 0;
    }
    for (i = 0; i < S.n && S.items[i].t != TKC_EOF; i++) {
        const tkt_Item *it = &S.items[i];
        if (opens(it->t)) {
            stack[top++] = i;
        } else if (closes(it->t) && top > 0) {
            const tkt_Item *o = &S.items[stack[--top]];
            if (nls(src, o->pos, it->pos) > 0)
                each(ud, o->pos, it->t == TKC_IEND ? it->end : it->pos,
                     it->t == TKC_IEND ? TKT_FOLDSTRING : TKT_FOLDBLOCK);
        } else if (it->t == TKC_STRING && nls(src, it->pos, it->end) > 0) {
            each(ud, it->pos, it->end, TKT_FOLDSTRING);
        } else if (it->t == TKC_COMMENT && !isline(&S, it) && nls(src, it->pos, it->end) > 0) {
            each(ud, it->pos, it->end, TKT_FOLDCOMMENT);
        } else if (isline(&S, it) && (i == 0 || (it->flags & TKC_TF_NL))) {
            /* A run of line comments, each on the line after the one before. */
            uint32_t last = i;
            while (last + 1 < S.n && isline(&S, &S.items[last + 1]) &&
                   nls(src, S.items[last].end, S.items[last + 1].pos) == 1)
                last++;
            if (last > i)
                each(ud, it->pos, S.items[last].end, TKT_FOLDCOMMENT);
            i = last;
        } else if (it->t == TKC_IMPORT && (i == 0 || (it->flags & TKC_TF_NL))) {
            /* A run of imports, each on the line after the one before. */
            uint32_t last = i, j;
            for (;;) {
                for (j = last + 1; j < S.n && S.items[j].t != TKC_EOF && !(S.items[j].flags & TKC_TF_NL); j++)
                    ;
                if (j >= S.n || S.items[j].t != TKC_IMPORT || nls(src, S.items[j - 1].end, S.items[j].pos) != 1)
                    break;
                last = j;
            }
            for (j = last + 1; j < S.n && S.items[j].t != TKC_EOF && !(S.items[j].flags & TKC_TF_NL); j++)
                ;
            if (last > i)
                each(ud, it->pos, S.items[j - 1].end, TKT_FOLDIMPORTS);
            i = j - 1;
        }
    }
    free(stack);
    tkt_close(&S);
    return 1;
}
