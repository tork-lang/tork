/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Parser (docs/internals/compiler.md): recursive descent over the grammar of docs/language/grammar.md,
** with precedence climbing for binary operators. Builds the AST in the
** compilation arena and stops at the first error (docs/internals/compiler.md). Type
** annotations are checked for form and erased, except simple type names,
** which implicit members need (docs/language/types.md).
*/
#include <stdio.h>

#include "tkc_ast.h"
#include "tkc_lex.h"

#ifndef TORK_NO_COMPILER

typedef struct AttrState {
    uint32_t attr;          /* 1 + pos of pending @discardableResult, or 0 */
    uint32_t flags;         /* bitmask of non-repeatable pending attrs */
    uint32_t pos;           /* 1 + pos of first pending attr */
    tkc_Attr *head, *tail;
} AttrState;

typedef struct P {
    tkc_C *C;
    tkc_Lex lx;
    int depth;
    int notrail;    /* no trailing closure here (docs/language/functions.md) */
    int inswitch;   /* case and default end a statement list */
    tkc_Type *ty;   /* the last type parsed, with the type hook set */
    tkc_Name *elem_tname; /* [SimpleName]: element type name from the last type() call */
    AttrState as;   /* pending @attributes before a declaration */
    int group;      /* a typealias's type: a list of labeled parameters may be a group */
} P;

#define T (p->lx.tok)
#define NL(p) ((p)->lx.tok.flags & TKC_TF_NL)
#define NAME(p, i) ((p)->C->names[TKC_N_##i])

static tkc_Node *expr(P *p);
static tkc_Node *block(P *p);
static tkc_Node *closure(P *p);
static tkc_Name *type(P *p);
static tkc_Node *expr(P *p);
static void statement(P *p);
static void statement_r(P *p);
static void softerror(P *p, unsigned code, uint32_t pos, const char *msg);
static void attributes(P *p);
static void attrend(P *p);
static void attrtake(P *p, tkc_Func *f);
static AttrState attrpop(P *p);
static void attrapply(P *p, AttrState *as, tkc_Func *f);

/* ---- Helpers. ---- */

static void next(P *p)
{
    tkc_next(&p->lx);
}

static const char *describe(P *p, char *buf, size_t n)
{
    switch (T.t) {
    case TKC_NAME:
        snprintf(buf, n, "'%.40s'", T.v.s->data);
        return buf;
    case TKC_NUMBER: case TKC_INTEGER:
        return "a number";
    case TKC_STRING: case TKC_ISTART: case TKC_IMID: case TKC_IEND:
        return "a string";
    case TKC_EOF:
        return "the end of the file";
    default:
        snprintf(buf, n, "'%s'", tkc_tokname(T.t));
        return buf;
    }
}

TKC_NORETURN static void unexpected(P *p, const char *what)
{
    char buf[64];
    tkc_errorcode(p->C, E1067, T.pos, "expected %s, found %s", what, describe(p, buf, sizeof buf));
}

static int accept(P *p, int t)
{
    if (T.t != t)
        return 0;
    next(p);
    return 1;
}

static void expect(P *p, int t)
{
    if (T.t != t) {
        char what[16];
        snprintf(what, sizeof what, "'%s'", tkc_tokname(t));
        unexpected(p, what);
    }
    next(p);
}

/* A closing token, with the opening one named when they are on different
   lines. */
static void closetok(P *p, int t, int open, uint32_t openpos)
{
    if (T.t != t) {
        char what[64];
        uint32_t line, col;
        tkc_where(p->C, openpos, &line, &col);
        snprintf(what, sizeof what, "'%s' to close '%s' at line %u", tkc_tokname(t),
                 tkc_tokname(open), (unsigned)line);
        unexpected(p, what);
    }
    next(p);
}

static tkc_Name *expectname(P *p)
{
    tkc_Name *n;
    if (T.t != TKC_NAME)
        unexpected(p, "a name");
    n = T.v.s;
    next(p);
    return n;
}

/* After `.`: keywords are field names too (x.default, super.init). */
static tkc_Name *fieldname(P *p)
{
    tkc_Name *n;
    if (T.t != TKC_NAME && (T.t < TKC_FIRSTKW || T.t > TKC_LASTKW))
        unexpected(p, "a field name");
    n = T.v.s;
    next(p);
    return n;
}

static void enter(P *p)
{
    if (++p->depth > TKC_MAXDEPTH)
        tkc_errorcode(p->C, E1068, T.pos, "code is nested too deeply");
}

#define leave(p) ((p)->depth--)

static void *node(P *p, size_t size, int kind, uint32_t pos)
{
    tkc_Node *n = (tkc_Node *)tkc_arena(p->C, size);
    memset(n, 0, size);
    n->kind = (uint8_t)kind;
    n->pos = pos;
    return n;
}

#define NEW(p, T_, kind, pos) ((T_ *)node(p, sizeof(T_), kind, pos))

static tkc_Node *leaf(P *p, int kind)
{
    tkc_Node *n = NEW(p, tkc_Node, kind, T.pos);
    next(p);
    return n;
}

static tkc_Node *string(P *p, tkc_Name *s, uint32_t pos)
{
    tkc_EString *e = NEW(p, tkc_EString, TKC_ESTRING, pos);
    e->s = s;
    return &e->h;
}

static tkc_Node *name(P *p, tkc_Name *n, uint32_t pos)
{
    tkc_EName *e = NEW(p, tkc_EName, TKC_ENAME, pos);
    e->name = n;
    return &e->h;
}

static tkc_Node *list(P *p, int kind, uint32_t pos, uint32_t base)
{
    tkc_EList *l = NEW(p, tkc_EList, kind, pos);
    l->n = p->C->stktop - base;
    l->items = (tkc_Node **)tkc_collect(p->C, base);
    return &l->h;
}

/* Statement ends (docs/language/lexical.md): a newline, `;`, `}` or the end. */
static void endstmt(P *p)
{
    if (T.t == TKC_SEMI) {
        next(p);
        return;
    }
    if (T.t == TKC_RBRACE || T.t == TKC_EOF || NL(p))
        return;
    unexpected(p, "a newline or ';' after the statement");
}

/* ---- Types (docs/language/type-annotations.md): checked for form, then erased. With the
   type hook set (docs/toolchain/check.md), each is built as a tkc_Type, left in
   p->ty by type(). ---- */

#define TOOLS(p) ((p)->C->ontype != NULL)

static tkc_Type *newty(P *p, int kind, uint32_t pos)
{
    tkc_Type *t;
    if (!TOOLS(p))
        return NULL;
    t = tkc_new(p->C, tkc_Type);
    memset(t, 0, sizeof *t);
    t->kind = (uint8_t)kind;
    t->pos = pos;
    return t;
}

/* Keep only typeof nodes; ordinary annotations add no resolver storage. */
static void typequeries(P *p, int what, uint32_t pos, tkc_Type *t)
{
    uint32_t i;
    if (!t) return;
    if (t->kind == TKC_TYTYPEOF) {
        tkc_TypeQuery *q = tkc_new(p->C, tkc_TypeQuery);
        q->type = t;
        q->pos = pos;
        q->what = (uint8_t)what;
        q->resolved = 0;
        q->next = p->C->queries->first;
        p->C->queries->first = q;
        p->C->queries->count++;
        return;
    }
    typequeries(p, what, pos, t->a);
    typequeries(p, what, pos, t->b);
    for (i = 0; i < t->n; i++) typequeries(p, what, pos, t->items[i]);
    for (i = 0; t->gen && i < t->gen->n; i++)
        typequeries(p, what, pos, t->gen->bounds[i]);
}

/* Associate erased value expressions with the same declaration or cast whose
   lexical bindings the resolver already owns. No new tooling hook is needed. */
static void report(P *p, int what, uint32_t pos, void *info)
{
    if (p->C->ontype && info) {
        if (p->C->queries) {
            tkc_Generics *g = NULL;
            uint32_t i;
            switch (what) {
            case TKC_ANN_BIND: case TKC_ANN_TUPLE: case TKC_ANN_RET: case TKC_ANN_CAST:
                typequeries(p, what, pos, (tkc_Type *)info);
                break;
            case TKC_ANN_ALIAS: {
                tkc_TypeAlias *a = (tkc_TypeAlias *)info;
                typequeries(p, what, pos, a->type);
                g = a->gen;
                break;
            }
            case TKC_ANN_GEN:
                g = (tkc_Generics *)info;
                break;
            }
            for (i = 0; g && i < g->n; i++) typequeries(p, what, pos, g->bounds[i]);
        }
        p->C->ontype(p->C->ontypeud, what, pos, info);
    }
}

static tkc_Generics *generics(P *p)
{
    tkc_C *C = p->C;
    uint32_t base = C->stktop, i, n;
    tkc_Generics *g;
    if (T.t != TKC_LT)
        return NULL;
    next(p);
    do {
        uintptr_t pack = 0;
        tkc_Name *nm;
        tkc_Type *bound = NULL;
        if (T.t == TKC_NAME && T.v.s == NAME(p, EACH)) {
            next(p);
            pack = 1;
        }
        nm = expectname(p);
        if (accept(p, TKC_COLON)) {
            type(p);
            bound = p->ty;
        }
        if (TOOLS(p)) {
            tkc_push(C, nm);
            tkc_push(C, (void *)pack);
            tkc_push(C, bound);
        }
    } while (accept(p, TKC_COMMA));
    expect(p, TKC_GT);
    if (!TOOLS(p))
        return NULL;
    n = (C->stktop - base) / 3;
    g = tkc_new(C, tkc_Generics);
    g->n = n;
    g->names = (tkc_Name **)tkc_arena(C, (n ? n : 1) * sizeof(tkc_Name *));
    g->pack = (uint8_t *)tkc_arena(C, n ? n : 1);
    g->bounds = (tkc_Type **)tkc_arena(C, (n ? n : 1) * sizeof(tkc_Type *));
    for (i = 0; i < n; i++) {
        g->names[i] = (tkc_Name *)C->stk[base + 3 * i];
        g->pack[i] = (uint8_t)(uintptr_t)C->stk[base + 3 * i + 1];
        g->bounds[i] = (tkc_Type *)C->stk[base + 3 * i + 2];
    }
    C->stktop = base;
    return g;
}

/* Types up to end, into t's items. */
static void typelist(P *p, int end, tkc_Type *t)
{
    uint32_t base = p->C->stktop;
    if (T.t != end) {
        do {
            if (T.t == end)
                break;
            type(p);
            if (accept(p, TKC_ELLIPSIS) && p->ty)
                p->ty->flags |= TKC_TYF_VARIADIC;
            if (t)
                tkc_push(p->C, p->ty);
        } while (accept(p, TKC_COMMA));
    }
    if (t) {
        t->n = p->C->stktop - base;
        t->items = (tkc_Type **)tkc_collect(p->C, base);
    }
}

/* A parenthesized type list, whose items may be a function type's
   parameters: [label:] type [...] [= nil] (docs/language/grammar.md). Returns
   whether one has a label or = nil; t's names hold the labels and its access
   bytes 1 for = nil. */
static int ftparams(P *p, tkc_Type *t)
{
    tkc_C *C = p->C;
    uint32_t base = C->stktop, n, i;
    int named = 0;
    while (T.t != TKC_RPAREN) {
        tkc_Name *label = NULL;
        int opt = 0;
        if (T.t == TKC_ELLIPSIS) {
            /* ...Name: a group of labeled parameters pasted here
               (docs/language/type-annotations.md#groups-of-labeled-parameters) */
            uint32_t at = T.pos;
            next(p);
            if (T.t != TKC_NAME)
                unexpected(p, "the name of a group of labeled parameters after '...'");
            type(p);
            if (p->ty && p->ty->kind != TKC_TYNAME)
                tkc_errorcode(C, E1173, at, "'...' pastes a group of labeled parameters, not a type");
            if (p->ty)
                p->ty->flags |= TKC_TYF_SPREAD;
            named = 1;
            if (t) {
                tkc_push(C, label);
                tkc_push(C, (void *)(uintptr_t)opt);
                tkc_push(C, p->ty);
            }
            if (!accept(p, TKC_COMMA))
                break;
            continue;
        }
        if (T.t == TKC_NAME && tkc_peek(&p->lx)->t == TKC_COLON) {
            label = T.v.s;
            named = 1;
            next(p);
            next(p);
        }
        type(p);
        if (accept(p, TKC_ELLIPSIS) && p->ty)
            p->ty->flags |= TKC_TYF_VARIADIC;
        if (accept(p, TKC_ASSIGN)) {
            expect(p, TKC_NIL);
            opt = named = 1;
        }
        if (t) {
            tkc_push(C, label);
            tkc_push(C, (void *)(uintptr_t)opt);
            tkc_push(C, p->ty);
        }
        if (!accept(p, TKC_COMMA))
            break;
    }
    if (t) {
        n = (C->stktop - base) / 3;
        t->n = n;
        t->items = (tkc_Type **)tkc_arena(C, (n ? n : 1) * sizeof(tkc_Type *));
        if (named) {
            t->names = (tkc_Name **)tkc_arena(C, (n ? n : 1) * sizeof(tkc_Name *));
            t->access = (uint8_t *)tkc_arena(C, n ? n : 1);
        }
        for (i = 0; i < n; i++) {
            if (named) {
                t->names[i] = (tkc_Name *)C->stk[base + 3 * i];
                t->access[i] = (uint8_t)(uintptr_t)C->stk[base + 3 * i + 1];
            }
            t->items[i] = (tkc_Type *)C->stk[base + 3 * i + 2];
        }
        C->stktop = base;
    }
    return named;
}

static tkc_Name *basetype(P *p)
{
    tkc_C *C = p->C;
    tkc_Name *simple = NULL;
    uint32_t pos = T.pos;
    tkc_Type *t = NULL;
    switch (T.t) {
    case TKC_NAME:
        if (T.v.s == NAME(p, EACH)) {
            next(p);
            t = newty(p, TKC_TYEACH, pos);
            if (t)
                t->name = T.v.s;
            expectname(p);
            p->ty = t;
            return NULL;
        }
        if (strcmp(T.v.s->data, "typeof") == 0 && tkc_peek(&p->lx)->t == TKC_LPAREN) {
            tkc_Node *e;
            next(p);
            next(p);
            e = expr(p);
            closetok(p, TKC_RPAREN, TKC_LPAREN, pos);
            t = newty(p, TKC_TYTYPEOF, pos);
            if (t) {
                t->e = e;
                if (!C->typedefs && !C->queries) {
                    C->queries = tkc_new(C, tkc_TypeQueries);
                    C->queries->first = NULL;
                    C->queries->count = 0;
                }
            }
            p->ty = t;
            return NULL;
        } else {
            uint32_t base = C->stktop;
            t = newty(p, TKC_TYNAME, pos);
            simple = expectname(p);
            while (accept(p, TKC_DOT)) {
                if (t)
                    tkc_push(C, simple);
                simple = expectname(p);
                if (!t)
                    simple = NULL;
            }
            if (t) {
                t->npath = (uint16_t)(C->stktop - base);
                t->path = (tkc_Name **)tkc_collect(C, base);
                t->name = simple;
                if (t->npath)
                    simple = NULL;
            }
            if (T.t == TKC_LT) {
                next(p);
                typelist(p, TKC_GT, t);
                expect(p, TKC_GT);
                simple = NULL;
            }
            p->ty = t;
            return simple;
        }
    case TKC_NIL: case TKC_TRUE: case TKC_FALSE: case TKC_STRING:
        t = newty(p, T.t == TKC_NIL ? TKC_TYNIL : T.t == TKC_TRUE ? TKC_TYTRUE
                     : T.t == TKC_FALSE ? TKC_TYFALSE : TKC_TYSTRING, pos);
        if (t && T.t == TKC_STRING)
            t->name = T.v.s;
        next(p);
        p->ty = t;
        return NULL;
    case TKC_LBRACKET: {
        tkc_Name *en;
        next(p);
        t = newty(p, TKC_TYARRAY, pos);
        en = type(p);
        if (t)
            t->a = p->ty;
        if (accept(p, TKC_COLON)) {
            en = NULL;
            type(p);
            if (t) {
                t->kind = TKC_TYMAP;
                t->b = p->ty;
            }
        }
        closetok(p, TKC_RBRACKET, TKC_LBRACKET, pos);
        p->ty = t;
        p->elem_tname = en;
        return NULL;
    }
    case TKC_LBRACE: {
        /* Table shape: { [let|var|set] name: T, ... }. */
        uint32_t base = C->stktop, i;
        AttrState outerattr = attrpop(p);
        t = newty(p, TKC_TYSHAPE, pos);
        next(p);
        while (T.t != TKC_RBRACE) {
            uintptr_t acc = TKC_ACC_VAR, discard = 0;
            tkc_Attr *fhead = NULL;
            tkc_Name *fn;
            if (T.t == TKC_ATTR && C->typedefs) {
                AttrState fa;
                attributes(p);
                fa = attrpop(p);
                discard = fa.attr ? TKC_ACC_DISCARD : 0;
                fhead = fa.head;
            }
            if (T.t == TKC_LET || T.t == TKC_VAR || (T.t == TKC_NAME && T.v.s == NAME(p, SET) &&
                                                     tkc_peek(&p->lx)->t == TKC_NAME)) {
                acc = T.t == TKC_LET ? TKC_ACC_LET : T.t == TKC_VAR ? TKC_ACC_VAR : TKC_ACC_SET;
                next(p);
            }
            fn = fieldname(p);
            expect(p, TKC_COLON);
            type(p);
            if (t) {
                tkc_push(C, fn);
                tkc_push(C, (void *)(acc | discard));
                tkc_push(C, p->ty);
                tkc_push(C, fhead);
            }
            if (!accept(p, TKC_COMMA))
                break;
        }
        closetok(p, TKC_RBRACE, TKC_LBRACE, pos);
        if (t) {
            uint32_t n = (C->stktop - base) / 4;
            int hasattrs = 0;
            t->n = n;
            t->names = (tkc_Name **)tkc_arena(C, (n ? n : 1) * sizeof(tkc_Name *));
            t->access = (uint8_t *)tkc_arena(C, n ? n : 1);
            t->items = (tkc_Type **)tkc_arena(C, (n ? n : 1) * sizeof(tkc_Type *));
            for (i = 0; i < n; i++) {
                t->names[i] = (tkc_Name *)C->stk[base + 4 * i];
                t->access[i] = (uint8_t)(uintptr_t)C->stk[base + 4 * i + 1];
                t->items[i] = (tkc_Type *)C->stk[base + 4 * i + 2];
                if (C->stk[base + 4 * i + 3])
                    hasattrs = 1;
            }
            if (hasattrs) {
                t->fattrs = (tkc_Attr **)tkc_arena(C, (n ? n : 1) * sizeof(tkc_Attr *));
                for (i = 0; i < n; i++)
                    t->fattrs[i] = (tkc_Attr *)C->stk[base + 4 * i + 3];
            }
            C->stktop = base;
        }
        p->as = outerattr;
        p->ty = t;
        return NULL;
    }
    case TKC_ATTR:
    case TKC_LT: case TKC_LPAREN: {
        tkc_Generics *g = NULL;
        tkc_Attr *tyattrs = NULL;
        int named, group = p->group;
        p->group = 0;
        if (T.t == TKC_ATTR) {
            AttrState outerattr = attrpop(p), ta;
            tkc_Attr *a;
            attributes(p);
            ta = attrpop(p);
            p->as = outerattr;
            for (a = ta.head; a; a = a->next) {
                if (a->kind == TKC_AK_DISCARD || a->kind == TKC_AK_REQUIRES ||
                    a->kind == TKC_AK_ENSURES)
                    softerror(p, E1175, a->pos, "only @pure, @nothrow, @bounded, @effect and @forbid are allowed on a function type");
            }
            tyattrs = ta.head;
            if (T.t != TKC_LT && T.t != TKC_LPAREN)
                unexpected(p, "a function type after attributes");
        }
        if (T.t == TKC_LT) {
            g = generics(p);
            if (T.t != TKC_LPAREN)
                unexpected(p, "'(' after the generic parameters");
        }
        pos = T.pos;
        next(p);
        t = newty(p, TKC_TYPACK, pos);
        named = ftparams(p, t);
        closetok(p, TKC_RPAREN, TKC_LPAREN, pos);
        if (T.t == TKC_ASYNC && !NL(p)) {
            next(p);
            if (t)
                t->flags |= TKC_TYF_ASYNC;
        }
        if (T.t == TKC_NAME && T.v.s == NAME(p, THROWS) && !NL(p)) {
            next(p);
            if (t)
                t->flags |= TKC_TYF_THROWS;
            if (T.t != TKC_ARROW)
                unexpected(p, "'->' after a throwing function's parameters");
        }
        if (accept(p, TKC_ARROW)) {
            type(p);
            if (t) {
                t->kind = TKC_TYFUNC;
                t->a = p->ty;
                t->gen = g;
                t->attrs = tyattrs;
            }
        } else if (tyattrs) {
            unexpected(p, "'->' after an attributed function type's parameters");
        } else if (g) {
            unexpected(p, "'->' after a generic function's parameters");
        } else if (named && !group) {
            unexpected(p, "'->' after labeled parameters");
        } else if (named && t) {
            /* typealias Name = (label: T, ...): a group, every parameter labeled */
            uint32_t i;
            for (i = 0; i < t->n; i++)
                if (t->names[i] == NULL && !(t->items[i]->flags & TKC_TYF_SPREAD))
                    tkc_errorcode(C, E1173, t->items[i]->pos, "a group's parameters have labels");
        }
        p->ty = t;
        return NULL;
    }
    default:
        unexpected(p, "a type");
    }
    return NULL;
}

/* Returns the type's name when it is a plain name, optionally optional,
   and leaves the type in p->ty. `&` binds tighter than `|`. */
static tkc_Name *type(P *p)
{
    tkc_C *C = p->C;
    tkc_Name *simple = NULL;
    int parts = 0;
    uint32_t pos = T.pos, ubase = C->stktop, ibase = 0;
    int inter = 0;
    p->elem_tname = NULL;
    enter(p);
    for (;;) {
        tkc_Name *b = basetype(p);
        tkc_Type *t = p->ty;
        {
            int optn = 0;
            while (T.t == TKC_QUESTION && !(T.flags & TKC_TF_SP)) {
                tkc_Type *o = newty(p, TKC_TYOPT, T.pos);
                enter(p);
                optn++;
                if (o)
                    o->a = t;
                t = o;
                next(p);
            }
            while (optn-- > 0)
                leave(p);
        }
        if (parts++ == 0)
            simple = b;
        else
            simple = NULL;
        if (TOOLS(p)) {
            if (!inter)
                ibase = C->stktop;
            tkc_push(C, t);
        }
        inter = T.t == TKC_AMP;
        if (TOOLS(p) && !inter && C->stktop - ibase > 1) {
            /* Close the intersection a & b & ... into one item. */
            tkc_Type *x = newty(p, TKC_TYINTER, ((tkc_Type *)C->stk[ibase])->pos);
            x->n = C->stktop - ibase;
            x->items = (tkc_Type **)tkc_collect(C, ibase);
            tkc_push(C, x);
        }
        if (T.t != TKC_PIPE && T.t != TKC_AMP)
            break;
        next(p);
    }
    if (TOOLS(p)) {
        if (C->stktop - ubase == 1) {
            p->ty = (tkc_Type *)C->stk[ubase];
            C->stktop = ubase;
        } else {
            tkc_Type *u = newty(p, TKC_TYUNION, pos);
            u->n = C->stktop - ubase;
            u->items = (tkc_Type **)tkc_collect(C, ubase);
            p->ty = u;
        }
    } else {
        p->ty = NULL;
    }
    leave(p);
    return simple;
}

/* The type of `is T` and `catch ... as T`: a name or a dotted path. */
static tkc_Node *typeref(P *p)
{
    tkc_EType *t = NEW(p, tkc_EType, TKC_ETYPE, T.pos);
    tkc_Node *e;
    if (T.t != TKC_NAME)
        unexpected(p, "a type name");
    e = name(p, T.v.s, T.pos);
    next(p);
    {
        int dots = 0;
        while (T.t == TKC_DOT) {
            tkc_EField *f = NEW(p, tkc_EField, TKC_EFIELD, T.pos);
            enter(p);
            dots++;
            next(p);
            f->obj = e;
            f->name = expectname(p);
            e = &f->h;
        }
        while (dots-- > 0)
            leave(p);
    }
    t->path = e;
    return &t->h;
}

/* ---- Functions. ---- */

static TKC_NOINLINE tkc_Func *newfunc(P *p, uint32_t pos, int flags)
{
    tkc_Func *f = tkc_new(p->C, tkc_Func);
    memset(f, 0, sizeof *f);
    f->pos = pos;
    f->flags = (uint16_t)flags;
    return f;
}

static TKC_NOINLINE void addparam(P *p, tkc_Name *nm, uint32_t pos)
{
    tkc_Param *pa = tkc_new(p->C, tkc_Param);
    memset(pa, 0, sizeof *pa);
    pa->b.name = nm;
    pa->b.pos = pos;
    tkc_push(p->C, pa);
}

static TKC_NOINLINE void setparams(P *p, tkc_Func *f, uint32_t base)
{
    uint32_t n = p->C->stktop - base, i;
    /* The stack is NULL until something is pushed. */
    tkc_Param **v = n ? (tkc_Param **)(void *)(p->C->stk + base) : NULL;
    if (n > 255)
        tkc_errorcode(p->C, E1069, f->pos, "too many parameters");
    f->nparams = (uint16_t)n;
    f->params = (tkc_Param *)tkc_arena(p->C, n * sizeof(tkc_Param));
    for (i = 0; i < n; i++)
        f->params[i] = *v[i];
    p->C->stktop = base;
}

/* ( params ): pushes tkc_Param pointers. Sets the vararg, pack and method
   flags. */
static TKC_NOINLINE void params(P *p, tkc_Func *f, uint32_t base)
{
    uint32_t open = T.pos;
    expect(p, TKC_LPAREN);
    while (T.t != TKC_RPAREN) {
        tkc_Param *pa;
        uint32_t pos = T.pos;
        if (f->flags & (TKC_FF_VARARG | TKC_FF_PACK))
            tkc_errorcode(p->C, E1070, pos, "a variadic parameter must be the last one");
        if (T.t == TKC_ELLIPSIS) {
            next(p);
            f->flags |= TKC_FF_VARARG;
        } else if (T.t == TKC_SELF) {
            if (p->C->stktop != base)
                tkc_errorcode(p->C, E1071, pos, "self must be the first parameter");
            next(p);
            addparam(p, NAME(p, SELF), pos);
            f->flags |= TKC_FF_METHOD;
        } else {
            tkc_Name *label = expectname(p), *nm = label;
            /* A lone `_` is a parameter that binds nothing (docs/language/functions.md). */
            if (T.t == TKC_NAME) {
                nm = T.v.s;
                pos = T.pos;
                next(p);
            }
            addparam(p, nm, pos);
            pa = (tkc_Param *)p->C->stk[p->C->stktop - 1];
            pa->label = label == NAME(p, UNDERSCORE) ? NULL : label;
            if (accept(p, TKC_COLON)) {
                pa->b.tname = type(p);
                pa->b.elem_tname = p->elem_tname;
                pa->b.ty = p->ty;
                report(p, TKC_ANN_BIND, pa->b.pos, p->ty);
                if (accept(p, TKC_ELLIPSIS)) {
                    pa->flags |= TKC_PF_VARIADIC;
                    f->flags |= TKC_FF_PACK;
                }
            }
            if (accept(p, TKC_ASSIGN))
                pa->def = expr(p);
        }
        if (!accept(p, TKC_COMMA))
            break;
    }
    closetok(p, TKC_RPAREN, TKC_LPAREN, open);
    if (!(f->flags & TKC_FF_CLOSURE)) {
        /* A call without labels passes its arguments in order, so nothing
           without a label follows a labeled default
           (docs/language/functions.md#argument-labels). */
        const tkc_Param *d = NULL;
        uint32_t i;
        for (i = base; i < p->C->stktop; i++) {
            const tkc_Param *pa = (const tkc_Param *)p->C->stk[i];
            if (d && !pa->label)
                tkc_errorcode(p->C, E1169, pa->b.pos, "parameter '%s' has no label but follows '%s:', which has a default value",
                              pa->b.name->data, d->label->data);
            if (!d && pa->label && pa->def)
                d = pa;
        }
        if (d && (f->flags & TKC_FF_VARARG))
            tkc_errorcode(p->C, E1169, T.pos, "parameter '...' has no label but follows '%s:', which has a default value",
                          d->label->data);
    }
}

/* [async] [throws] [-> type] after the parameters. */
static TKC_NOINLINE void signature(P *p, tkc_Func *f)
{
    if (accept(p, TKC_ASYNC))
        f->flags |= TKC_FF_ASYNC;
    if (T.t == TKC_NAME && T.v.s == NAME(p, THROWS)) {
        f->flags |= TKC_FF_THROWS;
        next(p);
    }
    if (accept(p, TKC_ARROW)) {
        f->rtype = type(p);
        f->rty = p->ty;
        report(p, TKC_ANN_RET, f->pos, p->ty);
    }
}

/* The statements of a body up to `}`. A function body made of one
   expression returns it (docs/language/functions.md). */
static tkc_Node *body(P *p, tkc_Func *f, uint32_t open)
{
    tkc_C *C = p->C;
    uint32_t base = C->stktop, i, n;
    int saved = p->notrail, sw = p->inswitch;
    tkc_EList *b;
    p->notrail = 0;
    p->inswitch = 0;
    enter(p);
    while (T.t != TKC_RBRACE && T.t != TKC_EOF) {
        if (accept(p, TKC_SEMI))
            continue;
        statement_r(p);
    }
    leave(p);
    if (C->onerror && T.t == TKC_EOF)
        softerror(p, E1072, T.pos, "expected '}' to close the block");
    else
        closetok(p, TKC_RBRACE, TKC_LBRACE, open);
    p->notrail = saved;
    p->inswitch = sw;
    b = (tkc_EList *)(void *)list(p, TKC_SBLOCK, open, base);
    n = b->n;
    for (i = 0; i < n; i++) {
        tkc_Node *s = b->items[i];
        if (s->kind == TKC_SEXPR && (s->op || f)) {
            if (f && n == 1 && !(f->flags & (TKC_FF_INIT | TKC_FF_DEINIT))) {
                tkc_EList *r = NEW(p, tkc_EList, TKC_SRETURN, s->pos);
                r->n = 1;
                r->items = (tkc_Node **)tkc_arena(C, sizeof(tkc_Node *));
                r->items[0] = ((tkc_SExpr *)(void *)s)->e;
                b->items[0] = &r->h;
                f->flags |= TKC_FF_EXPRBODY;
            } else if (s->op) {
                softerror(p, E1073, s->pos, "expression is not a statement");
            }
        }
    }
    return &b->h;
}

static tkc_Node *funcblock(P *p, tkc_Func *f)
{
    uint32_t open = T.pos;
    expect(p, TKC_LBRACE);
    return body(p, f, open);
}

/* params, signature and body of a declared function. */
static void funcrest(P *p, tkc_Func *f, uint32_t base)
{
    params(p, f, base);
    setparams(p, f, base);
    signature(p, f);
    f->body = funcblock(p, f);
}

/* Inside { }: does a closure parameter list start here? Looks ahead over
   `a, b in` or `( ... ) [async|throws|->] ... in`, then restores the
   lexer. */
static TKC_NOINLINE int closureparams(P *p)
{
    tkc_LexState st;
    int yes = 0;
    if (T.t != TKC_NAME && T.t != TKC_LPAREN)
        return 0;
    tkc_lexsave(&p->lx, &st);
    if (T.t == TKC_NAME) {
        next(p);
        while (T.t == TKC_COMMA) {
            next(p);
            if (T.t != TKC_NAME)
                break;
            next(p);
        }
        yes = T.t == TKC_IN;
    } else {
        int depth = 0;
        do {
            if (T.t == TKC_LPAREN)
                depth++;
            else if (T.t == TKC_RPAREN)
                depth--;
            else if (T.t == TKC_EOF || T.t == TKC_LBRACE || T.t == TKC_RBRACE)
                break;
            next(p);
        } while (depth > 0);
        yes = depth == 0 && (T.t == TKC_IN || T.t == TKC_ASYNC || T.t == TKC_ARROW ||
                             (T.t == TKC_NAME && T.v.s == NAME(p, THROWS)));
    }
    tkc_lexrestore(&p->lx, &st);
    return yes;
}

static tkc_Node *closure(P *p)
{
    tkc_C *C = p->C;
    uint32_t open = T.pos, base = C->stktop;
    tkc_Func *f = newfunc(p, open, TKC_FF_CLOSURE);
    tkc_EFunc *e = NEW(p, tkc_EFunc, TKC_EFUNC, open);
    next(p);
    if (closureparams(p)) {
        if (T.t == TKC_NAME) {
            do {
                uint32_t pos = T.pos;
                addparam(p, expectname(p), pos);
            } while (accept(p, TKC_COMMA));
        } else {
            params(p, f, base);
            signature(p, f);
        }
        expect(p, TKC_IN);
    }
    setparams(p, f, base);
    f->body = body(p, f, open);
    e->f = f;
    return &e->h;
}

/* ---- Expressions. ---- */

static int isliteral(const tkc_Node *e)
{
    return e->kind == TKC_ENUMBER || e->kind == TKC_EINTEGER || e->kind == TKC_ESTRING ||
           e->kind == TKC_ETRUE || e->kind == TKC_EFALSE;
}

/* [ ... ]: an array, or a table when the first entry has a key. */
static tkc_Node *brackets(P *p)
{
    tkc_C *C = p->C;
    uint32_t open = T.pos, base = C->stktop;
    int saved = p->notrail, istable = 0, n = 0;
    tkc_Node *res;
    p->notrail = 0;
    next(p);
    if (T.t == TKC_COLON) {
        tkc_ETable *t = NEW(p, tkc_ETable, TKC_ETABLE, open);
        next(p);
        closetok(p, TKC_RBRACKET, TKC_LBRACKET, open);
        p->notrail = saved;
        return &t->h;
    }
    while (T.t != TKC_RBRACKET) {
        tkc_Node *k = NULL, *v;
        if (T.t == TKC_NAME && tkc_peek(&p->lx)->t == TKC_COLON) {
            /* [x: 1] is the field "x" (docs/language/values.md). */
            k = string(p, T.v.s, T.pos);
            k->flags |= TKC_NF_FIELDKEY;
            next(p);
            next(p);
            v = expr(p);
        } else {
            v = expr(p);
            if (T.t == TKC_COLON) {
                if (v->kind == TKC_EPAREN && !(v->flags & TKC_NF_CAST))
                    k = ((tkc_EUnary *)(void *)v)->e;
                else if (isliteral(v))
                    k = v;
                else
                    tkc_errorcode(C, E1074, v->pos, "a table key must be a name, a literal or a parenthesized expression");
                next(p);
                v = expr(p);
            }
        }
        if (n++ == 0)
            istable = k != NULL;
        else if (istable != (k != NULL))
            tkc_errorcode(C, E1075, v->pos, istable ? "expected 'key: value' in a table literal"
                                         : "expected a value in an array literal");
        if (istable)
            tkc_push(C, k);
        tkc_push(C, v);
        if (!accept(p, TKC_COMMA))
            break;
    }
    closetok(p, TKC_RBRACKET, TKC_LBRACKET, open);
    p->notrail = saved;
    if (istable) {
        tkc_ETable *t = NEW(p, tkc_ETable, TKC_ETABLE, open);
        uint32_t i, m = (C->stktop - base) / 2;
        t->n = m;
        t->keys = (tkc_Node **)tkc_arena(C, m * sizeof(tkc_Node *));
        t->vals = (tkc_Node **)tkc_arena(C, m * sizeof(tkc_Node *));
        for (i = 0; i < m; i++) {
            t->keys[i] = (tkc_Node *)C->stk[base + 2 * i];
            t->vals[i] = (tkc_Node *)C->stk[base + 2 * i + 1];
        }
        C->stktop = base;
        res = &t->h;
    } else {
        res = list(p, TKC_EARRAY, open, base);
    }
    return res;
}

static tkc_Node *interp(P *p)
{
    tkc_C *C = p->C;
    uint32_t pos = T.pos, base = C->stktop;
    int saved = p->notrail;
    p->notrail = 0;
    tkc_push(C, string(p, T.v.s, T.pos));
    next(p);
    for (;;) {
        tkc_push(C, expr(p));
        if (T.t != TKC_IMID && T.t != TKC_IEND)
            unexpected(p, "')' to end the interpolation");
        tkc_push(C, string(p, T.v.s, T.pos));
        if (T.t == TKC_IEND)
            break;
        next(p);
    }
    next(p);
    p->notrail = saved;
    return list(p, TKC_EINTERP, pos, base);
}

static tkc_Node *primary(P *p)
{
    tkc_C *C = p->C;
    uint32_t pos = T.pos;
    switch (T.t) {
    case TKC_NUMBER: {
        tkc_ENumber *e = NEW(p, tkc_ENumber, TKC_ENUMBER, pos);
        e->n = T.v.n;
        next(p);
        return &e->h;
    }
    case TKC_INTEGER: {
        tkc_EInteger *e = NEW(p, tkc_EInteger, TKC_EINTEGER, pos);
        e->i = T.v.i;
        next(p);
        return &e->h;
    }
    case TKC_STRING: {
        tkc_Node *e = string(p, T.v.s, pos);
        next(p);
        return e;
    }
    case TKC_ISTART:
        return interp(p);
    case TKC_NIL: return leaf(p, TKC_ENIL);
    case TKC_TRUE: return leaf(p, TKC_ETRUE);
    case TKC_FALSE: return leaf(p, TKC_EFALSE);
    case TKC_ELLIPSIS: return leaf(p, TKC_EVARARG);
    case TKC_NAME: case TKC_SELF: {
        tkc_Node *e = name(p, T.v.s, pos);
        next(p);
        return e;
    }
    case TKC_DOLLAR: {
        char buf[24]; /* "$65535" fits in 8; 24 so GCC sees room for a long compare */
        tkc_Node *e;
        snprintf(buf, sizeof buf, "$%d", (int)T.v.i);
        e = name(p, tkc_intern(C, buf, strlen(buf)), pos);
        next(p);
        return e;
    }
    case TKC_SUPER: {
        tkc_EField *e = NEW(p, tkc_EField, TKC_ESUPER, pos);
        next(p);
        if (T.t != TKC_DOT)
            unexpected(p, "'.' after super");
        next(p);
        e->name = fieldname(p);
        return &e->h;
    }
    case TKC_DOT: {
        /* Implicit member: .north, .circle(radius: 2), .zero. */
        tkc_EField *e = NEW(p, tkc_EField, TKC_EMEMBER, pos);
        next(p);
        e->name = fieldname(p);
        return &e->h;
    }
    case TKC_LPAREN: {
        int saved = p->notrail;
        tkc_Node *e;
        p->notrail = 0;
        next(p);
        e = expr(p);
        if (T.t == TKC_COMMA) {
            /* (a, b): multiple values, after return and await only. */
            uint32_t base = C->stktop;
            tkc_push(C, e);
            while (accept(p, TKC_COMMA))
                tkc_push(C, expr(p));
            closetok(p, TKC_RPAREN, TKC_LPAREN, pos);
            p->notrail = saved;
            return list(p, TKC_ETUPLE, pos, base);
        }
        closetok(p, TKC_RPAREN, TKC_LPAREN, pos);
        p->notrail = saved;
        {
            tkc_EUnary *u = NEW(p, tkc_EUnary, TKC_EPAREN, pos);
            u->e = e;
            return &u->h;
        }
    }
    case TKC_LBRACKET:
        return brackets(p);
    case TKC_LBRACE:
        return closure(p);
    default:
        unexpected(p, "an expression");
    }
}

/* Arguments, then an optional trailing closure (docs/language/functions.md). */
static tkc_Node *call(P *p, tkc_Node *fn)
{
    tkc_C *C = p->C;
    tkc_ECall *c = NEW(p, tkc_ECall, TKC_ECALL, T.pos);
    uint32_t base = C->stktop, i, n;
    int labels = 0, saved = p->notrail;
    c->fn = fn;
    if (T.t == TKC_LPAREN) {
        uint32_t open = T.pos;
        p->notrail = 0;
        next(p);
        while (T.t != TKC_RPAREN) {
            tkc_Name *label = NULL;
            if (T.t == TKC_NAME && tkc_peek(&p->lx)->t == TKC_COLON) {
                label = T.v.s;
                labels = 1;
                next(p);
                next(p);
            }
            tkc_push(C, label);
            tkc_push(C, expr(p));
            if (!accept(p, TKC_COMMA))
                break;
        }
        closetok(p, TKC_RPAREN, TKC_LPAREN, open);
        p->notrail = saved;
    }
    if (T.t == TKC_LBRACE && !NL(p) && !p->notrail) {
        tkc_push(C, NULL);
        tkc_push(C, closure(p));
        c->h.flags |= TKC_NF_TRAIL;
    }
    n = (C->stktop - base) / 2;
    if (n > 255)
        tkc_errorcode(C, E1076, c->h.pos, "too many arguments");
    c->n = n;
    c->args = (tkc_Node **)tkc_arena(C, n * sizeof(tkc_Node *));
    if (labels)
        c->labels = (tkc_Name **)tkc_arena(C, n * sizeof(tkc_Name *));
    for (i = 0; i < n; i++) {
        if (labels)
            c->labels[i] = (tkc_Name *)C->stk[base + 2 * i];
        c->args[i] = (tkc_Node *)C->stk[base + 2 * i + 1];
    }
    C->stktop = base;
    return &c->h;
}

/* Postfix nodes take the position where their whole expression starts. */
/* Each link after the first deepens the tree by one, as subexpr's
   operators do, so a long chain of calls or fields counts as nesting. */
static tkc_Node *postfix(P *p)
{
    tkc_Node *e = primary(p);
    uint32_t pos = e->pos;
    int links = 0;
    for (;;) {
        switch (T.t) {
        case TKC_DOT: case TKC_QDOT: {
            tkc_EField *f = NEW(p, tkc_EField, TKC_EFIELD, pos);
            if (T.t == TKC_QDOT)
                f->h.flags |= TKC_NF_OPT | TKC_NF_QDOT;
            next(p);
            f->obj = e;
            report(p, TKC_ANN_FIELD, T.pos, f);
            f->name = fieldname(p);
            e = &f->h;
            break;
        }
        case TKC_LBRACKET: {
            tkc_EIndex *x;
            int saved = p->notrail;
            if (NL(p))
                goto done;
            x = NEW(p, tkc_EIndex, TKC_EINDEX, pos);
            p->notrail = 0;
            next(p);
            x->obj = e;
            x->key = expr(p);
            closetok(p, TKC_RBRACKET, TKC_LBRACKET, pos);
            p->notrail = saved;
            e = &x->h;
            break;
        }
        case TKC_LPAREN:
            if (NL(p))
                goto done;
            e = call(p, e);
            e->pos = pos;
            break;
        case TKC_LBRACE:
            if (NL(p) || p->notrail)
                goto done;
            e = call(p, e);
            e->pos = pos;
            break;
        case TKC_NOT: {
            tkc_EUnary *u;
            if (NL(p))
                goto done;
            u = NEW(p, tkc_EUnary, TKC_EUNARY, pos);
            u->h.op = TKC_UFORCE;
            u->e = e;
            next(p);
            e = &u->h;
            break;
        }
        case TKC_AS: {
            tkc_EUnary *u = NEW(p, tkc_EUnary, TKC_EPAREN, pos);
            u->h.flags |= TKC_NF_CAST;
            next(p);
            type(p);
            report(p, TKC_ANN_CAST, u->h.pos, p->ty);
            u->e = e;
            e = &u->h;
            break;
        }
        default:
            goto done;
        }
        if (links++)
            enter(p);
        /* A call or field after ?. stays in the optional chain. */
        if (e->kind == TKC_ECALL || e->kind == TKC_EFIELD || e->kind == TKC_EINDEX) {
            tkc_Node *inner = e->kind == TKC_ECALL ? ((tkc_ECall *)(void *)e)->fn
                              : e->kind == TKC_EFIELD ? ((tkc_EField *)(void *)e)->obj
                                                      : ((tkc_EIndex *)(void *)e)->obj;
            if (inner && (inner->flags & TKC_NF_OPT))
                e->flags |= TKC_NF_OPT;
        }
    }
done:
    p->depth -= links ? links - 1 : 0;
    return e;
}

/* Binary operator priorities (docs/language/lexical.md): left and right. Prefix
   operators sit between multiplication and exponent, so -x^2
   is -(x^2). */
#define PRI_UNARY 10

static const struct { uint8_t op, left, right; } binops[TKC_NTOKENS] = {
    [TKC_OR] = {TKC_BOR, 1, 1},
    [TKC_AND] = {TKC_BAND, 2, 2},
    [TKC_EQ] = {TKC_BEQ, 3, 3}, [TKC_NE] = {TKC_BNE, 3, 3},
    [TKC_LT] = {TKC_BLT, 3, 3}, [TKC_LE] = {TKC_BLE, 3, 3},
    [TKC_GT] = {TKC_BGT, 3, 3}, [TKC_GE] = {TKC_BGE, 3, 3},
    [TKC_IS] = {TKC_BNONE, 3, 3},
    [TKC_COALESCE] = {TKC_BCOALESCE, 5, 4},
    [TKC_CONCAT] = {TKC_BCONCAT, 7, 6},
    [TKC_PLUS] = {TKC_BADD, 8, 8}, [TKC_MINUS] = {TKC_BSUB, 8, 8},
    [TKC_STAR] = {TKC_BMUL, 9, 9}, [TKC_SLASH] = {TKC_BDIV, 9, 9},
    [TKC_IDIV] = {TKC_BIDIV, 9, 9}, [TKC_PERCENT] = {TKC_BMOD, 9, 9},
    [TKC_CARET] = {TKC_BPOW, 12, 11},
};

static tkc_Node *subexpr(P *p, int limit);

static tkc_Node *unary(P *p)
{
    tkc_EUnary *u;
    uint32_t pos = T.pos;
    int op;
    switch (T.t) {
    case TKC_MINUS: op = TKC_UNEG; break;
    case TKC_NOT: op = TKC_UNOT; break;
    case TKC_HASH: op = TKC_ULEN; break;
    case TKC_AWAIT: op = TKC_UAWAIT; break;
    case TKC_TRY: op = TKC_UTRY; break;
    default: return postfix(p);
    }
    next(p);
    if (op == TKC_UTRY && T.t == TKC_QUESTION && !(T.flags & TKC_TF_SP)) {
        op = TKC_UTRYQ;
        next(p);
    }
    if (op == TKC_UNEG && T.t == TKC_INTEGER) {
        /* A minus right before an integer literal makes a negative
           literal; integers have no unary minus otherwise. */
        tkc_Node *e = subexpr(p, PRI_UNARY);
        if (e->kind == TKC_EINTEGER) {
            tkc_EInteger *n = (tkc_EInteger *)(void *)e;
            n->i = (int64_t)(0 - (uint64_t)n->i);
            n->h.pos = pos;
            return e;
        }
        u = NEW(p, tkc_EUnary, TKC_EUNARY, pos);
        u->h.op = (uint8_t)op;
        u->e = e;
        return &u->h;
    }
    u = NEW(p, tkc_EUnary, TKC_EUNARY, pos);
    u->h.op = (uint8_t)op;
    /* try, try? and await cover the whole binary expression to their
       right, as in Swift. */
    u->e = subexpr(p, op == TKC_UTRY || op == TKC_UTRYQ || op == TKC_UAWAIT ? 0 : PRI_UNARY);
    return &u->h;
}

/* Each operator folded into a chain after the first deepens the tree by
   one, and every later pass walks it recursively, so it counts as
   nesting. */
static tkc_Node *subexpr(P *p, int limit)
{
    tkc_Node *e;
    int cmp = 0, links = 0;
    enter(p);
    e = unary(p);
    for (;;) {
        int t = T.t, left = binops[t].left;
        uint32_t pos = T.pos;
        if (left == 0 || left <= limit)
            break;
        /* A binary operator at the start of a line continues the
           expression, except - (docs/language/lexical.md). */
        if (t == TKC_MINUS && NL(p))
            break;
        if (left == 3) {
            if (cmp)
                tkc_errorcode(p->C, E1077, pos, "comparison operators cannot be chained; use parentheses");
            cmp = 1;
        }
        next(p);
        if (links++)
            enter(p);
        if (t == TKC_IS) {
            tkc_EIs *is = NEW(p, tkc_EIs, TKC_EIS, pos);
            is->e = e;
            is->type = typeref(p);
            e = &is->h;
        } else {
            tkc_EBinary *b = NEW(p, tkc_EBinary, TKC_EBINARY, pos);
            b->h.op = binops[t].op;
            b->l = e;
            b->r = subexpr(p, binops[t].right);
            e = &b->h;
        }
    }
    p->depth -= links ? links - 1 : 0;
    leave(p);
    return e;
}

static tkc_Node *expr(P *p)
{
    tkc_Node *c = subexpr(p, 0);
    if (T.t == TKC_QUESTION) {
        tkc_ETernary *t = NEW(p, tkc_ETernary, TKC_ETERNARY, T.pos);
        int saved = p->notrail;
        enter(p);
        next(p);
        t->c = c;
        p->notrail = 0;
        t->a = expr(p);
        p->notrail = saved;
        expect(p, TKC_COLON);
        t->b = expr(p);
        leave(p);
        return &t->h;
    }
    return c;
}

static tkc_Node **exprlist(P *p, uint32_t *n)
{
    tkc_C *C = p->C;
    uint32_t base = C->stktop;
    do
        tkc_push(C, expr(p));
    while (accept(p, TKC_COMMA));
    *n = C->stktop - base;
    return (tkc_Node **)tkc_collect(C, base);
}

/* ---- Statements. ---- */

static void push(P *p, void *s)
{
    tkc_push(p->C, s);
}

static tkc_Node *block(P *p)
{
    uint32_t open = T.pos;
    expect(p, TKC_LBRACE);
    return body(p, NULL, open);
}

static void bindname(P *p, tkc_Bind *b)
{
    b->pos = T.pos;
    /* A definition file's exports are fields: a keyword may name one
       (docs/toolchain/check.md#definition-files). */
    b->name = p->C->typedefs ? fieldname(p) : expectname(p);
}

/* let/var bindings (docs/language/variables.md). `var a = 1, b = 2` makes two
   statements; a tuple target takes a list of values. */
static void binding(P *p, int flags, int asynclet)
{
    tkc_C *C = p->C;
    int let = T.t == TKC_LET;
    next(p);
    do {
        tkc_SLocal *s = NEW(p, tkc_SLocal, TKC_SLOCAL, T.pos);
        s->h.flags = (uint8_t)flags;
        s->h.op = (uint8_t)((let ? TKC_BIND_LET : 0) | (asynclet ? TKC_BIND_ASYNC : 0));
        if (T.t == TKC_LPAREN) {
            uint32_t open = T.pos, base = C->stktop, i;
            next(p);
            do {
                tkc_Bind *b = tkc_new(C, tkc_Bind);
                memset(b, 0, sizeof *b);
                bindname(p, b);
                tkc_push(C, b);
            } while (accept(p, TKC_COMMA));
            closetok(p, TKC_RPAREN, TKC_LPAREN, open);
            s->nt = C->stktop - base;
            s->targets = (tkc_Bind *)tkc_arena(C, s->nt * sizeof(tkc_Bind));
            for (i = 0; i < s->nt; i++)
                s->targets[i] = *(tkc_Bind *)C->stk[base + i];
            C->stktop = base;
            s->h.op |= TKC_BIND_TUPLE;
        } else {
            s->nt = 1;
            s->targets = tkc_new(C, tkc_Bind);
            memset(s->targets, 0, sizeof(tkc_Bind));
            bindname(p, s->targets);
        }
        if (accept(p, TKC_COLON)) {
            tkc_Name *tn = type(p);
            if (s->nt == 1) {
                s->targets[0].tname = tn;
                s->targets[0].elem_tname = p->elem_tname;
                s->targets[0].ty = p->ty;
                report(p, TKC_ANN_BIND, s->targets[0].pos, p->ty);
                if (p->as.pos && C->typedefs && let) {
                    /* A definition file's function signature (docs/language/functions.md). */
                    AttrState as = attrpop(p);
                    if (as.attr)
                        report(p, TKC_ANN_DISCARD, s->targets[0].pos, s);
                    if (as.head)
                        report(p, TKC_ANN_ATTR, s->targets[0].pos, as.head);
                }
            } else {
                uint32_t i;
                if (p->ty && p->ty->kind == TKC_TYPACK && p->ty->n == s->nt)
                    for (i = 0; i < s->nt; i++)
                        s->targets[i].ty = p->ty->items[i];
                report(p, TKC_ANN_TUPLE, s->h.pos, p->ty);
            }
        }
        if (accept(p, TKC_ASSIGN)) {
            if (s->h.op & TKC_BIND_TUPLE) {
                s->vals = exprlist(p, &s->nv);
            } else {
                s->nv = 1;
                s->vals = (tkc_Node **)tkc_arena(C, sizeof(tkc_Node *));
                s->vals[0] = expr(p);
            }
        } else if (asynclet) {
            unexpected(p, "'=' after async let");
        }
        push(p, s);
    } while (accept(p, TKC_COMMA));
}

static tkc_Cond *conds(P *p, uint32_t *n)
{
    tkc_C *C = p->C;
    uint32_t base = C->stktop, i, m;
    int saved = p->notrail;
    tkc_Cond *c;
    p->notrail = 1;
    do {
        tkc_Cond *x = tkc_new(C, tkc_Cond);
        x->bind = NULL;
        if (T.t == TKC_LET) {
            x->bind = tkc_new(C, tkc_Bind);
            memset(x->bind, 0, sizeof(tkc_Bind));
            next(p);
            bindname(p, x->bind);
            if (accept(p, TKC_COLON)) {
                x->bind->tname = type(p);
                x->bind->ty = p->ty;
                report(p, TKC_ANN_BIND, x->bind->pos, p->ty);
            }
            expect(p, TKC_ASSIGN);
        }
        x->e = expr(p);
        tkc_push(C, x);
    } while (accept(p, TKC_COMMA));
    p->notrail = saved;
    m = C->stktop - base;
    c = (tkc_Cond *)tkc_arena(C, m * sizeof(tkc_Cond));
    for (i = 0; i < m; i++)
        c[i] = *(tkc_Cond *)C->stk[base + i];
    C->stktop = base;
    *n = m;
    return c;
}

static tkc_Node *ifstmt(P *p)
{
    tkc_SIf *s = NEW(p, tkc_SIf, TKC_SIF, T.pos);
    next(p);
    s->conds = conds(p, &s->n);
    s->body = block(p);
    if (accept(p, TKC_ELSE)) {
        if (T.t == TKC_IF) {
            enter(p);
            s->orelse = ifstmt(p);
            leave(p);
        } else {
            s->orelse = block(p);
        }
    }
    return &s->h;
}

static int labelis(const tkc_ECall *c, uint32_t i, tkc_Name *n)
{
    return c->labels && c->labels[i] == n;
}

static tkc_Node *forstmt(P *p)
{
    tkc_C *C = p->C;
    tkc_SFor *s = NEW(p, tkc_SFor, TKC_SFOR, T.pos);
    int saved = p->notrail;
    next(p);
    if (T.t == TKC_LPAREN) {
        uint32_t open = T.pos;
        next(p);
        bindname(p, &s->vars[0]);
        expect(p, TKC_COMMA);
        bindname(p, &s->vars[1]);
        closetok(p, TKC_RPAREN, TKC_LPAREN, open);
        s->nvars = 2;
    } else {
        bindname(p, &s->vars[0]);
        s->nvars = 1;
    }
    for (int i = 0; i < 2; i++)
        if (s->vars[i].name == NAME(p, UNDERSCORE))
            s->vars[i].name = NULL;
    expect(p, TKC_IN);
    p->notrail = 1;
    s->a = expr(p);
    if (T.t == TKC_ELLIPSIS || T.t == TKC_RANGE) {
        if (T.t == TKC_RANGE)
            s->h.flags |= TKC_NF_EXCL;
        next(p);
        s->b = expr(p);
        s->h.op = TKC_FNUM;
        if (s->nvars != 1)
            tkc_errorcode(C, E1078, s->h.pos, "a range loop has one variable");
    } else {
        tkc_ECall *c = (tkc_ECall *)(void *)s->a;
        s->h.op = s->nvars == 1 ? TKC_FARRAY : TKC_FGEN;
        if (s->a->kind == TKC_ECALL && c->fn->kind == TKC_ENAME && !(c->h.flags & TKC_NF_TRAIL) &&
            ((tkc_EName *)(void *)c->fn)->name == NAME(p, STRIDE) && c->n == 3 &&
            labelis(c, 0, NAME(p, FROM)) && (labelis(c, 1, NAME(p, TO)) || labelis(c, 1, NAME(p, THROUGH))) &&
            labelis(c, 2, NAME(p, BY))) {
            /* The resolver turns it into a numeric loop when stride is not
               shadowed (docs/language/control-flow.md). */
            s->h.flags |= TKC_NF_STRIDE;
            if (labelis(c, 1, NAME(p, TO)))
                s->h.flags |= TKC_NF_EXCL;
        } else if (s->a->kind == TKC_ECALL && c->n == 0 && c->fn->kind == TKC_EFIELD &&
                   !(c->h.flags & TKC_NF_OPT) &&
                   ((tkc_EField *)(void *)c->fn)->name == NAME(p, ENUMERATED)) {
            s->h.op = TKC_FENUM;
            s->a = ((tkc_EField *)(void *)c->fn)->obj;
            if (s->nvars != 2)
                tkc_errorcode(C, E1079, s->h.pos, "a loop over enumerated() has two variables");
        }
    }
    p->notrail = saved;
    s->body = block(p);
    return &s->h;
}

static void patbinds(P *p, tkc_Pat *pt)
{
    tkc_C *C = p->C;
    uint32_t open = T.pos, base = C->stktop, i;
    next(p);
    while (T.t != TKC_RPAREN) {
        tkc_PatBind *b = tkc_new(C, tkc_PatBind);
        memset(b, 0, sizeof *b);
        if (T.t == TKC_NAME && tkc_peek(&p->lx)->t == TKC_COLON) {
            next(p); /* label */
            next(p);
        }
        if (accept(p, TKC_LET)) {
            b->kind = TKC_PBLET;
            bindname(p, &b->b);
        } else if (T.t == TKC_NAME && T.v.s == NAME(p, UNDERSCORE)) {
            b->kind = TKC_PBWILD;
            next(p);
        } else {
            b->kind = TKC_PBEXPR;
            b->e = expr(p);
        }
        tkc_push(C, b);
        if (!accept(p, TKC_COMMA))
            break;
    }
    closetok(p, TKC_RPAREN, TKC_LPAREN, open);
    pt->nbind = C->stktop - base;
    pt->binds = (tkc_PatBind *)tkc_arena(C, (pt->nbind ? pt->nbind : 1) * sizeof(tkc_PatBind));
    for (i = 0; i < pt->nbind; i++)
        pt->binds[i] = *(tkc_PatBind *)C->stk[base + i];
    C->stktop = base;
}

static void pattern(P *p, tkc_Pat *pt)
{
    memset(pt, 0, sizeof *pt);
    pt->pos = T.pos;
    if (accept(p, TKC_LET)) {
        pt->kind = TKC_PLET;
        bindname(p, &pt->bind);
    } else if (accept(p, TKC_IS)) {
        pt->kind = TKC_PIS;
        pt->a = typeref(p);
    } else if (accept(p, TKC_DOT)) {
        pt->kind = TKC_PCASE;
        pt->name = fieldname(p);
        if (T.t == TKC_LPAREN && !NL(p))
            patbinds(p, pt);
    } else {
        pt->a = expr(p);
        pt->kind = TKC_PEXPR;
        if (T.t == TKC_ELLIPSIS || T.t == TKC_RANGE) {
            if (T.t == TKC_RANGE)
                pt->flags |= TKC_NF_EXCL;
            next(p);
            pt->b = expr(p);
            pt->kind = TKC_PRANGE;
        }
    }
}

/* Statements of a case, up to the next case, default or `}`. */
static tkc_Node *casebody(P *p, uint32_t pos)
{
    tkc_C *C = p->C;
    uint32_t base = C->stktop;
    int sw = p->inswitch;
    p->inswitch = 1;
    while (T.t != TKC_CASE && T.t != TKC_DEFAULT && T.t != TKC_RBRACE && T.t != TKC_EOF) {
        if (accept(p, TKC_SEMI))
            continue;
        statement_r(p);
    }
    p->inswitch = sw;
    if (C->stktop == base)
        tkc_errorcode(C, E1080, pos, "a case must contain at least one statement");
    {
        tkc_Node *b = list(p, TKC_SBLOCK, pos, base);
        uint32_t i;
        tkc_EList *l = (tkc_EList *)(void *)b;
        for (i = 0; i < l->n; i++)
            if (l->items[i]->kind == TKC_SEXPR && l->items[i]->op)
                softerror(p, E1073, l->items[i]->pos, "expression is not a statement");
        return b;
    }
}

static tkc_Node *switchstmt(P *p)
{
    tkc_C *C = p->C;
    tkc_SSwitch *s = NEW(p, tkc_SSwitch, TKC_SSWITCH, T.pos);
    uint32_t open, base, i;
    int saved = p->notrail;
    next(p);
    p->notrail = 1;
    s->subj = expr(p);
    p->notrail = saved;
    open = T.pos;
    expect(p, TKC_LBRACE);
    base = C->stktop;
    enter(p);
    while (T.t == TKC_CASE) {
        tkc_Case *c = tkc_new(C, tkc_Case);
        uint32_t pb = C->stktop, j;
        memset(c, 0, sizeof *c);
        c->pos = T.pos;
        next(p);
        do {
            tkc_Pat *pt = tkc_new(C, tkc_Pat);
            pattern(p, pt);
            tkc_push(C, pt);
        } while (accept(p, TKC_COMMA));
        c->npat = C->stktop - pb;
        c->pats = (tkc_Pat *)tkc_arena(C, c->npat * sizeof(tkc_Pat));
        for (j = 0; j < c->npat; j++)
            c->pats[j] = *(tkc_Pat *)C->stk[pb + j];
        C->stktop = pb;
        if (accept(p, TKC_WHERE))
            c->where = expr(p);
        expect(p, TKC_COLON);
        c->body = casebody(p, c->pos);
        tkc_push(C, c);
    }
    if (T.t == TKC_DEFAULT) {
        uint32_t pos = T.pos;
        next(p);
        expect(p, TKC_COLON);
        s->dflt = casebody(p, pos);
        if (T.t == TKC_CASE)
            tkc_errorcode(C, E1081, T.pos, "default must be the last case");
    }
    leave(p);
    if (T.t != TKC_RBRACE)
        unexpected(p, "'case', 'default' or '}'");
    closetok(p, TKC_RBRACE, TKC_LBRACE, open);
    s->ncase = C->stktop - base;
    s->cases = (tkc_Case *)tkc_arena(C, (s->ncase ? s->ncase : 1) * sizeof(tkc_Case));
    for (i = 0; i < s->ncase; i++)
        s->cases[i] = *(tkc_Case *)C->stk[base + i];
    C->stktop = base;
    return &s->h;
}

static tkc_Node *dostmt(P *p)
{
    tkc_C *C = p->C;
    tkc_SDo *s = NEW(p, tkc_SDo, TKC_SDO, T.pos);
    uint32_t base, i;
    next(p);
    s->body = block(p);
    base = C->stktop;
    while (T.t == TKC_CATCH) {
        tkc_Catch *c = tkc_new(C, tkc_Catch);
        memset(c, 0, sizeof *c);
        c->pos = T.pos;
        next(p);
        if (accept(p, TKC_LET)) {
            bindname(p, &c->bind);
            if (accept(p, TKC_AS))
                c->type = typeref(p);
        } else {
            /* A bare catch binds `error` (docs/language/errors.md). */
            c->bind.name = NAME(p, ERROR);
            c->bind.pos = c->pos;
        }
        c->body = block(p);
        tkc_push(C, c);
    }
    s->ncatch = C->stktop - base;
    s->catches = (tkc_Catch *)tkc_arena(C, (s->ncatch ? s->ncatch : 1) * sizeof(tkc_Catch));
    for (i = 0; i < s->ncatch; i++)
        s->catches[i] = *(tkc_Catch *)C->stk[base + i];
    C->stktop = base;
    return &s->h;
}

static int endsreturn(P *p)
{
    return T.t == TKC_RBRACE || T.t == TKC_SEMI || T.t == TKC_EOF || NL(p) ||
           T.t == TKC_CASE || T.t == TKC_DEFAULT;
}

static tkc_Node *funcdecl(P *p, int flags, int fflags)
{
    tkc_C *C = p->C;
    tkc_SFunc *s = NEW(p, tkc_SFunc, TKC_SFUNC, T.pos);
    uint32_t base = C->stktop, i;
    tkc_Func *f;
    next(p);
    s->h.flags = (uint8_t)flags;
    s->b.pos = T.pos;
    do
        tkc_push(C, expectname(p));
    while (accept(p, TKC_DOT));
    s->npath = C->stktop - base;
    s->path = (tkc_Name **)tkc_collect(C, base);
    f = newfunc(p, s->h.pos, fflags);
    attrtake(p, f);
    f->name = s->path[s->npath - 1];
    if (s->npath == 1) {
        s->b.name = s->path[0];
    } else {
        tkc_Node *e = name(p, s->path[0], s->b.pos);
        for (i = 1; i < s->npath; i++) {
            tkc_EField *fe = NEW(p, tkc_EField, TKC_EFIELD, s->b.pos);
            enter(p);
            fe->obj = e;
            fe->name = s->path[i];
            e = &fe->h;
        }
        for (i = 1; i < s->npath; i++)
            leave(p);
        s->target = e;
    }
    f->gen = generics(p);
    report(p, TKC_ANN_GEN, f->pos, f->gen);
    funcrest(p, f, C->stktop);
    s->f = f;
    return &s->h;
}

/* Operators that can be declared in a type body (docs/language/types.md). */
static const char *opfield(int t, int prefix)
{
    if (prefix)
        return t == TKC_MINUS ? "__unm" : t == TKC_HASH ? "__len" : NULL;
    switch (t) {
    case TKC_PLUS: return "__add";
    case TKC_MINUS: return "__sub";
    case TKC_STAR: return "__mul";
    case TKC_SLASH: return "__div";
    case TKC_PERCENT: return "__mod";
    case TKC_CARET: return "__pow";
    case TKC_IDIV: return "__idiv";
    case TKC_CONCAT: return "__concat";
    case TKC_EQ: return "__eq";
    case TKC_LT: return "__lt";
    case TKC_LE: return "__le";
    default: return NULL;
    }
}

/* Instance functions get self as their first parameter. */
static tkc_Func *method(P *p, uint32_t pos, int fflags)
{
    tkc_Func *f = newfunc(p, pos, fflags);
    uint32_t base = p->C->stktop;
    if (!(fflags & TKC_FF_STATIC)) {
        addparam(p, NAME(p, SELF), pos);
        f->flags |= TKC_FF_METHOD;
    }
    params(p, f, base);
    setparams(p, f, base);
    signature(p, f);
    f->body = funcblock(p, f);
    return f;
}

static tkc_Func *accessor(P *p, tkc_Func *proto, int setter)
{
    tkc_C *C = p->C;
    tkc_Func *f = newfunc(p, T.pos, TKC_FF_METHOD);
    uint32_t base = C->stktop, i;
    next(p);
    for (i = 0; i < proto->nparams; i++) {
        tkc_Param *pa = tkc_new(C, tkc_Param);
        *pa = proto->params[i];
        tkc_push(C, pa);
    }
    if (setter)
        addparam(p, NAME(p, NEWVALUE), f->pos);
    setparams(p, f, base);
    f->body = funcblock(p, f);
    return f;
}

static void member(P *p, int kind)
{
    tkc_C *C = p->C;
    int mflags = 0, fflags = 0;
    uint32_t pos = T.pos;
    tkc_Member *m;
    attributes(p);
    pos = T.pos;
    for (;;) {
        if (T.t == TKC_STATIC)
            mflags |= TKC_MF_STATIC;
        else if (T.t == TKC_PRIVATE)
            mflags |= TKC_MF_PRIVATE;
        else if (T.t == TKC_OVERRIDE)
            mflags |= TKC_MF_OVERRIDE;
        else if (T.t == TKC_PREFIX)
            mflags |= TKC_MF_PREFIX;
        else if (T.t == TKC_ASYNC)
            fflags |= TKC_FF_ASYNC;
        else if (T.t == TKC_NAME && !strcmp(T.v.s->data, "mutating")) /* a word of this place only, not a keyword */
            mflags |= TKC_MF_MUTATING;
        else
            break;
        next(p);
    }
    if ((mflags & TKC_MF_MUTATING) && (kind == TKC_TENUM || (mflags & TKC_MF_STATIC) || T.t != TKC_FUNC))
        tkc_errorcode(C, E1185, pos, "mutating is only for an instance method of a struct");
    if (mflags & TKC_MF_STATIC)
        fflags |= TKC_FF_STATIC;
    if ((mflags & TKC_MF_PREFIX) && T.t != TKC_FUNC)
        unexpected(p, "'func' after prefix");

    switch (T.t) {
    case TKC_LET: case TKC_VAR: {
        int let = T.t == TKC_LET;
        if (fflags & TKC_FF_ASYNC)
            tkc_errorcode(C, E1082, pos, "a property cannot be async");
        next(p);
        do {
            m = tkc_new(C, tkc_Member);
            memset(m, 0, sizeof *m);
            m->kind = TKC_MPROP;
            m->flags = (uint8_t)(mflags | (let ? TKC_MF_LET : 0));
            m->pos = T.pos;
            m->name = expectname(p);
            if (accept(p, TKC_COLON)) {
                m->tname = type(p);
                m->ty = p->ty;
                report(p, TKC_ANN_BIND, m->pos, p->ty);
            }
            if (accept(p, TKC_ASSIGN))
                m->value = expr(p);
            tkc_push(C, m);
        } while (accept(p, TKC_COMMA));
        return;
    }
    case TKC_FUNC: {
        m = tkc_new(C, tkc_Member);
        memset(m, 0, sizeof *m);
        m->pos = pos;
        m->flags = (uint8_t)mflags;
        next(p);
        if (T.t == TKC_NAME || (C->typedefs && T.t >= TKC_FIRSTKW && T.t <= TKC_LASTKW &&
                                tkc_peek(&p->lx)->t == TKC_LPAREN)) {
            m->kind = TKC_MFUNC;
            m->name = T.t == TKC_NAME ? expectname(p) : fieldname(p);
            if (mflags & TKC_MF_PREFIX)
                tkc_errorcode(C, E1083, pos, "only operators can be declared prefix");
        } else {
            const char *field = opfield(T.t, mflags & TKC_MF_PREFIX);
            if (field == NULL)
                unexpected(p, "a function name or an operator");
            if (!(mflags & TKC_MF_STATIC))
                tkc_errorcode(C, E1084, pos, "an operator function must be static");
            m->kind = TKC_MOP;
            m->op = T.t;
            m->name = tkc_intern(C, field, strlen(field));
            next(p);
        }
        {
            AttrState mas = attrpop(p);
            tkc_Generics *g = generics(p);
            report(p, TKC_ANN_GEN, pos, g);
            m->f = method(p, pos, fflags);
            m->f->gen = g;
            attrapply(p, &mas, m->f);
        }
        m->f->name = m->name;
        break;
    }
    case TKC_INIT: case TKC_DEINIT: {
        int init = T.t == TKC_INIT;
        AttrState mas = attrpop(p);
        if (mflags & ~(init ? (TKC_MF_OVERRIDE | TKC_MF_PRIVATE) : TKC_MF_OVERRIDE))
            tkc_errorcode(C, E1085, pos, init ? "init cannot be static" : "deinit cannot be static");
        m = tkc_new(C, tkc_Member);
        memset(m, 0, sizeof *m);
        m->pos = pos;
        m->flags = (uint8_t)mflags;
        m->kind = init ? TKC_MINIT : TKC_MDEINIT;
        m->name = T.v.s;
        next(p);
        if (init) {
            m->f = method(p, pos, fflags | TKC_FF_INIT);
            attrapply(p, &mas, m->f);
        } else {
            tkc_Func *f = newfunc(p, pos, TKC_FF_METHOD | TKC_FF_DEINIT);
            uint32_t base = C->stktop;
            if (mas.pos)
                softerror(p, E1158, mas.pos - 1, "attributes are not allowed on deinit");
            addparam(p, NAME(p, SELF), pos);
            setparams(p, f, base);
            f->body = funcblock(p, f);
            m->f = f;
        }
        m->f->name = m->name;
        break;
    }
    case TKC_SUBSCRIPT: {
        /* subscript(key) { get { } set { } } (docs/language/types.md). */
        tkc_Func *proto = newfunc(p, pos, 0);
        uint32_t base = C->stktop, open;
        if (mflags & ~TKC_MF_PRIVATE)
            tkc_errorcode(C, E1086, pos, "a subscript cannot be static");
        m = tkc_new(C, tkc_Member);
        memset(m, 0, sizeof *m);
        m->pos = pos;
        m->flags = (uint8_t)mflags;
        m->kind = TKC_MSUBSCRIPT;
        m->name = NAME(p, SUBSCRIPT);
        next(p);
        addparam(p, NAME(p, SELF), pos);
        params(p, proto, base);
        setparams(p, proto, base);
        if (proto->flags & (TKC_FF_VARARG | TKC_FF_PACK))
            tkc_errorcode(C, E1087, pos, "a subscript cannot be variadic");
        if (accept(p, TKC_ARROW))
            type(p);
        open = T.pos;
        expect(p, TKC_LBRACE);
        while (T.t == TKC_NAME && (T.v.s == NAME(p, GET) || T.v.s == NAME(p, SET))) {
            int setter = T.v.s == NAME(p, SET);
            if (setter ? m->f2 != NULL : m->f != NULL)
                tkc_errorcode(C, E1088, T.pos, setter ? "duplicate set" : "duplicate get");
            if (setter)
                m->f2 = accessor(p, proto, 1);
            else
                m->f = accessor(p, proto, 0);
            accept(p, TKC_SEMI);
        }
        if (m->f == NULL)
            tkc_errorcode(C, E1089, pos, "a subscript needs a get block");
        closetok(p, TKC_RBRACE, TKC_LBRACE, open);
        break;
    }
    case TKC_CASE: {
        if (kind != TKC_TENUM)
            tkc_errorcode(C, E1090, pos, "only an enum can declare cases");
        if (mflags || fflags)
            tkc_errorcode(C, E1091, pos, "a case cannot have modifiers");
        next(p);
        do {
            m = tkc_new(C, tkc_Member);
            memset(m, 0, sizeof *m);
            m->kind = TKC_MCASE;
            m->pos = T.pos;
            m->name = expectname(p);
            if (T.t == TKC_LPAREN) {
                uint32_t open = T.pos, base = C->stktop;
                next(p);
                do {
                    tkc_Name *label = NULL;
                    if (T.t == TKC_NAME && tkc_peek(&p->lx)->t == TKC_COLON) {
                        label = T.v.s;
                        next(p);
                        next(p);
                    }
                    type(p);
                    tkc_push(C, label);
                    tkc_push(C, p->ty);
                } while (accept(p, TKC_COMMA));
                closetok(p, TKC_RPAREN, TKC_LPAREN, open);
                m->nassoc = (C->stktop - base) / 2;
                m->labels = (tkc_Name **)tkc_arena(C, m->nassoc * sizeof(tkc_Name *));
                {
                    tkc_Type *pk = newty(p, TKC_TYPACK, open);
                    uint32_t k;
                    if (pk) {
                        pk->n = m->nassoc;
                        pk->items = (tkc_Type **)tkc_arena(C, m->nassoc * sizeof(tkc_Type *));
                    }
                    for (k = 0; k < m->nassoc; k++) {
                        m->labels[k] = (tkc_Name *)C->stk[base + 2 * k];
                        if (pk)
                            pk->items[k] = (tkc_Type *)C->stk[base + 2 * k + 1];
                    }
                    C->stktop = base;
                    report(p, TKC_ANN_TUPLE, m->pos, pk);
                }
            }
            if (accept(p, TKC_ASSIGN)) {
                m->value = unary(p);
                if (!isliteral(m->value) && !(m->value->kind == TKC_EUNARY && m->value->op == TKC_UNEG &&
                                              isliteral(((tkc_EUnary *)(void *)m->value)->e)))
                    tkc_errorcode(C, E1092, m->value->pos, "a raw value must be a literal");
                if (m->nassoc)
                    tkc_errorcode(C, E1093, m->pos, "a case with associated values cannot have a raw value");
            }
            tkc_push(C, m);
        } while (accept(p, TKC_COMMA));
        return;
    }
    default:
        unexpected(p, "a member declaration");
    }
    tkc_push(C, m);
}

static tkc_Node *typedecl(P *p, int flags)
{
    tkc_C *C = p->C;
    int is_struct = T.t == TKC_STRUCT;
    int kind = (T.t == TKC_CLASS || is_struct) ? TKC_TCLASS
             : T.t == TKC_ENUM ? TKC_TENUM : T.t == TKC_EXTENSION ? TKC_TEXTENSION : TKC_TPROTOCOL;
    tkc_SType *s = NEW(p, tkc_SType, TKC_STYPE, T.pos);
    uint32_t base, open, i;
    if (is_struct)
        s->is_value = 1;
    next(p);
    s->h.op = (uint8_t)kind;
    s->h.flags = (uint8_t)flags;
    s->b.pos = T.pos;
    s->name = s->b.name = expectname(p);
    if (kind != TKC_TEXTENSION)
        report(p, TKC_ANN_GEN, s->h.pos, generics(p));
    base = C->stktop;
    if (accept(p, TKC_COLON)) {
        do
            tkc_push(C, typeref(p));
        while (accept(p, TKC_COMMA));
    }
    s->ninh = C->stktop - base;
    s->inherits = (tkc_Node **)tkc_collect(C, base);
    open = T.pos;
    expect(p, TKC_LBRACE);
    enter(p);
    if (kind == TKC_TPROTOCOL) {
        /* Protocols exist only for the type checker: parsed and erased,
           or kept as members for the tools. */
        base = C->stktop;
        while (T.t != TKC_RBRACE) {
            uint32_t pos = T.pos;
            int mflags = 0, fflags = 0;
            tkc_Member *m;
            if (accept(p, TKC_SEMI))
                continue;
            attributes(p);   /* @discardableResult before a method requirement */
            for (;;) {
                if (T.t == TKC_STATIC)
                    mflags |= TKC_MF_STATIC;
                else if (T.t == TKC_PREFIX)
                    mflags |= TKC_MF_PREFIX;
                else if (T.t == TKC_ASYNC)
                    fflags |= TKC_FF_ASYNC;
                else if (T.t == TKC_NAME && !strcmp(T.v.s->data, "mutating"))
                    mflags |= TKC_MF_MUTATING;
                else
                    break;
                next(p);
            }
            if ((mflags & TKC_MF_MUTATING) && ((mflags & TKC_MF_STATIC) || T.t != TKC_FUNC))
                tkc_errorcode(C, E1185, pos, "mutating is only for an instance method of a struct");
            m = tkc_new(C, tkc_Member);
            memset(m, 0, sizeof *m);
            m->pos = pos;
            m->flags = (uint8_t)mflags;
            if (accept(p, TKC_FUNC)) {
                uint32_t pbase;
                tkc_Func *f = newfunc(p, pos, fflags | ((mflags & TKC_MF_STATIC) ? TKC_FF_STATIC : 0));
                attrtake(p, f);
                m->kind = TKC_MFUNC;
                if (T.t == TKC_NAME) {
                    m->name = expectname(p);
                } else {
                    const char *field = opfield(T.t, mflags & TKC_MF_PREFIX);
                    if (field == NULL || !(mflags & TKC_MF_STATIC))
                        unexpected(p, "a function name or a static operator");
                    m->kind = TKC_MOP;
                    m->op = T.t;
                    m->name = tkc_intern(C, field, strlen(field));
                    next(p);
                }
                report(p, TKC_ANN_GEN, pos, generics(p));
                pbase = C->stktop;
                if (!(mflags & TKC_MF_STATIC)) {
                    addparam(p, NAME(p, SELF), pos);
                    f->flags |= TKC_FF_METHOD;
                }
                params(p, f, pbase);
                setparams(p, f, pbase);
                signature(p, f);
                f->name = m->name;
                m->f = f;
            } else if (T.t == TKC_INIT) {
                uint32_t pbase = C->stktop;
                tkc_Func *f = newfunc(p, pos, TKC_FF_METHOD | TKC_FF_INIT);
                attrtake(p, f);
                next(p);
                m->kind = TKC_MINIT;
                m->name = NAME(p, INIT);
                addparam(p, NAME(p, SELF), pos);
                params(p, f, pbase);
                setparams(p, f, pbase);
                signature(p, f);
                f->name = m->name;
                m->f = f;
            } else if (T.t == TKC_VAR || T.t == TKC_LET) {
                m->kind = TKC_MPROP;
                if (T.t == TKC_LET)
                    m->flags |= TKC_MF_LET;
                next(p);
                m->pos = T.pos;
                m->name = expectname(p);
                expect(p, TKC_COLON);
                m->tname = type(p);
                report(p, TKC_ANN_BIND, m->pos, p->ty);
            } else {
                unexpected(p, "'func', 'init', 'var' or 'let' in a protocol");
            }
            attrend(p);
            if (p->C->ontype)
                tkc_push(C, m);
            endstmt(p);
        }
        s->nmem = C->stktop - base;
        s->mems = (tkc_Member *)tkc_arena(C, (s->nmem ? s->nmem : 1) * sizeof(tkc_Member));
        for (i = 0; i < s->nmem; i++)
            s->mems[i] = *(tkc_Member *)C->stk[base + i];
        C->stktop = base;
    } else {
        base = C->stktop;
        while (T.t != TKC_RBRACE) {
            if (accept(p, TKC_SEMI))
                continue;
            member(p, kind);
            attrend(p);
            endstmt(p);
        }
        s->nmem = C->stktop - base;
        s->mems = (tkc_Member *)tkc_arena(C, (s->nmem ? s->nmem : 1) * sizeof(tkc_Member));
        for (i = 0; i < s->nmem; i++)
            s->mems[i] = *(tkc_Member *)C->stk[base + i];
        C->stktop = base;
    }
    leave(p);
    closetok(p, TKC_RBRACE, TKC_LBRACE, open);
    return &s->h;
}

/* import M.{a, b} is the selections import M.a and import M.b
   (docs/language/modules.md#selective-imports): one node per name. */
static void importdecl(P *p, int flags)
{
    uint32_t pos = T.pos, open;
    tkc_SImport *s = NEW(p, tkc_SImport, TKC_SIMPORT, pos);
    tkc_Name *module;
    next(p);
    s->h.flags = (uint8_t)flags;
    if (T.t == TKC_STRING) {
        s->path = T.v.s;
        next(p);
        expect(p, TKC_AS);
    }
    bindname(p, &s->b);
    if (s->path || !accept(p, TKC_DOT)) {
        push(p, &s->h);
        return;
    }
    s->module = module = s->b.name;
    if (T.t != TKC_LBRACE) {
        bindname(p, &s->b);
        s->b.name->flags |= TKC_NF_SELECTED;
        push(p, &s->h);
        return;
    }
    open = T.pos;
    next(p);
    for (;;) {
        bindname(p, &s->b);
        s->b.name->flags |= TKC_NF_SELECTED;
        push(p, &s->h);
        if (!accept(p, TKC_COMMA) || T.t == TKC_RBRACE)
            break;
        s = NEW(p, tkc_SImport, TKC_SIMPORT, pos);
        s->h.flags = (uint8_t)flags;
        s->module = module;
    }
    closetok(p, TKC_RBRACE, TKC_LBRACE, open);
}

/* A statement that only computes a value is allowed only as a whole
   function body (docs/language/functions.md); op marks it. */
static int callstmt(const tkc_Node *e)
{
    if (e->kind == TKC_ECALL)
        return 1;
    if (e->kind == TKC_EUNARY) {
        const tkc_EUnary *u = (const tkc_EUnary *)(const void *)e;
        if (u->h.op == TKC_UAWAIT)
            return 1;
        if (u->h.op == TKC_UTRY || u->h.op == TKC_UTRYQ)
            return callstmt(u->e);
    }
    return 0;
}

static int assignop(int t)
{
    switch (t) {
    case TKC_ASSIGN: return TKC_BNONE;
    case TKC_ADDEQ: return TKC_BADD;
    case TKC_SUBEQ: return TKC_BSUB;
    case TKC_MULEQ: return TKC_BMUL;
    case TKC_DIVEQ: return TKC_BDIV;
    case TKC_IDIVEQ: return TKC_BIDIV;
    case TKC_MODEQ: return TKC_BMOD;
    case TKC_POWEQ: return TKC_BPOW;
    case TKC_CONCATEQ: return TKC_BCONCAT;
    case TKC_COALESCEEQ: return TKC_BCOALESCE;
    default: return -1;
    }
}

static void checktarget(P *p, const tkc_Node *e)
{
    /* a?.b = v stores only when a is not nil (docs/language/control-flow.md). */
    if (e->kind == TKC_ENAME || e->kind == TKC_EINDEX || e->kind == TKC_EFIELD)
        return;
    tkc_errorcode(p->C, E1094, e->pos, "cannot assign to this expression");
}

static void exprstat(P *p)
{
    tkc_C *C = p->C;
    uint32_t pos = T.pos;
    tkc_Node *e = expr(p);
    if (T.t == TKC_COMMA || assignop(T.t) >= 0) {
        tkc_SAssign *s = NEW(p, tkc_SAssign, TKC_SASSIGN, pos);
        uint32_t base = C->stktop;
        int op;
        checktarget(p, e);
        tkc_push(C, e);
        while (accept(p, TKC_COMMA)) {
            tkc_Node *t = postfix(p);
            checktarget(p, t);
            tkc_push(C, t);
        }
        s->nt = C->stktop - base;
        s->targets = (tkc_Node **)tkc_collect(C, base);
        op = assignop(T.t);
        if (op < 0)
            unexpected(p, "'='");
        s->h.op = (uint8_t)op;
        s->h.pos = T.pos;
        next(p);
        s->vals = exprlist(p, &s->nv);
        if (op != TKC_BNONE && (s->nt != 1 || s->nv != 1))
            tkc_errorcode(C, E1095, s->h.pos, "compound assignment takes one target and one value");
        push(p, s);
    } else {
        tkc_SExpr *s = NEW(p, tkc_SExpr, TKC_SEXPR, pos);
        s->e = e;
        s->h.op = (uint8_t)!callstmt(e);
        push(p, s);
    }
}

static void declaration(P *p, int flags)
{
    switch (T.t) {
    case TKC_LET: case TKC_VAR:
        binding(p, flags, 0);
        return;
    case TKC_FUNC:
        push(p, funcdecl(p, flags, 0));
        return;
    case TKC_ASYNC:
        if (tkc_peek(&p->lx)->t == TKC_LET) {
            next(p);
            binding(p, flags, 1);
        } else if (tkc_peek(&p->lx)->t == TKC_FUNC) {
            next(p);
            push(p, funcdecl(p, flags, TKC_FF_ASYNC));
        } else {
            next(p);
            unexpected(p, "'func' or 'let' after async");
        }
        return;
    case TKC_CLASS: case TKC_STRUCT: case TKC_ENUM: case TKC_EXTENSION: case TKC_PROTOCOL:
        push(p, typedecl(p, flags));
        return;
    case TKC_TYPEALIAS: {
        /* Erased (docs/language/type-annotations.md), or reported to the tools. */
        uint32_t pos = T.pos;
        tkc_Name *nm;
        tkc_Generics *g;
        next(p);
        nm = expectname(p);
        g = generics(p);
        expect(p, TKC_ASSIGN);
        p->group = 1;
        type(p);
        p->group = 0;
        if (TOOLS(p)) {
            tkc_TypeAlias *a = tkc_new(p->C, tkc_TypeAlias);
            uint32_t queries = p->C->queries ? p->C->queries->count : 0;
            a->name = nm;
            a->gen = g;
            a->type = p->ty;
            a->ispublic = (flags & TKC_NF_PUBLIC) != 0;
            nm->flags |= TKC_NF_ALIAS;
            report(p, TKC_ANN_ALIAS, pos, a);
            if (p->C->queries && p->C->queries->count != queries) {
                /* Retain only the lexical position of a value-dependent alias.
                   The empty block emits nothing and carries no runtime state. */
                tkc_EList *site = NEW(p, tkc_EList, TKC_SBLOCK, pos);
                push(p, site);
            }
        }
        return;
    }
    case TKC_IMPORT:
        if (flags)
            tkc_errorcode(p->C, E1096, T.pos, "an import cannot be public or private");
        importdecl(p, flags);
        return;
    default:
        if (T.t == TKC_NAME && T.v.s == NAME(p, EFFECT) &&
            tkc_peek(&p->lx)->t == TKC_NAME && !(tkc_peek(&p->lx)->flags & TKC_TF_NL)) {
            /* Contextual `effect Name` declaration (docs/toolchain/packages.md):
               parsed and erased at compile time; reported to tools. */
            uint32_t epos;
            tkc_Name *nm;
            next(p);
            epos = T.pos;
            nm = expectname(p);
            if (TOOLS(p)) {
                tkc_EffectDecl *ed = tkc_new(p->C, tkc_EffectDecl);
                ed->name = nm;
                ed->pos = epos;
                ed->ispublic = (flags & TKC_NF_PUBLIC) != 0;
                report(p, TKC_ANN_EFFECT, epos, ed);
            }
            return;
        }
        if (T.t == TKC_NAME && T.v.s == NAME(p, TYPE) && tkc_peek(&p->lx)->t == TKC_FUNC) {
            /* type func runs in the type checker only (docs/language/type-annotations.md):
               parsed and erased. */
            uint32_t base = p->C->stktop, pos = T.pos, start;
            tkc_Func *f = newfunc(p, pos, 0);
            tkc_Name *nm;
            next(p);
            start = T.pos;
            next(p);
            nm = expectname(p);
            params(p, f, base);
            setparams(p, f, base);
            signature(p, f);
            base = p->C->stktop;
            block(p);
            p->C->stktop = base;
            if (TOOLS(p)) {
                tkc_TypeFunc *tf = tkc_new(p->C, tkc_TypeFunc);
                tf->name = nm;
                tf->start = start;
                tf->end = T.pos;
                tf->f = f;
                report(p, TKC_ANN_TYPEFUNC, pos, tf);
            }
            return;
        }
        unexpected(p, "a declaration");
    }
}

/* ---- Recovery for the tools (docs/toolchain/check.md). ---- */

/* An error the tools see and pass over; compiling stops at it. */
static void softerror(P *p, unsigned code, uint32_t pos, const char *msg)
{
    if (p->C->onerror == NULL)
        tkc_errorcode(p->C, code, pos, "%s", msg);
    p->C->onerror(p->C->ontypeud, code, pos, msg);
}

/* Attributes before a function, method, init, definition-file signature,
   or function type (docs/language/functions.md): checker metadata only unless
   C->check_contracts is enabled for @requires/@ensures. */
static void attrpush(P *p, tkc_Attr *a)
{
    if (p->as.tail)
        p->as.tail->next = a;
    else
        p->as.head = a;
    p->as.tail = a;
}

static tkc_Attr *newattr(P *p, uint8_t kind, uint32_t pos)
{
    tkc_Attr *a = tkc_new(p->C, tkc_Attr);
    memset(a, 0, sizeof *a);
    a->kind = kind;
    a->pos = pos;
    attrpush(p, a);
    return a;
}

static void attributes(P *p)
{
    tkc_C *C = p->C;
    int keep = TOOLS(p) || C->check_contracts;
    while (T.t == TKC_ATTR) {
        uint32_t pos = T.pos;
        const char *s = T.v.s->data;
        size_t len = T.v.s->len;
        int kind = -1, bit = 0, wantargs = 0;
        if (len == 17 && memcmp(s, "discardableResult", 17) == 0) {
            kind = TKC_AK_DISCARD; bit = 1;
        } else if (len == 4 && memcmp(s, "pure", 4) == 0) {
            kind = TKC_AK_PURE; bit = 2;
        } else if (len == 7 && memcmp(s, "nothrow", 7) == 0) {
            kind = TKC_AK_NOTHROW; bit = 4;
        } else if (len == 7 && memcmp(s, "bounded", 7) == 0) {
            kind = TKC_AK_BOUNDED; bit = 8;
        } else if (len == 6 && memcmp(s, "effect", 6) == 0) {
            kind = TKC_AK_EFFECT; wantargs = 1;
        } else if (len == 6 && memcmp(s, "forbid", 6) == 0) {
            kind = TKC_AK_FORBID; wantargs = 1;
        } else if (len == 8 && memcmp(s, "requires", 8) == 0) {
            kind = TKC_AK_REQUIRES; wantargs = 2;
        } else if (len == 7 && memcmp(s, "ensures", 7) == 0) {
            kind = TKC_AK_ENSURES; wantargs = 2;
        }
        next(p);
        if (kind < 0) {
            softerror(p, E1158, pos, "unknown attribute");
            if (T.t == TKC_LPAREN && !NL(p) && !(T.flags & TKC_TF_SP)) {
                int depth = 0;
                do {
                    if (T.t == TKC_LPAREN) depth++;
                    else if (T.t == TKC_RPAREN) depth--;
                    else if (T.t == TKC_EOF) break;
                    next(p);
                } while (depth > 0);
            }
            continue;
        }
        if (!p->as.pos)
            p->as.pos = pos + 1;
        if (bit) {
            if (p->as.flags & (uint32_t)bit) {
                softerror(p, E1159, pos, "attribute is repeated");
            } else {
                p->as.flags |= (uint32_t)bit;
                if (kind == TKC_AK_DISCARD)
                    p->as.attr = pos + 1;
                if (keep)
                    (void)newattr(p, (uint8_t)kind, pos);
            }
            if (T.t == TKC_LPAREN && !NL(p) && !(T.flags & TKC_TF_SP)) {
                int depth = 0;
                softerror(p, E1175, T.pos, "this attribute takes no arguments");
                do {
                    if (T.t == TKC_LPAREN) depth++;
                    else if (T.t == TKC_RPAREN) depth--;
                    else if (T.t == TKC_EOF) break;
                    next(p);
                } while (depth > 0);
            }
        } else if (wantargs == 1) {
            /* @effect(Name, ...) / @forbid(Name, ...) */
            uint32_t open = T.pos, base = C->stktop;
            if (!accept(p, TKC_LPAREN)) {
                softerror(p, E1175, pos, "expected '(' with one or more effect names");
                continue;
            }
            if (T.t == TKC_RPAREN) {
                softerror(p, E1175, T.pos, "expected at least one effect name");
            } else {
                do {
                    tkc_Name *nm = expectname(p);
                    if (keep)
                        tkc_push(C, nm);
                } while (accept(p, TKC_COMMA) && T.t != TKC_RPAREN);
            }
            closetok(p, TKC_RPAREN, TKC_LPAREN, open);
            if (keep && C->stktop > base) {
                tkc_Attr *a = newattr(p, (uint8_t)kind, pos);
                a->nnames = C->stktop - base;
                a->names = (tkc_Name **)tkc_collect(C, base);
            } else {
                C->stktop = base;
            }
        } else {
            /* @requires(expr) / @ensures(expr [=> expr]) */
            uint32_t open = T.pos;
            tkc_Node *cond, *rhs = NULL;
            if (!accept(p, TKC_LPAREN)) {
                softerror(p, E1175, pos, "expected '(' with a contract expression");
                continue;
            }
            cond = expr(p);
            if (accept(p, TKC_FATARROW)) {
                if (kind != TKC_AK_ENSURES)
                    softerror(p, E1175, pos, "'=>' implication is only allowed in @ensures");
                rhs = expr(p);
            }
            closetok(p, TKC_RPAREN, TKC_LPAREN, open);
            if (keep) {
                tkc_Attr *a = newattr(p, (uint8_t)kind, pos);
                a->cond = cond;
                a->rhs = rhs;
            }
        }
    }
}

static AttrState attrpop(P *p)
{
    AttrState as = p->as;
    memset(&p->as, 0, sizeof p->as);
    return as;
}

static void attrapply(P *p, AttrState *as, tkc_Func *f)
{
    if (as->attr)
        f->flags |= TKC_FF_DISCARDABLE;
    if (TOOLS(p) && as->head)
        report(p, TKC_ANN_ATTR, f->pos, as->head);
    if (p->C->check_contracts && as->head)
        f->contracts = as->head;
    memset(as, 0, sizeof *as);
}

static void attrtake(P *p, tkc_Func *f)
{
    AttrState as = attrpop(p);
    attrapply(p, &as, f);
}

static void attrend(P *p)
{
    AttrState as = attrpop(p);
    if (as.pos)
        softerror(p, E1158, as.pos - 1, "attribute must come before a function declaration");
}

/* The next token, past bytes the lexer rejects. */
static void skiptoken(P *p)
{
    tkc_C *C = p->C;
    jmp_buf jb;
    jmp_buf *volatile prev = C->jmp;
    for (;;) {
        C->jmp = &jb;
        if (TKC_SETJMP(jb) == 0) {
            next(p);
            C->jmp = prev;
            return;
        }
        C->jmp = prev;
        if (C->status == TK_ERRMEM)
            TKC_LONGJMP(*prev, 1);
        C->status = TK_OK;
        p->lx.hasahead = 0;
        p->lx.nint = 0;
        if (C->errpos + 1 < (uint32_t)(p->lx.end - p->lx.src)) {
            p->lx.p = p->lx.src + C->errpos + 1;
        } else {
            p->lx.p = p->lx.end;
            T.t = TKC_EOF;
            T.pos = (uint32_t)(p->lx.end - p->lx.src);
            return;
        }
    }
}

static void statement(P *p);

/* A statement; with the tools' error hook, a syntax error is reported and
   parsing goes on at the next line of the same nesting, or at the `}`
   that ends the block. */
/* A statement, recovering from a syntax error in it when the tools ask
   (C->onerror): the jmp_buf stays out of the frames of plain compiles. */
static TKC_NOINLINE void recovering(P *p)
{
    tkc_C *C = p->C;
    jmp_buf jb;
    jmp_buf *volatile prev = C->jmp;
    uint32_t stk = C->stktop, start = T.pos;
    int depth = p->depth, notrail = p->notrail, inswitch = p->inswitch;
    volatile int nest = 0; /* kept across the longjmp of a syntax error */
    C->jmp = &jb;
    if (TKC_SETJMP(jb) == 0) {
        statement(p);
        C->jmp = prev;
        return;
    }
    C->jmp = prev;
    if (C->status == TK_ERRMEM)
        TKC_LONGJMP(*prev, 1);
    C->onerror(C->ontypeud, C->errcode, C->errpos, C->errmsg);
    C->status = TK_OK;
    C->stktop = stk;
    p->depth = depth;
    p->notrail = notrail;
    p->inswitch = inswitch;
    p->group = 0;
    memset(&p->as, 0, sizeof p->as);
    p->lx.hasahead = 0;
    p->lx.nint = 0;
    if (T.pos < C->errpos && T.t != TKC_EOF)
        skiptoken(p); /* the lexer stopped before the error */
    if (T.pos > start && NL(p))
        return; /* the error is at a new line: it may start a statement */
    for (;;) {
        if (T.t == TKC_EOF)
            return;
        if (nest == 0 && T.t == TKC_RBRACE && T.pos >= C->errpos)
            return;
        if (T.t == TKC_LBRACE || T.t == TKC_LPAREN || T.t == TKC_LBRACKET)
            nest++;
        else if ((T.t == TKC_RBRACE || T.t == TKC_RPAREN || T.t == TKC_RBRACKET) && nest > 0)
            nest--;
        skiptoken(p);
        if (nest == 0 && NL(p))
            return;
    }
}

static void statement_r(P *p)
{
    if (p->C->onerror == NULL)
        statement(p);
    else
        recovering(p);
}

static void statement(P *p)
{
    tkc_C *C = p->C;
    uint32_t pos = T.pos;
    enter(p);
    switch (T.t) {
    case TKC_IF:
        push(p, ifstmt(p));
        break;
    case TKC_GUARD: {
        tkc_SIf *s = NEW(p, tkc_SIf, TKC_SGUARD, pos);
        next(p);
        s->conds = conds(p, &s->n);
        expect(p, TKC_ELSE);
        s->body = block(p);
        push(p, s);
        break;
    }
    case TKC_WHILE: {
        tkc_SIf *s = NEW(p, tkc_SIf, TKC_SWHILE, pos);
        next(p);
        s->conds = conds(p, &s->n);
        s->body = block(p);
        push(p, s);
        break;
    }
    case TKC_REPEAT: {
        tkc_SRepeat *s = NEW(p, tkc_SRepeat, TKC_SREPEAT, pos);
        next(p);
        s->body = block(p);
        expect(p, TKC_WHILE);
        s->cond = expr(p);
        push(p, s);
        break;
    }
    case TKC_FOR:
        push(p, forstmt(p));
        break;
    case TKC_SWITCH:
        push(p, switchstmt(p));
        break;
    case TKC_DO:
        push(p, dostmt(p));
        break;
    case TKC_RETURN: {
        tkc_EList *s = NEW(p, tkc_EList, TKC_SRETURN, pos);
        next(p);
        if (!endsreturn(p))
            s->items = exprlist(p, &s->n);
        push(p, s);
        break;
    }
    case TKC_BREAK:
        push(p, leaf(p, TKC_SBREAK));
        break;
    case TKC_CONTINUE:
        push(p, leaf(p, TKC_SCONTINUE));
        break;
    case TKC_THROW: {
        tkc_SExpr *s = NEW(p, tkc_SExpr, TKC_STHROW, pos);
        next(p);
        s->e = expr(p);
        push(p, s);
        break;
    }
    case TKC_PUBLIC: case TKC_PRIVATE: {
        int flags = T.t == TKC_PUBLIC ? TKC_NF_PUBLIC : TKC_NF_PRIVATE;
        next(p);
        declaration(p, flags);
        break;
    }
    case TKC_LET: case TKC_VAR: case TKC_FUNC: case TKC_ASYNC:
    case TKC_CLASS: case TKC_STRUCT: case TKC_ENUM: case TKC_EXTENSION: case TKC_PROTOCOL:
    case TKC_TYPEALIAS: case TKC_IMPORT:
        declaration(p, 0);
        break;
    case TKC_ATTR:
        attributes(p);
        leave(p);
        statement(p);
        attrend(p);
        return;
    case TKC_STATIC: case TKC_OVERRIDE: case TKC_INIT: case TKC_DEINIT:
    case TKC_SUBSCRIPT:
        tkc_errorcode(C, E1097, pos, "'%s' is allowed only in a type body", tkc_tokname(T.t));
    case TKC_NAME:
        if (T.v.s == NAME(p, TYPE) && tkc_peek(&p->lx)->t == TKC_FUNC) {
            declaration(p, 0);
            break;
        }
        if (T.v.s == NAME(p, EFFECT) && tkc_peek(&p->lx)->t == TKC_NAME &&
            !(tkc_peek(&p->lx)->flags & TKC_TF_NL)) {
            declaration(p, 0);
            break;
        }
        exprstat(p);
        break;
    default:
        exprstat(p);
        break;
    }
    leave(p);
    endstmt(p);
}

tkc_Func *tkc_parse(tkc_C *C, const char *src, size_t len)
{
    P ps, *p = &ps;
    tkc_Func *main;
    uint32_t base;
    memset(&ps, 0, sizeof ps);
    p->C = C;
    tkc_lexinit(&p->lx, C, src, len);
    main = newfunc(p, 0, TKC_FF_VARARG);
    base = C->stktop;
    while (T.t != TKC_EOF) {
        if (accept(p, TKC_SEMI))
            continue;
        if (T.t == TKC_RBRACE) {
            softerror(p, E1098, T.pos, "unexpected '}'");
            next(p);
            continue;
        }
        statement_r(p);
    }
    {
        tkc_Node *b = list(p, TKC_SBLOCK, 0, base);
        uint32_t i;
        tkc_EList *l = (tkc_EList *)(void *)b;
        for (i = 0; i < l->n; i++)
            if (l->items[i]->kind == TKC_SEXPR && l->items[i]->op)
                softerror(p, E1073, l->items[i]->pos, "expression is not a statement");
        main->body = b;
    }
    return main;
}

int tkc_front(tkc_C *C, const char *src, size_t len, int resolve, tkc_Func **out)
{
    jmp_buf jb;
    jmp_buf *volatile prev = C->jmp;
    volatile int status = TK_OK;
    C->jmp = &jb;
    if (TKC_SETJMP(jb) == 0) {
        /* The first arena chunk fits the names of the setup and an AST of
           about eleven bytes per source byte, so small chunks of source take
           one. */
        if (C->chunks == NULL && len < 65536)
            C->nextchunk = 3072 + len * 11;
        if (C->buckets == NULL)
            tkc_setup(C);
        if (C->plainnames) {
            const char *const *pn;
            for (pn = C->plainnames; *pn; pn++) {
                const char *dot = strchr(*pn, '.');
                if (C->repl && dot)
                    tkc_intern(C, dot + 1, strlen(dot + 1))->flags |= TKC_NF_SELECTED;
                else if (!dot)
                    tkc_intern(C, *pn, strlen(*pn))->flags |= TKC_NF_LIB;
            }
        }
        *out = tkc_parse(C, src, len);
        if (resolve)
            tkc_resolve(C, *out);
    } else {
        status = C->status;
        *out = NULL;
    }
    C->jmp = prev;
    return status;
}

#endif
