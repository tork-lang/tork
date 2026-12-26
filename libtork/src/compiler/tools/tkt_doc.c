/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** tork doc (docs/toolchain/doc.md): the Markdown of a file's
** public declarations, from the resolved AST, the recorded tokens and the
** `///` comments before each declaration.
*/
#include <stdio.h>
#include <stdlib.h>

#include "tkt_front.h"
#include "tkt_tools.h"

typedef struct Doc {
    tkt_Src *S;
    tkt_Write out;
    void *ud;
    int level;                  /* 1 inside a hand-written page: headings one level lower */
    const char *outer;          /* before a type's name in its members' headings: "Logging." */
    /* tkt_docvisit: each declaration goes here instead of the output. */
    void (*visit)(void *ud, const tkt_DocEntry *e);
    void *vud;
    int defs;                   /* a definition file: a top-level let's signature is a type */
} Doc;

static void discard(void *ud, const char *s, size_t n)
{
    (void)ud;
    (void)s;
    (void)n;
}

static void put(Doc *D, const char *s, size_t n)
{
    if (n > 0)
        D->out(D->ud, s, n);
}

static void puts_(Doc *D, const char *s)
{
    put(D, s, strlen(s));
}

/* Tokens that may start a declaration before its name, an attribute among them. */
static int modifier(int t)
{
    switch (t) {
    case TKC_PUBLIC: case TKC_PRIVATE: case TKC_STATIC: case TKC_OVERRIDE: case TKC_PREFIX:
    case TKC_ASYNC: case TKC_LET: case TKC_VAR: case TKC_FUNC: case TKC_CLASS: case TKC_STRUCT:
    case TKC_ENUM: case TKC_PROTOCOL: case TKC_EXTENSION: case TKC_TYPEALIAS: case TKC_CASE:
    case TKC_INIT: case TKC_DEINIT: case TKC_SUBSCRIPT: case TKC_ATTR:
        return 1;
    default:
        return 0;
    }
}

/* The first item of the declaration whose name (or keyword) is at pos. */
static uint32_t declstart(const tkt_Src *S, uint32_t pos)
{
    uint32_t i = tkt_find(S, pos);
    while (i > 0) {
        if (modifier(S->items[i - 1].t)) {
            i--;
        } else if (S->items[i - 1].t == TKC_RPAREN) {
            uint32_t j = i - 1;
            int d = 1;
            while (j > 0 && d > 0) {
                j--;
                if (S->items[j].t == TKC_RPAREN) d++;
                else if (S->items[j].t == TKC_LPAREN) d--;
            }
            if (d == 0 && j > 0 && S->items[j - 1].t == TKC_ATTR)
                i = j - 1;
            else
                break;
        } else {
            break;
        }
    }
    return i;
}

static int newlines(const char *s, uint32_t a, uint32_t b)
{
    int n = 0;
    for (; a < b; a++)
        n += s[a] == '\n';
    return n;
}

static int isdoc(const tkt_Src *S, const tkt_Item *it)
{
    return it->t == TKC_COMMENT && it->end - it->pos >= 3 && memcmp(S->src + it->pos, "///", 3) == 0 &&
           (it->end - it->pos == 3 || S->src[it->pos + 3] != '/');
}

/* Whether line s (n bytes) starts with the markup label text. */
static int label(const char *s, size_t n, const char *text)
{
    size_t k = strlen(text);
    return n >= k && memcmp(s, text, k) == 0;
}

/* Swift's documentation markup (docs/toolchain/doc.md), a line at a time:
   tork doc's sections and the language server's hover share it. */
typedef struct Mark {
    tkt_Write out;
    void *ud;
    int params; /* 1 after "- Parameters:", 2 after a "- Parameter x:" list */
    int code;   /* inside an example's code block */
    int blank;  /* the previous line was empty */
} Mark;

static void mput(Mark *M, const char *s, size_t n)
{
    if (n > 0)
        M->out(M->ud, s, n);
}

static void mputs(Mark *M, const char *s)
{
    mput(M, s, strlen(s));
}

/* "name: text" as a Parameters item, from s (n bytes); 0 without a ':'. */
static int paramitem(Mark *M, const char *s, size_t n)
{
    const char *c = memchr(s, ':', n);
    if (c == NULL)
        return 0;
    mputs(M, "- `");
    mput(M, s, (size_t)(c - s));
    mputs(M, "`:");
    mput(M, c + 1, n - (size_t)(c + 1 - s));
    mputs(M, "\n");
    return 1;
}

/* One comment line, without its `/// `. */
static void markline(Mark *M, const char *s, size_t n)
{
    static const char *const labels[] = {"Returns", "Throws", "Complexity", "Note", "Important", NULL};
    size_t j;
    int indented = n >= 4 && memcmp(s, "    ", 4) == 0;
    if (M->code && !indented) {
        mputs(M, "```\n");
        M->code = 0;
    }
    if (indented && (M->code || M->blank)) {
        /* an example */
        if (!M->code)
            mputs(M, "```swift\n");
        M->code = 1;
        mput(M, s + 4, n - 4);
        mputs(M, "\n");
        return;
    }
    M->blank = n == 0;
    if (label(s, n, "- Parameters:")) {
        mputs(M, "**Parameters**\n\n");
        M->params = 1;
        return;
    }
    if (M->params == 1 && label(s, n, "  - ") && paramitem(M, s + 4, n - 4))
        return;
    if (label(s, n, "- Parameter ") && memchr(s + 12, ':', n - 12)) {
        if (M->params != 2)
            mputs(M, "**Parameters**\n\n");
        M->params = 2;
        paramitem(M, s + 12, n - 12);
        return;
    }
    for (j = 0; labels[j]; j++) {
        char head[32];
        snprintf(head, sizeof head, "- %s:", labels[j]);
        if (label(s, n, head)) {
            if (M->params)
                mputs(M, "\n");
            M->params = 0;
            mputs(M, "**");
            mputs(M, labels[j]);
            mputs(M, ":**");
            mput(M, s + strlen(head), n - strlen(head));
            mputs(M, "\n");
            return;
        }
    }
    if (M->params && (n == 0 || s[0] != ' '))
        M->params = 0;
    mput(M, s, n);
    mputs(M, "\n");
}

static void markend(Mark *M)
{
    if (M->code)
        mputs(M, "```\n");
    M->code = 0;
}

void tkt_docmarkup(const char *text, size_t len, tkt_Write out, void *ud)
{
    Mark M = {0};
    const char *end = text + len;
    M.out = out, M.ud = ud, M.blank = 1;
    while (text < end) {
        const char *nl = memchr(text, '\n', (size_t)(end - text));
        size_t n = nl ? (size_t)(nl - text) : (size_t)(end - text);
        markline(&M, text, n);
        text += n + (nl != NULL);
    }
    markend(&M);
}

/* Writes the text of the `///` lines from item first to item last. */
static void doctext(Doc *D, uint32_t first, uint32_t last)
{
    Mark M = {0};
    uint32_t i;
    M.out = D->out, M.ud = D->ud, M.blank = 1;
    for (i = first; i <= last; i++) {
        const tkt_Item *it = &D->S->items[i];
        const char *s = D->S->src + it->pos + 3;
        size_t n = it->end - it->pos - 3;
        if (n > 0 && *s == ' ')
            s++, n--;
        markline(&M, s, n);
    }
    markend(&M);
}

/* The first item of the `///` run that ends on the line before item i, or
   i when there is none. */
static uint32_t commentstart(const tkt_Src *S, uint32_t i)
{
    uint32_t first = i;
    while (first > 0 && isdoc(S, &S->items[first - 1]) &&
           newlines(S->src, S->items[first - 1].end, S->items[first].pos) == 1)
        first--;
    return first;
}

/* The `///` run that ends on the line before item i: writes it, preceded
   by a blank line; nothing when there is none. */
static void comment(Doc *D, uint32_t i)
{
    uint32_t first = commentstart(D->S, i);
    if (first == i)
        return;
    puts_(D, "\n");
    doctext(D, first, i - 1);
}

/* The signature: the source from item start to the first `{` or `=` outside
   brackets (or the line's end), with its spaces made single. */
/* The item after a signature that starts at item start. */
static uint32_t sigend(const tkt_Src *S, uint32_t start, int member)
{
    uint32_t i;
    int depth = 0;
    for (i = start; i < S->n && S->items[i].t != TKC_EOF; i++) {
        int t = S->items[i].t;
        if (i > start && (S->items[i].flags & TKC_TF_NL) && depth == 0)
            break;
        if (depth == 0 && (t == TKC_LBRACE || t == TKC_ASSIGN || (member && t == TKC_COMMA) || t == TKC_COMMENT))
            break;
        if (t == TKC_LPAREN || t == TKC_LBRACKET || t == TKC_LBRACE || t == TKC_ISTART)
            depth++;
        else if ((t == TKC_RPAREN || t == TKC_RBRACKET || t == TKC_RBRACE || t == TKC_IEND) && depth > 0)
            depth--;
    }
    return i;
}

static void signature(Doc *D, uint32_t start, int member)
{
    const tkt_Src *S = D->S;
    uint32_t i = sigend(S, start, member), end;
    int space = 0;
    size_t k;
    end = i > start ? S->items[i - 1].end : S->items[start].end;
    puts_(D, "\n```swift\n");
    for (k = S->items[start].pos; k < end; k++) {
        char c = S->src[k];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            space = 1;
            continue;
        }
        if (space)
            puts_(D, " ");
        space = 0;
        put(D, &c, 1);
    }
    puts_(D, "\n```\n");
}

static void heading(Doc *D, const char *prefix, const char *name, size_t len)
{
    puts_(D, D->level ? "\n### " : "\n## ");
    puts_(D, prefix);
    put(D, name, len);
    puts_(D, "\n");
}

static void visit(Doc *D, const char *name, size_t len, uint32_t pos, uint32_t start, uint32_t end,
                  const tkc_Func *f, int member, int typed)
{
    tkt_DocEntry e;
    e.name = name;
    e.len = len;
    e.pos = pos;
    e.start = start;
    e.end = end;
    e.comment = commentstart(D->S, start);
    e.f = f;
    e.member = member;
    e.typed = typed;
    D->visit(D->vud, &e);
}

static void declaration(Doc *D, const char *prefix, const char *name, size_t len, uint32_t pos, int member,
                        const tkc_Func *f)
{
    uint32_t start = declstart(D->S, pos);
    if (D->visit) {
        visit(D, name, len, pos, start, sigend(D->S, start, member), f, member, D->defs && !member);
        return;
    }
    heading(D, prefix, name, len);
    signature(D, start, member);
    comment(D, start);
}

static void members(Doc *D, const tkc_SType *x)
{
    char prefix[256];
    uint32_t i;
    snprintf(prefix, sizeof prefix, "%s%s.", D->outer ? D->outer : "", x->name ? x->name->data : x->b.name->data);
    for (i = 0; i < x->nmem; i++) {
        const tkc_Member *m = &x->mems[i];
        uint32_t start;
        if (m->flags & TKC_MF_PRIVATE)
            continue; /* docs/language/types.md#private-members */
        start = declstart(D->S, m->pos);
        const char *name = m->name ? m->name->data : "?";
        size_t len = strlen(name);
        if (m->kind == TKC_MOP) {
            /* The operator, as written after `func`. */
            uint32_t j;
            for (j = start; j < D->S->n && D->S->items[j].t != TKC_FUNC; j++)
                ;
            if (j + 1 < D->S->n) {
                name = D->S->src + D->S->items[j + 1].pos;
                len = D->S->items[j + 1].end - D->S->items[j + 1].pos;
            }
        } else if (m->kind == TKC_MINIT) {
            name = "init", len = 4;
        } else if (m->kind == TKC_MDEINIT) {
            name = "deinit", len = 6;
        } else if (m->kind == TKC_MSUBSCRIPT) {
            name = "subscript", len = 9;
        }
        if (m->kind == TKC_MCASE && D->visit)
            continue; /* a case needs no comment of its own (docs/toolchain/lint.md) */
        if (m->kind == TKC_MCASE) {
            /* Cases share a `case` keyword: the signature is this one's. */
            uint32_t at = tkt_find(D->S, m->pos);
            heading(D, prefix, name, len);
            puts_(D, "\n```swift\ncase ");
            {
                uint32_t j = at, end;
                int depth = 0;
                for (; j < D->S->n; j++) {
                    int t = D->S->items[j].t;
                    if (j > at && depth == 0 && (t == TKC_COMMA || t == TKC_RBRACE || t == TKC_COMMENT ||
                                                 (D->S->items[j].flags & TKC_TF_NL)))
                        break;
                    if (t == TKC_LPAREN)
                        depth++;
                    else if (t == TKC_RPAREN)
                        depth--;
                }
                end = D->S->items[j - 1].end;
                put(D, D->S->src + D->S->items[at].pos, end - D->S->items[at].pos);
            }
            puts_(D, "\n```\n");
            comment(D, start);
            continue;
        }
        declaration(D, prefix, name, len, m->pos, 1, m->f);
    }
}

/* The file's own comment: a `///` run at the top, then a blank line. */
static int filecomment(Doc *D)
{
    const tkt_Src *S = D->S;
    uint32_t last = 0;
    if (S->n == 0 || !isdoc(S, &S->items[0]))
        return 0;
    while (last + 1 < S->n && isdoc(S, &S->items[last + 1]) &&
           newlines(S->src, S->items[last].end, S->items[last + 1].pos) == 1)
        last++;
    if (last + 1 < S->n && S->items[last + 1].t != TKC_EOF &&
        newlines(S->src, S->items[last].end, S->items[last + 1].pos) < 2)
        return 0; /* it documents the first declaration */
    doctext(D, 0, last);
    return 1;
}

/* A file's public declarations. */
static void walkpublic(Doc *D, int decls)
{
    const tkc_EList *body = (const tkc_EList *)(const void *)D->S->main->body;
    uint32_t i;
    for (i = 0; decls && i < body->n; i++) {
        const tkc_Node *s = body->items[i];
        if (!(s->flags & TKC_NF_PUBLIC))
            continue;
        switch (s->kind) {
        case TKC_SLOCAL: {
            const tkc_SLocal *x = (const tkc_SLocal *)(const void *)s;
            if (x->nt > 0 && x->targets[0].name)
                declaration(D, "", x->targets[0].name->data, x->targets[0].name->len, x->targets[0].pos, 0,
                            x->nv > 0 && x->vals[0]->kind == TKC_EFUNC
                                ? ((const tkc_EFunc *)(const void *)x->vals[0])->f : NULL);
            break;
        }
        case TKC_SFUNC: {
            const tkc_SFunc *x = (const tkc_SFunc *)(const void *)s;
            if (x->npath == 1 && x->b.name)
                declaration(D, "", x->b.name->data, x->b.name->len, x->b.pos, 0, x->f);
            break;
        }
        case TKC_STYPE: {
            const tkc_SType *x = (const tkc_SType *)(const void *)s;
            const tkc_Name *n = x->name ? x->name : x->b.name;
            if (n == NULL)
                break;
            declaration(D, x->h.op == TKC_TEXTENSION ? "extension " : "", n->data, n->len, x->b.pos ? x->b.pos : s->pos, 0,
                        NULL);
            members(D, x);
            break;
        }
        default:
            break;
        }
    }
}

int tkt_doc(const char *src, size_t len, int withfile, int decls, tkt_Write out, void *ud, char *err,
            size_t errcap)
{
    tkt_Src S;
    Doc D;
    if (!tkt_open(&S, src, len, "=doc", 1, err, errcap)) {
        tkt_close(&S);
        return 0;
    }
    memset(&D, 0, sizeof D);
    D.S = &S;
    D.out = out;
    D.ud = ud;
    if (withfile)
        filecomment(&D);
    walkpublic(&D, decls);
    tkt_close(&S);
    return 1;
}

/* ---- Definition files (docs/toolchain/doc.md#definition-files). ---- */

/* The checker's type hook, unused: its presence selects a definition
   file's syntax (tkc_C.typedefs). */
static void notype(void *ud, int what, uint32_t pos, void *info)
{
    (void)ud;
    (void)what;
    (void)pos;
    (void)info;
}

/* The fields of the table type opened by the `{` at item open: each field
   name at depth 1 (after `{`, `,` or an attribute, before `:`) is a
   section named lib.field, with its signature up to the `,` or `}` that
   ends it. */
static void fields(Doc *D, const char *lib, size_t liblen, uint32_t open)
{
    const tkt_Src *S = D->S;
    uint32_t i, start = open + 1;
    int depth = 1, attrparen = 0;
    char prefix[256];
    /* A method table of the checker's (`__stringmethods`): its methods are
       written on a receiver, `s.bytes`. */
    if (liblen > 9 && memcmp(lib, "__", 2) == 0 && memcmp(lib + liblen - 7, "methods", 7) == 0)
        snprintf(prefix, sizeof prefix, "%c.", lib[2]);
    else
        snprintf(prefix, sizeof prefix, "%.*s.", (int)liblen, lib);
    for (i = open + 1; i < S->n && depth > 0; i++) {
        int t = S->items[i].t;
        if (t == TKC_COMMENT)
            continue;
        if (attrparen > 0) {
            if (t == TKC_LPAREN) attrparen++;
            else if (t == TKC_RPAREN) attrparen--;
            continue;
        }
        if (t == TKC_ATTR && i + 1 < S->n && S->items[i + 1].t == TKC_LPAREN) {
            attrparen = 1;
            i++;
            continue;
        }
        if (t == TKC_LPAREN || t == TKC_LBRACKET || t == TKC_LBRACE || t == TKC_LT)
            depth++;
        else if (t == TKC_RPAREN || t == TKC_RBRACKET || t == TKC_RBRACE || t == TKC_GT)
            depth--;
        if (depth == 1 && i + 1 < S->n && S->items[i + 1].t == TKC_COLON && t != TKC_COLON && t != TKC_COMMA &&
            t != TKC_ATTR) {
            uint32_t j = i, end;
            int d = 0, ap = 0;
            const char *name = S->src + S->items[i].pos;
            size_t len = S->items[i].end - S->items[i].pos;
            while (start < i && S->items[start].t == TKC_COMMENT)
                start++;
            if (!D->visit)
                heading(D, prefix, name, len);
            for (j = i; j < S->n; j++) {
                int u = S->items[j].t;
                if (ap > 0) {
                    if (u == TKC_LPAREN) ap++;
                    else if (u == TKC_RPAREN) ap--;
                    continue;
                }
                if (u == TKC_ATTR && j + 1 < S->n && S->items[j + 1].t == TKC_LPAREN) {
                    ap = 1;
                    j++;
                    continue;
                }
                if (u == TKC_LPAREN || u == TKC_LBRACKET || u == TKC_LBRACE || u == TKC_LT)
                    d++;
                else if (u == TKC_RPAREN || u == TKC_RBRACKET || u == TKC_RBRACE || u == TKC_GT) {
                    if (d == 0)
                        break;
                    d--;
                } else if (u == TKC_COMMA && d == 0)
                    break;
            }
            end = S->items[j - 1].end;
            if (D->visit) {
                visit(D, name, len, S->items[i].pos, start, j, NULL, 1, 1);
                i = j - 1;
                continue;
            }
            puts_(D, "\n```swift\n");
            {
                size_t k;
                int space = 0;
                for (k = S->items[start].pos; k < end; k++) {
                    char c = S->src[k];
                    if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                        space = 1;
                        continue;
                    }
                    if (space)
                        puts_(D, " ");
                    space = 0;
                    put(D, &c, 1);
                }
            }
            puts_(D, "\n```\n");
            comment(D, start);
            i = j - 1;
        }
        if (depth == 1 && (t == TKC_COMMA || t == TKC_LBRACE))
            start = i + 1;
    }
}

/* A definition file's sections. */
static void walkdefs(Doc *D)
{
    tkt_Src *S = D->S;
    const tkc_EList *body = (const tkc_EList *)(const void *)S->main->body;
    uint32_t i;
    D->defs = 1;
    for (i = 0; i < body->n; i++) {
        const tkc_Node *s = body->items[i];
        if (s->kind == TKC_SLOCAL) {
            const tkc_SLocal *x = (const tkc_SLocal *)(const void *)s;
            uint32_t at, j;
            if (x->nt == 0 || x->targets[0].name == NULL)
                continue;
            at = tkt_find(S, x->targets[0].pos);
            /* `let name: {` is a library table, and `let T: (f) & {` a type
               value: the call's form, then the table's members. Anything
               else is one value. */
            for (j = at; j < S->n && S->items[j].t != TKC_COLON; j++)
                ;
            if (j + 1 < S->n && S->items[j + 1].t == TKC_LBRACE) {
                fields(D, x->targets[0].name->data, x->targets[0].name->len, j + 1);
            } else {
                uint32_t k = j + 1, amp = 0;
                int depth = 0;
                for (; k < S->n; k++) {
                    int t = S->items[k].t;
                    if (t == TKC_LPAREN || t == TKC_LBRACKET || t == TKC_LT)
                        depth++;
                    else if (t == TKC_RPAREN || t == TKC_RBRACKET || t == TKC_GT)
                        depth--;
                    else if (depth == 0 && t == TKC_AMP)
                        amp = k;
                    else if (depth == 0 && (t == TKC_LBRACE || (S->items[k].flags & TKC_TF_NL)))
                        break;
                }
                if (amp && k < S->n && S->items[k].t == TKC_LBRACE && amp + 1 == k) {
                    uint32_t start = declstart(S, x->targets[0].pos), q;
                    int space = 0;
                    if (D->visit) {
                        visit(D, x->targets[0].name->data, x->targets[0].name->len, x->targets[0].pos, start, amp,
                              NULL, 0, 1);
                        fields(D, x->targets[0].name->data, x->targets[0].name->len, k);
                        continue;
                    }
                    heading(D, "", x->targets[0].name->data, x->targets[0].name->len);
                    puts_(D, "\n```swift\n");
                    for (q = S->items[start].pos; q < S->items[amp - 1].end; q++) {
                        char c = S->src[q];
                        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                            space = 1;
                            continue;
                        }
                        if (space)
                            puts_(D, " ");
                        space = 0;
                        put(D, &c, 1);
                    }
                    puts_(D, "\n```\n");
                    comment(D, start);
                    fields(D, x->targets[0].name->data, x->targets[0].name->len, k);
                } else {
                    declaration(D, "", x->targets[0].name->data, x->targets[0].name->len, x->targets[0].pos, 0, NULL);
                }
            }
        } else if (s->kind == TKC_STYPE) {
            const tkc_SType *x = (const tkc_SType *)(const void *)s;
            const tkc_Name *n = x->name ? x->name : x->b.name;
            if (n == NULL)
                continue;
            members(D, x);
        }
    }
}

int tkt_docdefs(const char *src, size_t len, int fragment, tkt_Write out, void *ud, char *err, size_t errcap)
{
    tkt_Src S;
    Doc D;
    if (!tkt_openhook(&S, src, len, "=doc", 0, 0, notype, NULL, NULL, err, errcap)) {
        tkt_close(&S);
        return 0;
    }
    memset(&D, 0, sizeof D);
    D.S = &S;
    D.out = out;
    D.ud = ud;
    D.level = fragment;
    walkdefs(&D);
    tkt_close(&S);
    return 1;
}

/* ---- Modules that export by assignment (docs/toolchain/doc.md). ---- */

/* Whether name is exported: `T.name = name` at the top level. */
static int exported(const tkc_EList *body, const tkc_Name *name)
{
    uint32_t i;
    for (i = 0; i < body->n; i++) {
        const tkc_Node *s = body->items[i];
        const tkc_SAssign *a;
        if (s->kind != TKC_SASSIGN)
            continue;
        a = (const tkc_SAssign *)(const void *)s;
        if (a->nt == 1 && a->nv == 1 && a->targets[0]->kind == TKC_EFIELD && a->vals[0]->kind == TKC_ENAME &&
            ((const tkc_EField *)(const void *)a->targets[0])->name == name &&
            ((const tkc_EName *)(const void *)a->vals[0])->name == name)
            return 1;
    }
    return 0;
}

/* A module's exports by assignment, their sections named prefix + name. */
static void walkmodule(Doc *D, const char *prefix)
{
    tkt_Src *S = D->S;
    const tkc_EList *body = (const tkc_EList *)(const void *)S->main->body;
    uint32_t i;
    for (i = 0; i < body->n; i++) {
        const tkc_Node *s = body->items[i];
        switch (s->kind) {
        case TKC_STYPE: {
            const tkc_SType *x = (const tkc_SType *)(const void *)s;
            const tkc_Name *n = x->name ? x->name : x->b.name;
            if (n == NULL || !exported(body, n))
                break;
            declaration(D, prefix, n->data, n->len, x->b.pos ? x->b.pos : s->pos, 0, NULL);
            D->outer = prefix;
            members(D, x);
            D->outer = NULL;
            break;
        }
        case TKC_SFUNC: {
            const tkc_SFunc *x = (const tkc_SFunc *)(const void *)s;
            if (x->npath == 1 && x->b.name && exported(body, x->b.name)) {
                declaration(D, prefix, x->b.name->data, x->b.name->len, x->b.pos, 0, x->f);
            } else if (x->npath == 2 && exported(body, x->path[0])) {
                /* func Timer.scheduled(...): a static of an exported table. */
                char name[256];
                int n = snprintf(name, sizeof name, "%s.%s", x->path[0]->data, x->path[1]->data);
                if (n > 0) {
                    size_t len = (size_t)n < sizeof name ? (size_t)n : sizeof name - 1;
                    declaration(D, prefix, name, len, x->target ? x->target->pos : s->pos, 0, x->f);
                }
            }
            break;
        }
        case TKC_SLOCAL: {
            const tkc_SLocal *x = (const tkc_SLocal *)(const void *)s;
            if (x->nt > 0 && x->targets[0].name && exported(body, x->targets[0].name))
                declaration(D, prefix, x->targets[0].name->data, x->targets[0].name->len, x->targets[0].pos, 0,
                            x->nv > 0 && x->vals[0]->kind == TKC_EFUNC
                                ? ((const tkc_EFunc *)(const void *)x->vals[0])->f : NULL);
            break;
        }
        case TKC_SASSIGN: {
            /* M.exit = { ... }: an export that is not a declaration. */
            const tkc_SAssign *a = (const tkc_SAssign *)(const void *)s;
            if (a->nt == 1 && a->nv == 1 && a->targets[0]->kind == TKC_EFIELD && a->vals[0]->kind == TKC_EFUNC) {
                const tkc_EField *f = (const tkc_EField *)(const void *)a->targets[0];
                uint32_t start = tkt_find(S, f->obj->pos);
                if (D->visit) {
                    visit(D, f->name->data, f->name->len, f->h.pos + 1, start, sigend(S, start, 0),
                          ((const tkc_EFunc *)(const void *)a->vals[0])->f, 0, 0);
                    break;
                }
                heading(D, prefix, f->name->data, f->name->len);
                signature(D, start, 0);
                comment(D, start);
            }
            break;
        }
        default:
            break;
        }
    }
}

int tkt_docmodule(const char *src, size_t len, const char *module, int fragment, tkt_Write out, void *ud,
                  char *err, size_t errcap)
{
    tkt_Src S;
    Doc D;
    char prefix[128];
    if (!tkt_open(&S, src, len, "=doc", 1, err, errcap)) {
        tkt_close(&S);
        return 0;
    }
    memset(&D, 0, sizeof D);
    D.S = &S;
    D.out = out;
    D.ud = ud;
    D.level = fragment;
    snprintf(prefix, sizeof prefix, "%s.", module);
    walkmodule(&D, prefix);
    tkt_close(&S);
    return 1;
}

void tkt_docvisit(tkt_Src *S, int mode, void (*each)(void *ud, const tkt_DocEntry *e), void *ud)
{
    Doc D;
    memset(&D, 0, sizeof D);
    D.S = S;
    D.out = discard;
    D.visit = each;
    D.vud = ud;
    if (mode == TKT_DOCDEFS)
        walkdefs(&D);
    else if (mode == TKT_DOCMODULE)
        walkmodule(&D, "");
    else
        walkpublic(&D, 1);
}
