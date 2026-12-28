/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Resolver (docs/internals/compiler.md): binds names to locals, upvalues,
** type members (implicit self) and globals; classifies calls as method or
** plain (docs/language/types.md); records let constants and type layouts; reports
** invalid uses. Module-level names are hoisted (docs/language/variables.md).
**
** Each name keeps its current binding (tkc_Name.bound) and the member of
** the type being resolved (tkc_Name.member), so a lookup costs a load.
** Scopes push locals on the compilation's scratch stack and restore the
** hidden bindings when they end.
*/
#include <stdio.h>
#include <stdlib.h>

#include "tkc_ast.h"
#include "tkc_lex.h"

#ifndef TORK_NO_COMPILER

/* A call whose kind depends on whether a module local is reassigned
   (docs/language/types.md). */
typedef struct Pending {
    struct Pending *next;
    tkc_ECall *call;
    tkc_Local *local;
} Pending;

typedef struct R {
    tkc_C *C;
    tkc_Func *fn;           /* function being resolved */
    tkc_Func *main;
    uint32_t nlocals;
    uint16_t depth;         /* block depth */
    uint16_t moddepth;      /* depth of module-level declarations */
    int loops, switches;    /* enclosing loops and switches in fn */
    tkc_TypeInfo *type;     /* type whose member is being resolved */
    uint16_t methoddepth;   /* depth of that member's parameters */
    int staticctx;          /* in a static func (docs/language/variables.md) */
    int inmutating;         /* in init or a mutating method: self's properties can be assigned */
    int ininit;             /* in init: let properties can be assigned */
    int publics;            /* public declarations seen */
    uint32_t returnpos;     /* a top-level return with values, plus one */
    tkc_SImport *imports;
    Pending *pending;
    tkc_TypeInfo *enums;    /* enums declared so far, for case patterns */
    tkc_SType *ctors, **lastctor; /* module types, constructors decided at the end */
    int typeuse;            /* the next name is read as a type, not used as a value */
    int awaiting;           /* the next name is the operand of await */
    tkc_TypeQuery **queries; /* sorted, tooling-only annotation expressions */
    int typequery;          /* erased expressions must not create captures */
    int incontract;         /* inside a synthesized --check-contracts block */
    int in_synth;           /* inside a compiler-synthesized helper (no recursive struct copy) */
} R;

#define NM(r, i) ((r)->C->names[TKC_N_##i])
#define ERR(r, code, pos, ...) tkc_errorcode((r)->C, (code), (pos), __VA_ARGS__)

static tkc_Node *rexpr(R *r, tkc_Node *e);
static int literal(const tkc_Node *e);
static void seallit(tkc_Node *e, int self);
static tkc_Member *findinit(const tkc_TypeInfo *t);
static int runtimeparent(const tkc_TypeInfo *t);
static void rblock(R *r, tkc_Node *b);
static void rstmts(R *r, tkc_Node *b);
static void rfunc(R *r, tkc_Func *f);
static int isexit(const tkc_Node *s);
static tkc_Node *wrap_struct_copy(R *r, tkc_Node *e, uint32_t pos);
static tkc_TypeInfo *expr_vtype(R *r, const tkc_Node *e);
static tkc_TypeInfo *resolve_vtype_name(tkc_Name *tn);
static int nostructtype(const tkc_Name *tn);
static int nostruct(const tkc_Node *e);
static int setsself(const R *r, const tkc_Local *l);
static void checkchange(R *r, const tkc_Node *obj, uint32_t pos);
static void checkmutating(R *r, const tkc_Node *obj, tkc_Name *name, uint32_t pos);

/* Bind typeof with the declaration's existing lexical environment. Sorting once
   keeps lookup logarithmic even when a file contains many retained annotations. */
static int queryorder(const void *left, const void *right)
{
    const tkc_TypeQuery *a = *(tkc_TypeQuery *const *)left;
    const tkc_TypeQuery *b = *(tkc_TypeQuery *const *)right;
    return a->pos < b->pos ? -1 : a->pos > b->pos;
}

/* Resolve only this annotation's erased expressions; neither captures nor
   executable statements are added to the enclosing function. */
static void rqueries(R *r, int what, uint32_t pos)
{
    uint32_t first = 0, count = r->C->queries->count, end = count;
    int saved = r->typequery;
    while (first < end) {
        uint32_t middle = first + (end - first) / 2;
        if (r->queries[middle]->pos < pos) first = middle + 1;
        else end = middle;
    }
    r->typequery = 1;
    for (; first < count && r->queries[first]->pos == pos; first++) {
        tkc_TypeQuery *q = r->queries[first];
        if (q->what == what && !q->resolved) {
            q->resolved = 1;
            q->type->e = rexpr(r, q->type->e);
        }
    }
    r->typequery = saved;
}

/* REPL roots live under an unspellable global name, never the selected name. */
static tkc_Name *replroot(R *r, const char *name, size_t len)
{
    char *s = (char *)tkc_arena(r->C, len + 1);
    s[0] = '@';
    memcpy(s + 1, name, len);
    return tkc_intern(r->C, s, len + 1);
}

/* ---- Scopes. ---- */

static uint32_t scopebegin(R *r)
{
    r->depth++;
    return r->C->stktop;
}

static void scopeend(R *r, uint32_t mark)
{
    tkc_C *C = r->C;
    while (C->stktop > mark) {
        tkc_Local *l = (tkc_Local *)C->stk[--C->stktop];
        l->name->bound = l->shadow;
    }
    r->depth--;
}

static void bindlocal(R *r, tkc_Local *l)
{
    l->shadow = l->name->bound;
    l->name->bound = l;
    tkc_push(r->C, l);
}

static tkc_Local *newlocal(R *r, tkc_Name *n, uint32_t pos, int flags)
{
    tkc_Local *l = tkc_new(r->C, tkc_Local);
    memset(l, 0, sizeof *l);
    l->name = n;
    l->pos = pos;
    l->flags = (uint16_t)flags;
    l->func = r->fn;
    l->depth = r->depth;
    l->id = ++r->nlocals;
    l->reg = -1;
    return l;
}

TKC_NORETURN static void redeclared(R *r, tkc_Name *n, uint32_t pos, const tkc_Local *old)
{
    uint32_t line, col;
    tkc_where(r->C, old->pos, &line, &col);
    ERR(r, E1099, pos, "'%s' is already declared at line %u", n->data, (unsigned)line);
}

static tkc_Local *declare(R *r, tkc_Bind *b, int flags)
{
    tkc_Local *old, *l;
    if (r->queries) rqueries(r, TKC_ANN_BIND, b->pos);
    if (b->name == NULL)
        return NULL;
    old = b->name->bound;
    if (old && old->depth == r->depth && old->func == r->fn)
        redeclared(r, b->name, b->pos, old);
    l = newlocal(r, b->name, b->pos, flags);
    bindlocal(r, l);
    b->local = l;
    return l;
}

static int atmodule(const R *r)
{
    return r->fn == r->main && r->depth == r->moddepth;
}

/* ---- References. ---- */

static uint32_t upindex(R *r, tkc_Func *f, tkc_Local *l)
{
    uint32_t i;
    for (i = 0; i < f->nupvals; i++)
        if (f->upvals[i] == l)
            return i;
    if (f->parent != l->func)
        upindex(r, f->parent, l);
    if (f->nupvals == f->upcap) {
        uint32_t n = f->upcap ? f->upcap * 2 : 4;
        tkc_Local **v = (tkc_Local **)tkc_arena(r->C, n * sizeof(tkc_Local *));
        if (f->nupvals)
            memcpy(v, f->upvals, f->nupvals * sizeof(tkc_Local *));
        f->upvals = v;
        f->upcap = n;
    }
    if (f->nupvals == 255)
        ERR(r, E1100, f->pos, "too many upvalues");
    f->upvals[f->nupvals] = l;
    return f->nupvals++;
}

/* Binds e to l, as a local or an upvalue of the current function. */
static void bindname(R *r, tkc_EName *e, tkc_Local *l)
{
    e->local = l;
    if (r->typequery) {
        e->h.res = TKC_RQUERY;
    } else if (l->func == r->fn) {
        e->h.res = TKC_RLOCAL;
    } else {
        l->flags |= TKC_LF_CAPTURED;
        if ((l->flags & (TKC_LF_MODULE | TKC_LF_DECLARED)) == TKC_LF_MODULE)
            l->flags |= TKC_LF_EARLY;
        e->h.res = TKC_RUPVAL;
        e->upidx = upindex(r, r->fn, l);
    }
}

static tkc_Node *refer(R *r, tkc_Local *l, uint32_t pos)
{
    tkc_EName *e = tkc_new(r->C, tkc_EName);
    memset(e, 0, sizeof *e);
    e->h.kind = TKC_ENAME;
    e->h.pos = pos;
    e->name = l->name;
    bindname(r, e, l);
    return &e->h;
}

static tkc_Node *field(R *r, tkc_Node *obj, tkc_Name *n, uint32_t pos)
{
    tkc_EField *f = tkc_new(r->C, tkc_EField);
    memset(f, 0, sizeof *f);
    f->h.kind = TKC_EFIELD;
    f->h.pos = pos;
    f->obj = obj;
    f->name = n;
    return &f->h;
}

static tkc_Node *strnode(R *r, tkc_Name *s, uint32_t pos)
{
    tkc_EString *e = tkc_new(r->C, tkc_EString);
    memset(e, 0, sizeof *e);
    e->h.kind = TKC_ESTRING;
    e->h.pos = pos;
    e->s = s;
    return &e->h;
}

/* ---- Nodes the resolver makes for types (docs/language/types.md). ---- */

static tkc_Name *iname(R *r, const char *s)
{
    return tkc_intern(r->C, s, strlen(s));
}

static tkc_Node *mknode(R *r, int kind, uint32_t pos, size_t size)
{
    tkc_Node *n = (tkc_Node *)tkc_arena(r->C, size);
    memset(n, 0, size);
    n->kind = (uint8_t)kind;
    n->pos = pos;
    return n;
}

/* An unresolved name. */
static tkc_Node *mkname(R *r, tkc_Name *n, uint32_t pos)
{
    tkc_EName *e = (tkc_EName *)(void *)mknode(r, TKC_ENAME, pos, sizeof(tkc_EName));
    e->name = n;
    return &e->h;
}

static tkc_Node *mkunary(R *r, int kind, tkc_Node *x, uint32_t pos)
{
    tkc_EUnary *u = (tkc_EUnary *)(void *)mknode(r, kind, pos, sizeof(tkc_EUnary));
    u->e = x;
    return &u->h;
}

static tkc_Node *mkbinary(R *r, int op, tkc_Node *a, tkc_Node *b, uint32_t pos)
{
    tkc_EBinary *x = (tkc_EBinary *)(void *)mknode(r, TKC_EBINARY, pos, sizeof(tkc_EBinary));
    x->h.op = (uint8_t)op;
    x->l = a;
    x->r = b;
    return &x->h;
}

/* A plain call of fn (in parentheses, so never a method call). */
static tkc_Node *mkcall(R *r, tkc_Node *fn, uint32_t n, tkc_Node *a0, tkc_Node *a1, uint32_t pos)
{
    tkc_ECall *c = (tkc_ECall *)(void *)mknode(r, TKC_ECALL, pos, sizeof(tkc_ECall));
    c->fn = mkunary(r, TKC_EPAREN, fn, pos);
    c->n = n;
    c->args = (tkc_Node **)tkc_arena(r->C, 2 * sizeof(tkc_Node *));
    c->args[0] = a0;
    c->args[1] = a1;
    return &c->h;
}

/* A call of the task library's name (docs/language/concurrency.md): `Task` is the global,
   whatever a local of that name says. args are resolved. */
static tkc_Node *taskcall(R *r, const char *name, uint32_t n, tkc_Node **args, uint32_t pos)
{
    tkc_ECall *c = (tkc_ECall *)(void *)mknode(r, TKC_ECALL, pos, sizeof(tkc_ECall));
    tkc_Node *lib = mkname(r, iname(r, "Task"), pos);
    lib->res = TKC_RGLOBAL;
    c->fn = name ? field(r, lib, iname(r, name), pos) : lib;
    c->h.res = TKC_CPLAIN;
    c->n = n;
    c->args = args;
    return &c->h;
}

static tkc_Node *mkstmt(R *r, tkc_Node *e)
{
    tkc_SExpr *x = (tkc_SExpr *)(void *)mknode(r, TKC_SEXPR, e->pos, sizeof(tkc_SExpr));
    x->e = e;
    return &x->h;
}

static tkc_Node *mkassign(R *r, tkc_Node *t, tkc_Node *v)
{
    tkc_SAssign *x = (tkc_SAssign *)(void *)mknode(r, TKC_SASSIGN, t->pos, sizeof(tkc_SAssign));
    x->nt = x->nv = 1;
    x->targets = (tkc_Node **)tkc_arena(r->C, 2 * sizeof(tkc_Node *));
    x->vals = x->targets + 1;
    x->targets[0] = t;
    x->vals[0] = v;
    return &x->h;
}

/* let name = v */
static tkc_Node *mklet(R *r, tkc_Name *name, tkc_Node *v)
{
    tkc_SLocal *x = (tkc_SLocal *)(void *)mknode(r, TKC_SLOCAL, v->pos, sizeof(tkc_SLocal));
    x->h.op = TKC_BIND_LET;
    x->nt = x->nv = 1;
    x->targets = (tkc_Bind *)tkc_arena(r->C, sizeof(tkc_Bind));
    memset(x->targets, 0, sizeof(tkc_Bind));
    x->targets[0].name = name;
    x->targets[0].pos = v->pos;
    x->vals = (tkc_Node **)tkc_arena(r->C, sizeof(tkc_Node *));
    x->vals[0] = v;
    return &x->h;
}

/* A block of the statements pushed since base. */
static tkc_Node *mkblock(R *r, int kind, uint32_t base, uint32_t pos)
{
    tkc_EList *l = (tkc_EList *)(void *)mknode(r, kind, pos, sizeof(tkc_EList));
    l->n = r->C->stktop - base;
    l->items = (tkc_Node **)tkc_collect(r->C, base);
    return &l->h;
}

static tkc_Node *mkreturn(R *r, tkc_Node *v)
{
    uint32_t base = r->C->stktop;
    tkc_push(r->C, v);
    return mkblock(r, TKC_SRETURN, base, v->pos);
}

/* if c { body }, or if let bind = c { body } when bind is set. */
static tkc_Node *mkif(R *r, tkc_Node *c, tkc_Name *bind, tkc_Node *body)
{
    tkc_SIf *x = (tkc_SIf *)(void *)mknode(r, TKC_SIF, c->pos, sizeof(tkc_SIf));
    x->n = 1;
    x->conds = (tkc_Cond *)tkc_arena(r->C, sizeof(tkc_Cond));
    x->conds[0].e = c;
    x->conds[0].bind = NULL;
    if (bind) {
        tkc_Bind *b = (tkc_Bind *)tkc_arena(r->C, sizeof(tkc_Bind));
        memset(b, 0, sizeof *b);
        b->name = bind;
        b->pos = c->pos;
        x->conds[0].bind = b;
    }
    x->body = body;
    return &x->h;
}

static tkc_Func *mkfunc(R *r, uint32_t pos, tkc_Name *name, int flags, uint32_t np, tkc_Name **pn, tkc_Node *body)
{
    tkc_Func *f = tkc_new(r->C, tkc_Func);
    uint32_t i;
    memset(f, 0, sizeof *f);
    f->pos = pos;
    f->flags = (uint16_t)flags;
    f->name = name;
    f->nparams = (uint16_t)np;
    f->params = (tkc_Param *)tkc_arena(r->C, (np ? np : 1) * sizeof(tkc_Param));
    memset(f->params, 0, (np ? np : 1) * sizeof(tkc_Param));
    for (i = 0; i < np; i++) {
        f->params[i].b.name = pn[i];
        f->params[i].b.pos = pos;
    }
    f->body = body;
    return f;
}

static int descends(const tkc_TypeInfo *t, const tkc_TypeInfo *anc)
{
    for (; t; t = t->parent)
        if (t == anc)
            return 1;
    return 0;
}

static int isstaticmember(const tkc_Member *m)
{
    return (m->flags & TKC_MF_STATIC) || m->kind == TKC_MCASE;
}

/* The member a bare name refers to in the current context
   (docs/language/variables.md), or NULL. */
static tkc_Member *visiblemember(R *r, tkc_Name *n)
{
    tkc_Member *m = (tkc_Member *)n->member;
    tkc_Local *l = n->bound;
    if (m == NULL || r->type == NULL || !descends(r->type, m->owner))
        return NULL;
    if (l && l->depth >= r->methoddepth)
        return NULL; /* a local of the method wins */
    return isstaticmember(m) == !!r->staticctx ? m : NULL;
}

static tkc_Node *caseval(R *r, tkc_Member *m, uint32_t pos)
{
    /* A raw value is already a literal. */
    tkc_Node *v = m->value ? m->value : strnode(r, m->name, pos);
    if (r->C->ontype && literal(v)) {
        tkc_ECaseVal *c = tkc_new(r->C, tkc_ECaseVal);
        memset(c, 0, sizeof *c);
        memcpy(c, v, v->kind == TKC_ENUMBER ? sizeof(tkc_ENumber) : v->kind == TKC_EINTEGER
                     ? sizeof(tkc_EInteger) : v->kind == TKC_ESTRING ? sizeof(tkc_EString) : sizeof(tkc_Node));
        c->u.h.pos = pos;
        c->u.h.flags |= TKC_NF_CASEVAL;
        c->m = m;
        return &c->u.h;
    }
    return v;
}

/* Type.name for a static of the current type. */
static tkc_Node *staticref(R *r, tkc_Member *m, uint32_t pos)
{
    if (m->kind == TKC_MCASE && m->nassoc == 0)
        return caseval(r, m, pos);
    return field(r, refer(r, m->owner->local, pos), m->name, pos);
}

static tkc_Node *rname(R *r, tkc_EName *e, int assign)
{
    tkc_Name *n = e->name;
    tkc_Local *l;
    tkc_Member *m;
    int typeuse = r->typeuse, awaiting = r->awaiting;
    r->typeuse = 0;
    r->awaiting = 0;

    if (n->data[0] == '$') {
        /* $0, $1: parameters of the innermost closure (docs/language/functions.md). */
        tkc_Func *f = r->fn;
        uint32_t k = (uint32_t)atoi(n->data + 1), i;
        if (!(f->flags & TKC_FF_CLOSURE) || (f->nparams > 0 && !(f->flags & TKC_FF_DOLLAR)))
            ERR(r, E1101, e->h.pos, "'%s' can only be used in a closure without explicit parameters", n->data);
        if (k >= f->nparams) {
            tkc_Param *v = (tkc_Param *)tkc_arena(r->C, (k + 1) * sizeof(tkc_Param));
            if (f->nparams)
                memcpy(v, f->params, f->nparams * sizeof(tkc_Param));
            for (i = f->nparams; i <= k; i++) {
                char buf[24]; /* "$65535" fits in 8; 24 so GCC sees room for a long compare */
                memset(&v[i], 0, sizeof v[i]);
                snprintf(buf, sizeof buf, "$%u", (unsigned)i);
                v[i].b.name = tkc_intern(r->C, buf, strlen(buf));
                v[i].b.pos = e->h.pos;
                v[i].b.local = newlocal(r, v[i].b.name, e->h.pos, TKC_LF_PARAM | TKC_LF_LET);
            }
            f->params = v;
            f->nparams = (uint16_t)(k + 1);
            f->flags |= TKC_FF_DOLLAR;
        }
        l = f->params[k].b.local;
        if (assign)
            ERR(r, E1102, e->h.pos, "cannot assign to '%s'", n->data);
        bindname(r, e, l);
        return &e->h;
    }

    m = visiblemember(r, n);
    if (m) {
        if (m->kind == TKC_MPROP && assign && (m->flags & TKC_MF_LET) && !r->ininit)
            ERR(r, E1103, e->h.pos, "cannot assign to '%s': it is a let property", n->data);
        if (isstaticmember(m))
            return staticref(r, m, e->h.pos);
        return field(r, refer(r, NM(r, SELF)->bound, e->h.pos), n, e->h.pos);
    }

    l = n->bound;
    if (l == NULL) {
        const char *const *im;
        for (im = r->C->repl ? r->C->plainnames : NULL; im && *im; im++) {
            const char *dot = strchr(*im, '.');
            if (dot && strcmp(dot + 1, n->data) == 0) {
                tkc_ESelected *a;
                if (assign)
                    ERR(r, E1104, e->h.pos, "cannot assign to '%s': it is a module import", n->data);
                a = tkc_new(r->C, tkc_ESelected);
                memset(a, 0, sizeof *a);
                e->name = replroot(r, *im, (size_t)(dot - *im));
                e->name->flags |= TKC_NF_LIB | TKC_NF_MUTABLE;
                e->h.res = TKC_RGLOBAL;
                a->field.h.kind = TKC_EFIELD;
                a->field.h.flags = TKC_NF_SELECT;
                a->field.h.pos = e->h.pos;
                a->field.obj = &e->h;
                a->field.name = n;
                return &a->field.h;
            }
        }
        if (n == NM(r, SELF))
            ERR(r, E1105, e->h.pos, "self is only available in methods");
        e->h.res = TKC_RGLOBAL;
        return &e->h;
    }
    if ((l->flags & TKC_LF_PROTOCOL) && !r->typequery)
        ERR(r, E1106, e->h.pos, "protocol '%s' cannot be used as a value", n->data);
    if ((l->flags & TKC_LF_MODULE) && !(l->flags & TKC_LF_DECLARED) &&
        r->fn == r->main && !r->typequery)
        ERR(r, E1107, e->h.pos, "'%s' is used before its declaration", n->data);
    if (assign) {
        if ((l->flags & (TKC_LF_LET | TKC_LF_TYPE | TKC_LF_FUNC | TKC_LF_IMPORT)) && !(r->C->ontype && setsself(r, l))) {
            if ((l->flags & TKC_LF_SELF) && r->type && r->type->is_value && !r->inmutating)
                ERR(r, E1184, e->h.pos, "cannot change self: the method is not mutating");
            ERR(r, E1108, e->h.pos, "cannot assign to '%s': it is a %s", n->data,
                (l->flags & TKC_LF_TYPE) ? "type" : (l->flags & TKC_LF_FUNC) ? "func"
                : (l->flags & TKC_LF_IMPORT) ? "module import" : "let constant");
        }
        l->flags |= TKC_LF_ASSIGNED;
    }
    if (l->flags & TKC_LF_GLOBAL) {
        e->h.res = TKC_RGLOBAL;
        return &e->h;
    }
    if ((l->flags & TKC_LF_TYPE) && !typeuse && !r->typequery)
        l->type->escapes = 1; /* it may be called through its metatable */
    if ((l->flags & TKC_LF_ASYNC) && !awaiting)
        ERR(r, E1005, e->h.pos, "'%s' is an async let: read it with await", n->data);
    if ((l->flags & TKC_LF_IMPORT) && l->value.import) {
        tkc_SImport *import = l->value.import;
        if (!import->module) {
            tkc_ESelectedName *a = tkc_new(r->C, tkc_ESelectedName);
            memset(a, 0, sizeof *a);
            a->name = *e;
            bindname(r, &a->name, import->root);
            a->name.h.flags |= TKC_NF_SELECT;
            a->alias = l;
            return &a->name.h;
        }
        {
            /* EName and ESelected have the same size on both pointer widths.
               Reuse the parsed name instead of leaving an unused arena node. */
            uint32_t pos = e->h.pos;
            tkc_Node *obj = refer(r, import->root, pos);
            tkc_ESelected *a = (tkc_ESelected *)(void *)e;
            memset(a, 0, sizeof *a);
            a->field.h.kind = TKC_EFIELD;
            a->field.h.flags = TKC_NF_SELECT;
            a->field.h.pos = pos;
            a->field.obj = obj;
            a->field.name = import->b.name;
            a->alias = l;
            return &a->field.h;
        }
    }
    bindname(r, e, l);
    return &e->h;
}

/* Resolves e, a constructor call's callee, a field's object or a type in
   `is`: a type named there is read, not used as a value. */
static tkc_Node *rtypeuse(R *r, tkc_Node *e)
{
    if (e->kind == TKC_ENAME)
        r->typeuse = 1;
    return rexpr(r, e);
}

/* ---- Implicit members (docs/language/types.md). ---- */

static tkc_TypeInfo *typenamed(tkc_Name *tn)
{
    tkc_Local *l = tn ? tn->bound : NULL;
    return l && (l->flags & TKC_LF_TYPE) ? l->type : NULL;
}

static tkc_Member *findmember(const tkc_TypeInfo *t, tkc_Name *n, int statics)
{
    for (; t; t = t->parent) {
        tkc_MemberLink *k;
        for (k = t->mems; k; k = k->next)
            if (k->m->name == n && k->m->kind != TKC_MINIT && k->m->kind != TKC_MOP &&
                k->m->kind != TKC_MSUBSCRIPT && k->m->kind != TKC_MDEINIT &&
                isstaticmember(k->m) == statics)
                return k->m;
    }
    return NULL;
}

/* .name, or .name(args) when call is set, with the expected type t
   (NULL when unknown). */
static tkc_Node *rmember(R *r, tkc_EField *e, tkc_ECall *call, tkc_TypeInfo *t)
{
    tkc_Member *m = t ? findmember(t, e->name, 1) : NULL;
    if (t && m == NULL)
        ERR(r, E1109, e->h.pos, "type '%s' has no static member or case '%s'", t->name->data, e->name->data);
    if (m && m->kind != TKC_MCASE) {
        tkc_Node *f = field(r, refer(r, t->local, e->h.pos), e->name, e->h.pos);
        if (call)
            call->h.res = TKC_CPLAIN;
        return f;
    }
    if (m && call == NULL && m->nassoc > 0)
        ERR(r, E1110, e->h.pos, "case '%s' needs its associated values", e->name->data);
    if (m && call && m->nassoc == 0)
        ERR(r, E1111, e->h.pos, "case '%s' has no associated values", e->name->data);
    if (call) {
        /* ["circle", 2]: the case value table (docs/language/types.md), with the
           enum as its metatable when it is known (docs/language/types.md). */
        call->h.res = TKC_CCASE;
        call->type = t;
        e->obj = t && t->local ? refer(r, t->local, e->h.pos) : NULL;
        return &e->h;
    }
    return m ? caseval(r, m, e->h.pos) : strnode(r, e->name, e->h.pos);
}

/* An expression whose expected type may be known. */
static tkc_Node *rexpect(R *r, tkc_Node *e, tkc_Name *tname)
{
    tkc_TypeInfo *t = typenamed(tname);
    if (t && e->kind == TKC_EMEMBER)
        return rmember(r, (tkc_EField *)(void *)e, NULL, t);
    if (t && e->kind == TKC_ECALL && ((tkc_ECall *)(void *)e)->fn->kind == TKC_EMEMBER) {
        tkc_ECall *c = (tkc_ECall *)(void *)e;
        uint32_t i;
        c->fn = rmember(r, (tkc_EField *)(void *)c->fn, c, t);
        for (i = 0; i < c->n; i++)
            c->args[i] = rexpr(r, c->args[i]);
        return e;
    }
    return rexpr(r, e);
}

/* ---- Calls (docs/language/types.md). ---- */

/* Expected types of a callee's parameters, when the compiler sees its
   declaration: f is the function, skip the parameters before the first
   argument. */
static void rargs(R *r, tkc_ECall *c, tkc_Func *f, uint32_t skip)
{
    uint32_t i;
    for (i = 0; i < c->n; i++) {
        tkc_Name *tn = NULL;
        if (f && i + skip < f->nparams)
            tn = f->params[i + skip].b.tname;
        c->args[i] = rexpect(r, c->args[i], tn);
        if (!nostructtype(tn))
            c->args[i] = wrap_struct_copy(r, c->args[i], c->args[i]->pos);
    }
}

/* Type(x: ...) without an init: labels name stored properties. */
static void rctor(R *r, tkc_ECall *c, tkc_TypeInfo *t)
{
    tkc_Member *init = NULL;
    uint32_t i, j;
    tkc_MemberLink *k;
    c->h.res = TKC_CCTOR;
    c->type = t;
    if (t->kind == TKC_TENUM)
        ERR(r, E1112, c->h.pos, "enum '%s' has no initializer", t->name->data);
    (void)k;
    init = findinit(t);
    if (init) {
        rargs(r, c, init->f, 1);
        return;
    }
    if (runtimeparent(t)) {
        /* The init of a parent from elsewhere (docs/language/types.md). */
        rargs(r, c, NULL, 0);
        return;
    }
    for (i = 0; i < c->n; i++) {
        tkc_Name *label = c->labels ? c->labels[i] : NULL;
        tkc_Member *f = NULL;
        if (label == NULL)
            ERR(r, E1113, c->args[i]->pos, "arguments of the memberwise initializer of '%s' need labels", t->name->data);
        for (j = 0; j < t->nfields; j++)
            if (t->fields[j]->name == label)
                f = t->fields[j];
        if (f == NULL)
            ERR(r, E1114, c->args[i]->pos, "'%s' has no stored property '%s'", t->name->data, label->data);
        for (j = 0; j < i; j++)
            if (c->labels[j] == label)
                ERR(r, E1115, c->args[i]->pos, "property '%s' is set twice", label->data);
        c->args[i] = rexpect(r, c->args[i], f->tname);
        if (!nostructtype(f->tname))
            c->args[i] = wrap_struct_copy(r, c->args[i], c->args[i]->pos);
    }
}

/* f names a namespace's module, so calls through it are plain: a selection
   import Store.Money, or Store.Money after import Store
   (docs/language/modules.md#sub-modules). */
static int submodulefield(R *r, const tkc_EField *f)
{
    const tkc_EName *root;
    if ((f->h.flags & TKC_NF_SELECT) && ((const tkc_ESelected *)(const void *)f)->alias) {
        const tkc_Local *l = ((const tkc_ESelected *)(const void *)f)->alias;
        return l->value.import && l->value.import->submodule;
    }
    if (r->C->submodule == NULL || f->obj == NULL || f->obj->kind != TKC_ENAME)
        return 0;
    root = (const tkc_EName *)(const void *)f->obj;
    return root->local && (root->local->flags & TKC_LF_IMPORT) &&
           r->C->submodule(r->C->submoduleud, root->name->data, f->name->data);
}

static tkc_Node *rcall(R *r, tkc_ECall *c)
{
    tkc_Node *fn = c->fn;
    uint32_t i;

    /* Task { }: the closure is an async context (docs/language/concurrency.md). */
    if (fn->kind == TKC_ENAME && ((tkc_EName *)(void *)fn)->name == NM(r, TASK) &&
        NM(r, TASK)->bound == NULL && visiblemember(r, NM(r, TASK)) == NULL)
        for (i = 0; i < c->n; i++)
            if (c->args[i]->kind == TKC_EFUNC)
                ((tkc_EFunc *)(void *)c->args[i])->f->flags |= TKC_FF_TASKBODY;

    switch (fn->kind) {
    case TKC_ENAME: {
        tkc_Local *l;
        tkc_Name *name = ((tkc_EName *)(void *)fn)->name;
        c->fn = rtypeuse(r, fn);
        if (c->fn->kind == TKC_EFIELD) {
            /* A method of self called by its bare name, or a static. */
            tkc_Member *m = visiblemember(r, name);
            checkmutating(r, ((tkc_EField *)(void *)c->fn)->obj, name, fn->pos);
            c->h.res = (c->fn->flags & TKC_NF_SELECT) || (m && isstaticmember(m)) ? TKC_CPLAIN : TKC_CMETHOD;
            rargs(r, c, m && m->f ? m->f : NULL, m && !isstaticmember(m) ? 1 : 0);
            return &c->h;
        }
        if (c->fn->kind != TKC_ENAME) {
            c->h.res = TKC_CPLAIN;
            rargs(r, c, NULL, 0);
            return &c->h;
        }
        if (c->fn->res == TKC_RGLOBAL && c->labels && c->labels[0] &&
            (name == NM(r, INT) || name == NM(r, DOUBLE) || name == NM(r, STRING) || name == NM(r, BUFFER))) {
            /* Int(exactly: x) is Int.exactly(x): the first label names a
               static member (docs/language/functions.md#labeled-initializers). */
            c->fn = field(r, c->fn, c->labels[0], fn->pos);
            c->labels[0] = NULL;
            c->h.res = TKC_CPLAIN;
            c->h.flags |= TKC_NF_INORDER;
            rargs(r, c, NULL, 0);
            return &c->h;
        }
        l = ((tkc_EName *)(void *)c->fn)->local;
        if (l && (l->flags & TKC_LF_TYPE)) {
            rctor(r, c, l->type);
            return &c->h;
        }
        c->h.res = TKC_CPLAIN;
        rargs(r, c, l && (l->flags & TKC_LF_FUNC) ? l->decl : NULL, 0);
        return &c->h;
    }
    case TKC_EFIELD: {
        tkc_EField *f = (tkc_EField *)(void *)fn;
        tkc_Node *obj;
        f->obj = obj = rtypeuse(r, f->obj);
        c->h.res = TKC_CMETHOD;
        checkmutating(r, obj, f->name, f->h.pos);
        if (obj->kind == TKC_EFIELD && submodulefield(r, (const tkc_EField *)(const void *)obj)) {
            c->h.res = TKC_CPLAIN;
        } else if (obj->kind == TKC_ENAME) {
            tkc_EName *on = (tkc_EName *)(void *)obj;
            tkc_Local *l = on->local;
            if (obj->res == TKC_RGLOBAL && (on->name->flags & TKC_NF_LIB)) {
                c->h.res = TKC_CPLAIN;
            } else if (l && (l->flags & TKC_LF_TYPE)) {
                tkc_Member *m = findmember(l->type, f->name, 1);
                c->h.res = TKC_CPLAIN;
                if (m && m->kind == TKC_MCASE) {
                    if (m->nassoc == 0)
                        ERR(r, E1111, f->h.pos, "case '%s' has no associated values", f->name->data);
                    c->h.res = TKC_CCASE;
                    c->type = l->type;
                    c->fn = &f->h;
                    f->h.kind = TKC_EMEMBER; /* obj stays the enum, its metatable (docs/language/types.md) */
                }
                rargs(r, c, m && m->f ? m->f : NULL, 0);
                return &c->h;
            } else if (l && (l->flags & TKC_LF_IMPORT)) {
                c->h.res = TKC_CPLAIN;
            } else if (l && (l->flags & TKC_LF_FIELDS)) {
                tkc_FieldFunc *ff;
                for (ff = (tkc_FieldFunc *)f->name->fields; ff; ff = ff->next)
                    if (ff->table == l && !ff->method) {
                        /* Plain if l is never reassigned; known at the
                           end of the module (docs/language/types.md). */
                        Pending *pd = tkc_new(r->C, Pending);
                        pd->call = c;
                        pd->local = l;
                        pd->next = r->pending;
                        r->pending = pd;
                        break;
                    }
            }
        }
        rargs(r, c, NULL, 0);
        return &c->h;
    }
    case TKC_ESUPER: {
        /* The parent's function, called with self first. */
        tkc_Node **args = (tkc_Node **)tkc_arena(r->C, (c->n + 1) * sizeof(tkc_Node *));
        c->fn = rexpr(r, fn);
        c->h.res = TKC_CSUPER;
        c->type = r->type ? r->type->parent : NULL;
        rargs(r, c, NULL, 0);
        args[0] = refer(r, NM(r, SELF)->bound, c->h.pos);
        if (c->n)
            memcpy(args + 1, c->args, c->n * sizeof(tkc_Node *));
        c->args = args;
        if (c->labels) {
            tkc_Name **lb = (tkc_Name **)tkc_arena(r->C, (c->n + 1) * sizeof(tkc_Name *));
            lb[0] = NULL;
            memcpy(lb + 1, c->labels, c->n * sizeof(tkc_Name *));
            c->labels = lb;
        }
        c->n++;
        return &c->h;
    }
    case TKC_EMEMBER:
        c->fn = rmember(r, (tkc_EField *)(void *)fn, c, NULL);
        rargs(r, c, NULL, 0);
        return &c->h;
    default:
        c->fn = rexpr(r, fn);
        c->h.res = TKC_CPLAIN;
        rargs(r, c, NULL, 0);
        return &c->h;
    }
}

/* ---- Expressions. ---- */

/* await followed by a call, possibly after try: the call itself. */
static int awaitcall(const tkc_Node *e)
{
    while (e->kind == TKC_EUNARY && (e->op == TKC_UTRY || e->op == TKC_UTRYQ))
        e = ((const tkc_EUnary *)(const void *)e)->e;
    return e->kind == TKC_ECALL;
}

static int asyncctx(const R *r)
{
    return (r->fn->flags & (TKC_FF_ASYNC | TKC_FF_TASKBODY)) != 0;
}

static void rtype_is(R *r, tkc_EType *t)
{
    tkc_Node *p = t->path;
    if (p->kind == TKC_ENAME) {
        tkc_Name *n = ((tkc_EName *)(void *)p)->name;
        if (n->btype && n->bound == NULL && visiblemember(r, n) == NULL) {
            t->h.op = n->btype; /* a type-tag test (docs/language/types.md) */
            return;
        }
    }
    t->path = rtypeuse(r, p);
}

static TKC_NOINLINE void rlist(R *r, tkc_EList *l)
{
    uint32_t i;
    for (i = 0; i < l->n; i++)
        l->items[i] = rexpr(r, l->items[i]);
}

static tkc_Node *rexpr(R *r, tkc_Node *e)
{
    uint32_t i;
    switch (e->kind) {
    case TKC_ENIL: case TKC_ETRUE: case TKC_EFALSE: case TKC_ENUMBER:
    case TKC_EINTEGER: case TKC_ESTRING:
        return e;
    case TKC_EVARARG:
        if (!(r->fn->flags & TKC_FF_VARARG))
            ERR(r, E1116, e->pos, "'...' can only be used in a function with a '...' parameter");
        return e;
    case TKC_EINTERP:
        rlist(r, (tkc_EList *)(void *)e);
        return e;
    case TKC_ENAME:
        return rname(r, (tkc_EName *)(void *)e, 0);
    case TKC_EFIELD: {
        tkc_EField *f = (tkc_EField *)(void *)e;
        f->obj = rtypeuse(r, f->obj);
        if (f->obj->kind == TKC_ENAME && ((tkc_EName *)(void *)f->obj)->local &&
            (((tkc_EName *)(void *)f->obj)->local->flags & TKC_LF_TYPE)) {
            /* Type.case folds to the case value (docs/language/types.md). */
            tkc_TypeInfo *t = ((tkc_EName *)(void *)f->obj)->local->type;
            tkc_Member *m = findmember(t, f->name, 1);
            if (m && m->kind == TKC_MCASE) {
                if (m->nassoc > 0)
                    ERR(r, E1110, e->pos, "case '%s' needs its associated values", f->name->data);
                return caseval(r, m, e->pos);
            }
        }
        return e;
    }
    case TKC_ESUPER: {
        tkc_EField *f = (tkc_EField *)(void *)e;
        if (r->type == NULL || r->staticctx || NM(r, SELF)->bound == NULL)
            ERR(r, E1117, e->pos, "super is only available in class methods");
        if (r->type->kind != TKC_TCLASS || (r->type->parent == NULL && r->type->parentexpr == NULL))
            ERR(r, E1118, e->pos, "'%s' has no parent class", r->type->name->data);
        /* The parent type: known, or the type's __super
           (docs/language/types.md); super.init is its __init. */
        if (r->type->parent)
            f->obj = refer(r, r->type->parent->local, e->pos);
        else
            f->obj = field(r, refer(r, r->type->local, e->pos), iname(r, "__super"), e->pos);
        if (f->name == NM(r, INIT))
            f->name = iname(r, "__init");
        else if (f->name == NM(r, DEINIT))
            f->name = iname(r, "__deinit");
        return e;
    }
    case TKC_EOBJ: {
        tkc_EObj *o = (tkc_EObj *)(void *)e;
        o->meta = rexpr(r, o->meta);
        return e;
    }
    case TKC_EMEMBER:
        return rmember(r, (tkc_EField *)(void *)e, NULL, NULL);
    case TKC_EINDEX: {
        tkc_EIndex *x = (tkc_EIndex *)(void *)e;
        x->obj = rtypeuse(r, x->obj);
        x->key = rexpr(r, x->key);
        return e;
    }
    case TKC_ECALL:
        return rcall(r, (tkc_ECall *)(void *)e);
    case TKC_EUNARY: {
        tkc_EUnary *u = (tkc_EUnary *)(void *)e;
        if (u->h.op == TKC_UAWAIT) {
            tkc_Node **args;
            uint32_t n = 1;
            if (!asyncctx(r))
                ERR(r, E1119, e->pos, "'await' is only allowed in an async function or closure");
            if (awaitcall(u->e)) {
                /* await f(x) is the call itself (docs/language/concurrency.md). */
                u->e = rexpr(r, u->e);
                return e;
            }
            /* await t, await (a, b): Task.await(...). */
            if (u->e->kind == TKC_ETUPLE) {
                tkc_EList *t = (tkc_EList *)(void *)u->e;
                n = t->n;
                args = t->items;
            } else {
                args = (tkc_Node **)tkc_arena(r->C, sizeof(tkc_Node *));
                args[0] = u->e;
            }
            for (i = 0; i < n; i++) {
                r->awaiting = args[i]->kind == TKC_ENAME;
                args[i] = rexpr(r, args[i]);
            }
            return taskcall(r, "await", n, args, e->pos);
        }
        u->e = rexpr(r, u->e);
        return e;
    }
    case TKC_EBINARY: {
        tkc_EBinary *b = (tkc_EBinary *)(void *)e;
        b->l = rexpr(r, b->l);
        b->r = rexpr(r, b->r);
        return e;
    }
    case TKC_EIS: {
        tkc_EIs *is = (tkc_EIs *)(void *)e;
        is->e = rexpr(r, is->e);
        rtype_is(r, (tkc_EType *)(void *)is->type);
        return e;
    }
    case TKC_EPAREN: {
        tkc_EUnary *u = (tkc_EUnary *)(void *)e;
        if (r->queries && (e->flags & TKC_NF_CAST)) rqueries(r, TKC_ANN_CAST, e->pos);
        u->e = rexpr(r, u->e);
        return e;
    }
    case TKC_ETUPLE:
        ERR(r, E1120, e->pos, "multiple values in parentheses are allowed only after return and await");
    case TKC_ETERNARY: {
        tkc_ETernary *t = (tkc_ETernary *)(void *)e;
        t->c = rexpr(r, t->c);
        t->a = rexpr(r, t->a);
        t->b = rexpr(r, t->b);
        return e;
    }
    case TKC_EARRAY: {
        tkc_EList *l = (tkc_EList *)(void *)e;
        rlist(r, l);
        for (i = 0; i < l->n; i++)
            l->items[i] = wrap_struct_copy(r, l->items[i], l->items[i]->pos);
        return e;
    }
    case TKC_ETABLE: {
        tkc_ETable *t = (tkc_ETable *)(void *)e;
        for (i = 0; i < t->n; i++) {
            if (!(t->keys[i]->flags & TKC_NF_FIELDKEY))
                t->keys[i] = rexpr(r, t->keys[i]);
            t->vals[i] = rexpr(r, t->vals[i]);
            t->vals[i] = wrap_struct_copy(r, t->vals[i], t->vals[i]->pos);
        }
        return e;
    }
    case TKC_EFUNC:
        rfunc(r, ((tkc_EFunc *)(void *)e)->f);
        return e;
    default:
        ERR(r, E1121, e->pos, "unexpected node");
    }
}

/* ---- Functions. ---- */

/* ---- Runtime contract desugaring (--check-contracts). ---- */

static tkc_Node *cloneexpr(R *r, tkc_Node *e)
{
    uint32_t i;
    if (e == NULL) return NULL;
    switch (e->kind) {
    case TKC_ENIL: case TKC_ETRUE: case TKC_EFALSE: case TKC_EVARARG: {
        tkc_Node *c = mknode(r, e->kind, e->pos, sizeof(tkc_Node));
        *c = *e;
        return c;
    }
    case TKC_ENUMBER: {
        tkc_ENumber *c = (tkc_ENumber *)(void *)mknode(r, e->kind, e->pos, sizeof(tkc_ENumber));
        *c = *(tkc_ENumber *)(void *)e;
        return &c->h;
    }
    case TKC_EINTEGER: {
        tkc_EInteger *c = (tkc_EInteger *)(void *)mknode(r, e->kind, e->pos, sizeof(tkc_EInteger));
        *c = *(tkc_EInteger *)(void *)e;
        return &c->h;
    }
    case TKC_ESTRING: {
        tkc_EString *c = (tkc_EString *)(void *)mknode(r, e->kind, e->pos, sizeof(tkc_EString));
        *c = *(tkc_EString *)(void *)e;
        return &c->h;
    }
    case TKC_ENAME: {
        tkc_EName *s = (tkc_EName *)(void *)e;
        tkc_EName *c = (tkc_EName *)(void *)mknode(r, TKC_ENAME, e->pos, sizeof(tkc_EName));
        c->h.flags = s->h.flags;
        c->h.op = s->h.op;
        c->name = s->name;
        return &c->h;
    }
    case TKC_EFIELD: {
        tkc_EField *s = (tkc_EField *)(void *)e;
        tkc_EField *c = (tkc_EField *)(void *)mknode(r, TKC_EFIELD, e->pos, sizeof(tkc_EField));
        c->h.flags = s->h.flags;
        c->h.op = s->h.op;
        c->obj = cloneexpr(r, s->obj);
        c->name = s->name;
        return &c->h;
    }
    case TKC_EINDEX: {
        tkc_EIndex *s = (tkc_EIndex *)(void *)e;
        tkc_EIndex *c = (tkc_EIndex *)(void *)mknode(r, TKC_EINDEX, e->pos, sizeof(tkc_EIndex));
        c->h.flags = s->h.flags;
        c->obj = cloneexpr(r, s->obj);
        c->key = cloneexpr(r, s->key);
        return &c->h;
    }
    case TKC_ECALL: {
        tkc_ECall *s = (tkc_ECall *)(void *)e;
        tkc_ECall *c = (tkc_ECall *)(void *)mknode(r, TKC_ECALL, e->pos, sizeof(tkc_ECall));
        c->h.flags = s->h.flags;
        c->fn = cloneexpr(r, s->fn);
        c->n = s->n;
        c->labels = s->labels;
        if (s->n) {
            c->args = (tkc_Node **)tkc_arena(r->C, s->n * sizeof(tkc_Node *));
            for (i = 0; i < s->n; i++)
                c->args[i] = cloneexpr(r, s->args[i]);
        }
        return &c->h;
    }
    case TKC_EUNARY: case TKC_EPAREN: {
        tkc_EUnary *s = (tkc_EUnary *)(void *)e;
        tkc_EUnary *c = (tkc_EUnary *)(void *)mknode(r, e->kind, e->pos, sizeof(tkc_EUnary));
        c->h.flags = s->h.flags;
        c->h.op = s->h.op;
        c->e = cloneexpr(r, s->e);
        return &c->h;
    }
    case TKC_EBINARY: {
        tkc_EBinary *s = (tkc_EBinary *)(void *)e;
        tkc_EBinary *c = (tkc_EBinary *)(void *)mknode(r, TKC_EBINARY, e->pos, sizeof(tkc_EBinary));
        c->h.flags = s->h.flags;
        c->h.op = s->h.op;
        c->l = cloneexpr(r, s->l);
        c->r = cloneexpr(r, s->r);
        return &c->h;
    }
    case TKC_EIS: {
        tkc_EIs *s = (tkc_EIs *)(void *)e;
        tkc_EIs *c = (tkc_EIs *)(void *)mknode(r, TKC_EIS, e->pos, sizeof(tkc_EIs));
        tkc_EType *st = (tkc_EType *)(void *)s->type;
        tkc_EType *ct = (tkc_EType *)(void *)mknode(r, st->h.kind, st->h.pos, sizeof(tkc_EType));
        ct->h.flags = st->h.flags;
        ct->h.op = st->h.op;
        ct->path = cloneexpr(r, st->path);
        c->e = cloneexpr(r, s->e);
        c->type = &ct->h;
        return &c->h;
    }
    case TKC_ETERNARY: {
        tkc_ETernary *s = (tkc_ETernary *)(void *)e;
        tkc_ETernary *c = (tkc_ETernary *)(void *)mknode(r, TKC_ETERNARY, e->pos, sizeof(tkc_ETernary));
        c->c = cloneexpr(r, s->c);
        c->a = cloneexpr(r, s->a);
        c->b = cloneexpr(r, s->b);
        return &c->h;
    }
    default:
        return e;
    }
}

static tkc_Node *mknot(R *r, tkc_Node *x, uint32_t pos)
{
    tkc_EUnary *u = (tkc_EUnary *)(void *)mknode(r, TKC_EUNARY, pos, sizeof(tkc_EUnary));
    u->h.op = TKC_UNOT;
    u->e = x;
    return &u->h;
}

static tkc_Node *mkcontractcheck(R *r, const tkc_Attr *a, const char *msg, int clone)
{
    tkc_Node *cond = clone ? cloneexpr(r, a->cond) : a->cond;
    tkc_Node *check, *thr, *blk;
    uint32_t base;
    if (a->rhs) {
        tkc_Node *rhs = clone ? cloneexpr(r, a->rhs) : a->rhs;
        cond = mkbinary(r, TKC_BOR, mknot(r, cond, a->pos), rhs, a->pos);
    }
    check = mknot(r, cond, a->pos);
    thr = mknode(r, TKC_STHROW, a->pos, sizeof(tkc_SExpr));
    ((tkc_SExpr *)(void *)thr)->e = strnode(r, iname(r, msg), a->pos);
    base = r->C->stktop;
    tkc_push(r->C, thr);
    blk = mkblock(r, TKC_SBLOCK, base, a->pos);
    return mkif(r, check, NULL, blk);
}

static int hascontract(const tkc_Func *f, int kind)
{
    const tkc_Attr *a;
    for (a = f ? f->contracts : NULL; a; a = a->next)
        if (a->kind == kind)
            return 1;
    return 0;
}

static void rfunc(R *r, tkc_Func *f)
{
    tkc_Func *saved = r->fn;
    int loops = r->loops, switches = r->switches;
    uint32_t mark, i, j;
    f->parent = r->fn;
    r->fn = f;
    r->loops = r->switches = 0;
    mark = scopebegin(r);
    if (r->queries) rqueries(r, TKC_ANN_GEN, f->pos);
    for (i = 0; i < f->nparams; i++) {
        tkc_Param *pa = &f->params[i];
        int flags = TKC_LF_PARAM;
        if (pa->b.name == NM(r, SELF) && i == 0 && (f->flags & TKC_FF_METHOD))
            flags |= TKC_LF_SELF | TKC_LF_LET;
        if (pa->b.name == NM(r, UNDERSCORE))
            continue; /* binds nothing, as in Swift */
        for (j = 0; j < i; j++)
            if (f->params[j].b.name == pa->b.name)
                ERR(r, E1122, pa->b.pos, "duplicate parameter '%s'", pa->b.name->data);
        {
            tkc_Local *pl = declare(r, &pa->b, flags);
            if (pl) {
                pl->nostruct = nostructtype(pa->b.tname) ? 2 : 0;
                pl->vtype = resolve_vtype_name(pa->b.tname);
                pl->elem_vtype = resolve_vtype_name(pa->b.elem_tname);
            }
        }
    }
    if (r->queries) rqueries(r, TKC_ANN_RET, f->pos);
    for (i = 0; i < f->nparams; i++)
        if (f->params[i].def)
            f->params[i].def = rexpect(r, f->params[i].def, f->params[i].b.tname);
    if (r->C->check_contracts && f->contracts) {
        tkc_EList *b = (tkc_EList *)(void *)f->body;
        const tkc_Attr *a;
        uint32_t nreq = 0, base;
        for (a = f->contracts; a; a = a->next)
            if (a->kind == TKC_AK_REQUIRES)
                nreq++;
        if (nreq > 0) {
            base = r->C->stktop;
            for (a = f->contracts; a; a = a->next)
                if (a->kind == TKC_AK_REQUIRES)
                    tkc_push(r->C, mkcontractcheck(r, a, "contract violation: @requires failed", 0));
            for (i = 0; i < b->n; i++)
                tkc_push(r->C, b->items[i]);
            b->n = r->C->stktop - base;
            b->items = (tkc_Node **)tkc_collect(r->C, base);
        }
        if (hascontract(f, TKC_AK_ENSURES) && (b->n == 0 || !isexit(b->items[b->n - 1]))) {
            base = r->C->stktop;
            for (i = 0; i < b->n; i++)
                tkc_push(r->C, b->items[i]);
            tkc_push(r->C, mknode(r, TKC_SRETURN, f->pos, sizeof(tkc_EList)));
            b->n = r->C->stktop - base;
            b->items = (tkc_Node **)tkc_collect(r->C, base);
        }
    }
    rblock(r, f->body);
    scopeend(r, mark);
    r->fn = saved;
    r->loops = loops;
    r->switches = switches;
}

/* ---- Types. ---- */

static void addmember(R *r, tkc_TypeInfo *t, tkc_Member *m)
{
    tkc_MemberLink *k = tkc_new(r->C, tkc_MemberLink), **pp;
    tkc_MemberLink *x;
    for (x = t->mems; x; x = x->next)
        if (x->m->name == m->name && x->m->kind != TKC_MOP && m->kind != TKC_MOP)
            ERR(r, E1123, m->pos, "'%s' is already declared in '%s'", m->name->data, t->name->data);
    m->owner = t;
    k->m = m;
    k->next = NULL;
    for (pp = &t->mems; *pp; pp = &(*pp)->next)
        ;
    *pp = k;
}

static tkc_TypeInfo *newtype(R *r, tkc_SType *s)
{
    tkc_TypeInfo *t = tkc_new(r->C, tkc_TypeInfo);
    uint32_t i;
    memset(t, 0, sizeof *t);
    t->name = s->name;
    t->kind = s->h.op;
    t->is_value = s->is_value;
    for (i = 0; i < s->nmem; i++) {
        tkc_Member *m = &s->mems[i];
        if (m->kind == TKC_MINIT && t->hasinit++)
            ERR(r, E1124, m->pos, "a type can have only one init");
        if (m->kind == TKC_MDEINIT) {
            if (t->kind != TKC_TCLASS || t->is_value)
                ERR(r, E1125, m->pos, "only a class can declare deinit");
            if (t->hasdeinit++)
                ERR(r, E1126, m->pos, "a class can have only one deinit");
        }
        if ((m->flags & TKC_MF_OVERRIDE) && (t->kind != TKC_TCLASS || t->is_value))
            ERR(r, E1127, m->pos, "only class methods can override");
        if (m->kind == TKC_MPROP && t->kind == TKC_TENUM && !(m->flags & TKC_MF_STATIC))
            ERR(r, E1128, m->pos, "an enum cannot have stored properties");
        addmember(r, t, m);
    }
    if (t->kind == TKC_TENUM) {
        t->nextenum = r->enums;
        r->enums = t;
    }
    s->info = t;
    return t;
}

/* Parent, layout and override checks, once every type of the scope is
   known. */
static void linktype(R *r, tkc_SType *s)
{
    tkc_TypeInfo *t = s->info, *p;
    uint32_t i;
    for (i = 0; i < s->ninh; i++) {
        tkc_EType *et = (tkc_EType *)(void *)s->inherits[i];
        tkc_Node *path = et->path;
        tkc_Local *l = path->kind == TKC_ENAME ? ((tkc_EName *)(void *)path)->name->bound : NULL;
        if (l && (l->flags & TKC_LF_PROTOCOL))
            continue;
        if (path->kind == TKC_ENAME && ((tkc_EName *)(void *)path)->name->btype && l == NULL) {
            if (t->kind != TKC_TENUM || i != 0)
                ERR(r, E1129, et->h.pos, "'%s' cannot be inherited", ((tkc_EName *)(void *)path)->name->data);
            continue; /* enum raw type */
        }
        if (l && (l->flags & TKC_LF_TYPE)) {
            if (t->kind != TKC_TCLASS || t->is_value || l->type->kind != TKC_TCLASS || l->type->is_value)
                ERR(r, E1130, et->h.pos, "only a class can inherit, and only from a class");
            if (i != 0)
                ERR(r, E1131, et->h.pos, "the parent class must come first");
            t->parent = l->type;
            continue;
        }
        if (t->kind == TKC_TCLASS && !t->is_value && i == 0)
            t->parentexpr = path; /* resolved later, read at runtime */
    }
    for (p = t->parent, i = 0; p; p = p->parent, i++) {
        if (p == t)
            ERR(r, E1132, s->h.pos, "class '%s' inherits from itself", t->name->data);
        if (i >= 512)
            ERR(r, E1132, s->h.pos, "class '%s' inheritance hierarchy is too deep", t->name->data);
    }
}

static void layout(R *r, tkc_TypeInfo *t)
{
    tkc_MemberLink *k;
    uint32_t n = 0, i = 0;
    tkc_TypeInfo *p;
    if (t->fields || t->kind == TKC_TEXTENSION)
        return;
    if (t->parent)
        layout(r, t->parent);
    for (k = t->mems; k; k = k->next)
        if (k->m->kind == TKC_MPROP && !(k->m->flags & TKC_MF_STATIC))
            n++;
    n += t->parent ? t->parent->nfields : 0;
    t->fields = (tkc_Member **)tkc_arena(r->C, (n ? n : 1) * sizeof(tkc_Member *));
    if (t->parent)
        for (; i < t->parent->nfields; i++)
            t->fields[i] = t->parent->fields[i];
    for (k = t->mems; k; k = k->next)
        if (k->m->kind == TKC_MPROP && !(k->m->flags & TKC_MF_STATIC)) {
            if (k->m->value && literal(k->m->value))
                k->m->flags |= TKC_MF_CONSTDEF; /* kept in the field template */
            if (t->parent && findmember(t->parent, k->m->name, 0))
                ERR(r, E1133, k->m->pos, "'%s' is already a property of the parent class", k->m->name->data);
            k->m->vtype = resolve_vtype_name(k->m->tname);
            t->fields[i++] = k->m;
        }
    t->nfields = n;
    /* override is required exactly when a parent method is redefined. */
    for (k = t->mems; k; k = k->next) {
        tkc_Member *m = k->m;
        if (m->kind != TKC_MFUNC || (m->flags & TKC_MF_STATIC) || t->kind != TKC_TCLASS)
            continue;
        p = t->parent;
        if (p && findmember(p, m->name, 0)) {
            if (!(m->flags & TKC_MF_OVERRIDE))
                ERR(r, E1134, m->pos, "'%s' overrides a parent method and needs 'override'", m->name->data);
        } else if ((m->flags & TKC_MF_OVERRIDE) && t->parentexpr == NULL) {
            ERR(r, E1135, m->pos, "'%s' does not override a parent method", m->name->data);
        }
    }
}

static void extend(R *r, tkc_SType *s)
{
    tkc_Local *l = s->name->bound;
    tkc_TypeInfo *t;
    uint32_t i;
    if (l && (l->flags & TKC_LF_TYPE) && l->type->kind != TKC_TEXTENSION) {
        t = l->type;
    } else {
        /* A type from elsewhere: its own members only. */
        t = tkc_new(r->C, tkc_TypeInfo);
        memset(t, 0, sizeof *t);
        t->name = s->name;
        t->kind = TKC_TEXTENSION;
    }
    for (i = 0; i < s->nmem; i++) {
        tkc_Member *m = &s->mems[i];
        if (m->kind == TKC_MPROP && !(m->flags & TKC_MF_STATIC))
            ERR(r, E1136, m->pos, "an extension cannot add stored properties");
        if (m->kind == TKC_MINIT || m->kind == TKC_MDEINIT || m->kind == TKC_MCASE)
            ERR(r, E1137, m->pos, "an extension cannot declare %s", m->kind == TKC_MINIT ? "init"
                : m->kind == TKC_MDEINIT ? "deinit" : "cases");
        addmember(r, t, m);
    }
    s->info = t;
}

/* Makes the members of t (and its parents) visible by name. Returns the
   stack mark for unbindmembers. */
static uint32_t bindmembers(R *r, tkc_TypeInfo *t)
{
    tkc_C *C = r->C;
    uint32_t mark = C->stktop;
    tkc_TypeInfo *chain[64];
    int n = 0, i;
    for (; t && n < 64; t = t->parent)
        chain[n++] = t;
    for (i = n - 1; i >= 0; i--) {
        tkc_MemberLink *k;
        for (k = chain[i]->mems; k; k = k->next) {
            tkc_Name *nm = k->m->name;
            if (k->m->kind == TKC_MOP || k->m->kind == TKC_MINIT || k->m->kind == TKC_MDEINIT ||
                k->m->kind == TKC_MSUBSCRIPT)
                continue;
            tkc_push(C, nm);
            tkc_push(C, nm->member);
            nm->member = k->m;
        }
    }
    return mark;
}

static void unbindmembers(R *r, uint32_t mark)
{
    tkc_C *C = r->C;
    while (C->stktop > mark) {
        void *old = C->stk[--C->stktop];
        tkc_Name *nm = (tkc_Name *)C->stk[--C->stktop];
        nm->member = old;
    }
}

/* The init a constructor of t runs: its own, or the nearest known
   parent's. */
static tkc_Member *findinit(const tkc_TypeInfo *t)
{
    for (; t; t = t->parent) {
        tkc_MemberLink *k;
        for (k = t->mems; k; k = k->next)
            if (k->m->kind == TKC_MINIT)
                return k->m;
    }
    return NULL;
}

/* Whether t's chain ends in a parent the compiler cannot see
   (docs/language/types.md). */
static int runtimeparent(const tkc_TypeInfo *t)
{
    for (; t->parent; t = t->parent)
        ;
    return t->parentexpr != NULL;
}

static int hassubscript(const tkc_TypeInfo *t)
{
    for (; t; t = t->parent) {
        tkc_MemberLink *k;
        for (k = t->mems; k; k = k->next)
            if (k->m->kind == TKC_MSUBSCRIPT)
                return 1;
    }
    return 0;
}

/* Whether instances of t need defaults stored after their template is
   copied: a default that is not a literal, or a parent from elsewhere. */
static int needfill(const tkc_TypeInfo *t)
{
    uint32_t i;
    for (i = 0; i < t->nfields; i++)
        if (t->fields[i]->value && !(t->fields[i]->flags & TKC_MF_CONSTDEF))
            return 1;
    return runtimeparent(t);
}

/* __fill(self, all) stores the defaults of t's own stored properties (the
   literal ones only when all is true, since an instance copied from t's
   template has them), then its parent's (docs/language/types.md). It is emitted
   only for nonliteral defaults or an unseen parent. */
static tkc_Func *synthfill(R *r, tkc_SType *s, tkc_TypeInfo *t)
{
    tkc_C *C = r->C;
    uint32_t pos = s->h.pos, base = C->stktop, cb, i;
    tkc_Name *ps = iname(r, "(s)"), *pall = iname(r, "(all)"), *pn[2];
    tkc_MemberLink *k;
    cb = C->stktop;
    for (i = 0; i < t->nfields; i++) {
        tkc_Member *m = t->fields[i];
        /* An ancestor without a fill helper contributes its literal
           defaults here when this type later becomes a remote parent. */
        if ((m->flags & TKC_MF_CONSTDEF) && (m->owner == t || !m->owner->hasfill))
            tkc_push(C, mkassign(r, field(r, mkname(r, ps, pos), m->name, pos), m->value));
    }
    if (C->stktop > cb) {
        tkc_Node *blk = mkblock(r, TKC_SBLOCK, cb, pos);
        tkc_push(C, mkif(r, mkname(r, pall, pos), NULL, blk));
    }
    for (k = t->mems; k; k = k->next) {
        tkc_Member *m = k->m;
        if (m->kind != TKC_MPROP || (m->flags & (TKC_MF_CONSTDEF | TKC_MF_STATIC)) || m->value == NULL)
            continue;
        if (m->tname) {
            /* { let d: T = v; self.f = d }: the annotation gives implicit
               members their type (docs/language/types.md). */
            tkc_Name *d = iname(r, "(d)");
            tkc_SLocal *l;
            cb = C->stktop;
            l = (tkc_SLocal *)(void *)mklet(r, d, m->value);
            l->targets[0].tname = m->tname;
            tkc_push(C, &l->h);
            tkc_push(C, mkassign(r, field(r, mkname(r, ps, m->pos), m->name, m->pos), mkname(r, d, m->pos)));
            tkc_push(C, mkblock(r, TKC_SBLOCK, cb, m->pos));
        } else {
            tkc_push(C, mkassign(r, field(r, mkname(r, ps, m->pos), m->name, m->pos), m->value));
        }
    }
    if (t->parent && t->parent->hasfill) {
        tkc_push(C, mkstmt(r, mkcall(r, field(r, mkname(r, t->parent->name, pos), iname(r, "__fill"), pos), 2,
                                     mkname(r, ps, pos), mkname(r, pall, pos), pos)));
    } else if (t->parentexpr) {
        /* A parent from elsewhere fills its own, the literal ones too. */
        tkc_Name *pf = iname(r, "(f)");
        tkc_Node *sup = field(r, field(r, mkname(r, t->name, pos), iname(r, "__super"), pos), iname(r, "__fill"), pos);
        tkc_Node *blk;
        cb = C->stktop;
        tkc_push(C, mkstmt(r, mkcall(r, mkname(r, pf, pos), 2, mkname(r, ps, pos), mknode(r, TKC_ETRUE, pos, sizeof(tkc_Node)), pos)));
        blk = mkblock(r, TKC_SBLOCK, cb, pos);
        tkc_push(C, mkif(r, sup, pf, blk));
    }
    pn[0] = ps;
    pn[1] = pall;
    return mkfunc(r, pos, iname(r, "__fill"), 0, 2, pn, mkblock(r, TKC_SBLOCK, base, pos));
}

/* Whether a call of f can leave out a parameter before a labeled one, so f
   binds by label (docs/language/functions.md#argument-labels). */
static int labeleddefaults(const tkc_Func *f)
{
    uint32_t i;
    int def = 0;
    if (f->flags & (TKC_FF_VARARG | TKC_FF_PACK))
        return 0;
    for (i = 0; i < f->nparams; i++) {
        if (def && f->params[i].label)
            return 1;
        if (f->params[i].def)
            def = 1;
    }
    return 0;
}

/* The type metatable's __call (docs/language/types.md): an instance from t's
   template, its other defaults, then the init, or the memberwise
   initializer's arguments. Called through a value it binds labels as the
   init or the stored properties do (docs/language/functions.md#argument-labels). */
static tkc_Func *synthctor(R *r, tkc_SType *s, tkc_TypeInfo *t)
{
    tkc_C *C = r->C;
    uint32_t pos = s->h.pos, base = C->stktop, i, np;
    tkc_Name *pt = iname(r, "(T)"), *po = iname(r, "(o)"), **pn;
    tkc_Member *init = findinit(t);
    int runtime = runtimeparent(t), memberwise = init == NULL && !runtime;
    int forward = init && !runtime && init->f && labeleddefaults(init->f);
    tkc_Func *f;
    tkc_EObj *o = (tkc_EObj *)(void *)mknode(r, TKC_EOBJ, pos, sizeof(tkc_EObj));
    o->type = t;
    o->meta = mkname(r, pt, pos);
    tkc_push(C, mklet(r, po, &o->h));
    if (needfill(t))
        tkc_push(C, mkstmt(r, mkcall(r, field(r, mkname(r, pt, pos), iname(r, "__fill"), pos), 2,
                                     mkname(r, po, pos), mknode(r, TKC_EFALSE, pos, sizeof(tkc_Node)), pos)));
    np = memberwise ? t->nfields + 1 : forward ? init->f->nparams : 1;
    pn = (tkc_Name **)tkc_arena(C, np * sizeof(tkc_Name *));
    pn[0] = pt;
    for (i = 1; forward && i < np; i++) {
        char buf[16];
        snprintf(buf, sizeof buf, "(%u)", (unsigned)i);
        pn[i] = iname(r, buf);
    }
    if (memberwise) {
        for (i = 0; i < t->nfields; i++) {
            tkc_Member *m = t->fields[i];
            char buf[16];
            tkc_Node *st;
            snprintf(buf, sizeof buf, "(%u)", (unsigned)i + 1);
            pn[i + 1] = iname(r, buf);
            st = mkassign(r, field(r, mkname(r, po, pos), m->name, pos), mkname(r, pn[i + 1], pos));
            if (m->value) {
                /* A nil argument keeps the default. */
                uint32_t cb = C->stktop;
                tkc_push(C, st);
                st = mkif(r, mkbinary(r, TKC_BNE, mkname(r, pn[i + 1], pos), mknode(r, TKC_ENIL, pos, sizeof(tkc_Node)), pos),
                          NULL, mkblock(r, TKC_SBLOCK, cb, pos));
            }
            tkc_push(C, st);
        }
    } else {
        tkc_Node *initf = field(r, mkname(r, pt, pos), iname(r, "__init"), pos);
        tkc_Node *va = mknode(r, TKC_EVARARG, pos, sizeof(tkc_Node));
        if (forward) {
            /* The init's parameters, passed on in order. */
            tkc_ECall *c = (tkc_ECall *)(void *)mkcall(r, initf, np, mkname(r, po, pos), NULL, pos);
            c->args = (tkc_Node **)tkc_arena(C, np * sizeof(tkc_Node *));
            c->args[0] = mkname(r, po, pos);
            for (i = 1; i < np; i++)
                c->args[i] = mkname(r, pn[i], pos);
            tkc_push(C, mkstmt(r, &c->h));
        } else if (init) {
            tkc_push(C, mkstmt(r, mkcall(r, initf, 2, mkname(r, po, pos), va, pos)));
        } else {
            /* Only a parent from elsewhere may have one. */
            tkc_Name *pf = iname(r, "(f)");
            uint32_t cb = C->stktop;
            tkc_push(C, mkstmt(r, mkcall(r, mkname(r, pf, pos), 2, mkname(r, po, pos), va, pos)));
            tkc_push(C, mkif(r, initf, pf, mkblock(r, TKC_SBLOCK, cb, pos)));
        }
    }
    tkc_push(C, mkreturn(r, mkname(r, po, pos)));
    f = mkfunc(r, pos, t->name, memberwise || forward ? 0 : TKC_FF_VARARG, np, pn, mkblock(r, TKC_SBLOCK, base, pos));
    for (i = 1; i < np; i++) {
        /* Labels, and the defaults the body or the init applies. */
        const tkc_Param *from = forward ? &init->f->params[i] : NULL;
        f->params[i].label = from ? from->label : t->fields[i - 1]->name;
        if (from ? from->def != NULL : t->fields[i - 1]->value != NULL)
            f->params[i].flags |= TKC_PF_DEFAULT;
    }
    return f;
}

/* __index of a type with a subscript (docs/language/types.md): the type's own
   members first, then the getter, __get, which subclasses inherit. */
static tkc_Func *synthindex(R *r, tkc_SType *s, tkc_TypeInfo *t)
{
    tkc_C *C = r->C;
    uint32_t pos = s->h.pos, base = C->stktop, cb;
    tkc_Name *ps = iname(r, "(s)"), *pk = iname(r, "(k)"), *pv = iname(r, "(v)"), *pn[2];
    tkc_EIndex *x = (tkc_EIndex *)(void *)mknode(r, TKC_EINDEX, pos, sizeof(tkc_EIndex));
    x->obj = mkname(r, t->name, pos);
    x->key = mkname(r, pk, pos);
    tkc_push(C, mklet(r, pv, &x->h));
    cb = C->stktop;
    tkc_push(C, mkreturn(r, mkname(r, pv, pos)));
    tkc_push(C, mkif(r, mkbinary(r, TKC_BNE, mkname(r, pv, pos), mknode(r, TKC_ENIL, pos, sizeof(tkc_Node)), pos), NULL,
                     mkblock(r, TKC_SBLOCK, cb, pos)));
    tkc_push(C, mkreturn(r, mkcall(r, field(r, mkname(r, t->name, pos), iname(r, "__get"), pos), 2,
                                   mkname(r, ps, pos), mkname(r, pk, pos), pos)));
    pn[0] = ps;
    pn[1] = pk;
    return mkfunc(r, pos, iname(r, "__index"), 0, 2, pn, mkblock(r, TKC_SBLOCK, base, pos));
}

/* The static constructor a case with associated values is stored as in the
   enum's type table (docs/language/types.md): its values in declaration order,
   returning the case table the declaring module builds for Shape.circle(...). */
static tkc_Func *synthcase(R *r, tkc_TypeInfo *t, tkc_Member *m)
{
    tkc_C *C = r->C;
    uint32_t pos = m->pos, base = C->stktop, i;
    tkc_Name **pn = (tkc_Name **)tkc_arena(C, m->nassoc * sizeof(tkc_Name *));
    tkc_ECall *c = (tkc_ECall *)(void *)mknode(r, TKC_ECALL, pos, sizeof(tkc_ECall));
    c->fn = field(r, mkname(r, t->name, pos), m->name, pos);
    c->n = m->nassoc;
    c->args = (tkc_Node **)tkc_arena(C, m->nassoc * sizeof(tkc_Node *));
    for (i = 0; i < m->nassoc; i++) {
        char buf[16];
        snprintf(buf, sizeof buf, "(%u)", (unsigned)i + 1);
        pn[i] = iname(r, buf);
        c->args[i] = mkname(r, pn[i], pos);
    }
    tkc_push(C, mkreturn(r, &c->h));
    return mkfunc(r, pos, m->name, 0, m->nassoc, pn, mkblock(r, TKC_SBLOCK, base, pos));
}

/* Resolves a function the resolver made, outside any type's members. */
/* ---- Struct value-copy helpers (VM value semantics without VM edits). ---- */

static tkc_TypeInfo *resolve_vtype_name(tkc_Name *tn)
{
    if (tn && tn->bound && (tn->bound->flags & TKC_LF_TYPE) && tn->bound->type && tn->bound->type->is_value)
        return tn->bound->type;
    return NULL;
}


static tkc_TypeInfo *expr_vtype(R *r, const tkc_Node *e)
{
    if (!e)
        return NULL;
    if (e->kind == TKC_EPAREN)
        return expr_vtype(r, ((const tkc_EUnary *)(const void *)e)->e);
    if (e->kind == TKC_ENAME) {
        const tkc_Local *l = ((const tkc_EName *)(const void *)e)->local;
        if (!l)
            return NULL;
        if (l->vtype)
            return l->vtype;
        if ((l->flags & TKC_LF_SELF) && r->type && r->type->is_value)
            return r->type;
        return NULL;
    }
    if (e->kind == TKC_ECALL) {
        const tkc_ECall *c = (const tkc_ECall *)(const void *)e;
        if (c->h.res == TKC_CCTOR && c->type && c->type->is_value)
            return c->type;
        return NULL;
    }
    if (e->kind == TKC_EFIELD) {
        const tkc_EField *f = (const tkc_EField *)(const void *)e;
        tkc_TypeInfo *ot = expr_vtype(r, f->obj);
        if (!ot && f->obj && f->obj->kind == TKC_ENAME) {
            const tkc_Local *ol = ((const tkc_EName *)(const void *)f->obj)->local;
            if (ol && (ol->flags & TKC_LF_SELF) && r->type)
                ot = r->type;
        }
        if (ot) {
            tkc_Member *m = findmember(ot, f->name, 0);
            if (m && m->kind == TKC_MPROP && m->vtype)
                return m->vtype;
        }
        return NULL;
    }
    if (e->kind == TKC_EINDEX) {
        const tkc_EBinary *ix = (const tkc_EBinary *)(const void *)e;
        if (ix->l && ix->l->kind == TKC_ENAME) {
            const tkc_Local *l = ((const tkc_EName *)(const void *)ix->l)->local;
            if (l && l->elem_vtype)
                return l->elem_vtype;
        }
        return NULL;
    }
    return NULL;
}

/* Whether values of the type named tn are never structs. */
static int nostructtype(const tkc_Name *tn)
{
    const tkc_Local *l;
    if (tn == NULL)
        return 0;
    l = tn->bound;
    if (l)
        return (l->flags & TKC_LF_TYPE) && l->type && !l->type->is_value;
    return !strcmp(tn->data, "Int") || !strcmp(tn->data, "Double") || !strcmp(tn->data, "Bool") ||
           !strcmp(tn->data, "String");
}

/* Whether e is never a struct, whatever is assigned later. */
static int nostruct(const tkc_Node *e)
{
    switch (e->kind) {
    case TKC_ENIL: case TKC_ETRUE: case TKC_EFALSE: case TKC_ENUMBER: case TKC_EINTEGER: case TKC_ESTRING:
    case TKC_EINTERP: case TKC_EARRAY: case TKC_ETABLE: case TKC_EFUNC: case TKC_EIS:
        return 1;
    case TKC_EPAREN:
        return nostruct(((const tkc_EUnary *)(const void *)e)->e);
    case TKC_EUNARY:
        return e->op == TKC_UNOT || (e->op == TKC_UNEG && nostruct(((const tkc_EUnary *)(const void *)e)->e));
    case TKC_ENAME: {
        const tkc_Local *l = ((const tkc_EName *)(const void *)e)->local;
        return l && l->nostruct == 2;
    }
    case TKC_EBINARY: {
        const tkc_EBinary *b = (const tkc_EBinary *)(const void *)e;
        if (b->h.op >= TKC_BEQ && b->h.op <= TKC_BGE)
            return 1;
        return nostruct(b->l) && nostruct(b->r);
    }
    default:
        return 0;
    }
}

/* A change inside obj, a struct the compiler knows: an error when it is
   reached from a constant through structs only (docs/language/types.md#struct). */
static void checkchange(R *r, const tkc_Node *obj, uint32_t pos)
{
    const tkc_Local *l;
    if (r->in_synth || r->typequery)
        return;
    while (expr_vtype(r, obj)) {
        while (obj->kind == TKC_EPAREN)
            obj = ((const tkc_EUnary *)(const void *)obj)->e;
        if (obj->kind == TKC_EFIELD) {
            /* A let property holds a constant struct. */
            const tkc_EField *f = (const tkc_EField *)(const void *)obj;
            tkc_TypeInfo *t = expr_vtype(r, f->obj);
            const tkc_Member *m;
            if (t == NULL && f->obj->kind == TKC_ENAME && (l = ((const tkc_EName *)(const void *)f->obj)->local) != NULL &&
                (l->flags & TKC_LF_SELF))
                t = r->type;
            m = t ? findmember(t, f->name, 0) : NULL;
            if (m && m->kind == TKC_MPROP && (m->flags & TKC_MF_LET) && !r->ininit)
                ERR(r, E1183, pos, "cannot change '%s': it is a constant struct (copy it with var)", f->name->data);
            obj = f->obj;
            continue;
        }
        if (obj->kind != TKC_ENAME || (l = ((const tkc_EName *)(const void *)obj)->local) == NULL)
            return;
        if (l->flags & TKC_LF_SELF) {
            if (!r->inmutating)
                ERR(r, E1184, pos, "cannot change self: the method is not mutating");
        } else if (l->flags & (TKC_LF_LET | TKC_LF_PARAM)) {
            ERR(r, E1183, pos, "cannot change '%s': it is a constant struct (copy it with var)", l->name->data);
        }
        return;
    }
}

/* A call of method name on obj. */
static void checkmutating(R *r, const tkc_Node *obj, tkc_Name *name, uint32_t pos)
{
    tkc_TypeInfo *t = expr_vtype(r, obj);
    tkc_Member *m = t ? findmember(t, name, 0) : NULL;
    if (m && m->kind == TKC_MFUNC && (m->flags & TKC_MF_MUTATING))
        checkchange(r, obj, pos);
}

/* e, whose value moves to a new home: copied there if it is a struct that
   something else may still hold (docs/language/types.md#struct). */
static tkc_Node *wrap_struct_copy(R *r, tkc_Node *e, uint32_t pos)
{
    tkc_EUnary *u;
    if (r->in_synth || r->typequery || r->C->ontype || r->C->onlex || e == NULL)
        return e; /* tools read the source as written */
    switch (e->kind) {
    case TKC_EPAREN: case TKC_EUNARY:
        u = (tkc_EUnary *)(void *)e;
        if (e->kind == TKC_EPAREN || e->op == TKC_UFORCE)
            u->e = wrap_struct_copy(r, u->e, pos);
        return e;
    case TKC_ETERNARY: {
        tkc_ETernary *t = (tkc_ETernary *)(void *)e;
        t->a = wrap_struct_copy(r, t->a, pos);
        t->b = wrap_struct_copy(r, t->b, pos);
        return e;
    }
    case TKC_EBINARY: {
        tkc_EBinary *b = (tkc_EBinary *)(void *)e;
        if (b->h.op == TKC_BOR || b->h.op == TKC_BCOALESCE)
            b->l = wrap_struct_copy(r, b->l, pos);
        if (b->h.op == TKC_BAND || b->h.op == TKC_BOR || b->h.op == TKC_BCOALESCE)
            b->r = wrap_struct_copy(r, b->r, pos);
        return e;
    }
    case TKC_ENAME: {
        const tkc_Local *l = ((const tkc_EName *)(const void *)e)->local;
        if (l && (l->flags & (TKC_LF_CONST | TKC_LF_FUNC | TKC_LF_TYPE | TKC_LF_IMPORT | TKC_LF_PROTOCOL)))
            return e;
        break;
    }
    case TKC_EFIELD: case TKC_EINDEX:
        break;
    default:
        return e;
    }
    u = (tkc_EUnary *)(void *)mknode(r, TKC_EUNARY, pos, sizeof(tkc_EUnary));
    u->h.op = TKC_UCOPY;
    u->e = e;
    return &u->h;
}

static void rsynth(R *r, tkc_Func *f)
{
    tkc_TypeInfo *st = r->type;
    int sc = r->staticctx, ss = r->in_synth;
    uint32_t nl = r->nlocals;
    r->type = NULL;
    r->staticctx = 0;
    r->in_synth = 1;
    rfunc(r, f);
    r->type = st;
    r->staticctx = sc;
    r->in_synth = ss;
    r->nlocals = nl; /* its locals are not numbered in dumps */
}

/* A subclass deinit runs the parent's after its own body, as in Swift
   (docs/language/types.md): super.deinit(), when a known ancestor declares one, or
   when the parent comes from elsewhere and has one at run time. */
static void superdeinit(R *r, tkc_TypeInfo *t, tkc_Func *f)
{
    tkc_TypeInfo *a;
    tkc_EList *body = (tkc_EList *)(void *)f->body;
    tkc_ECall *c;
    tkc_Node *call, **items;
    int runtime = 0, known = 0;
    uint32_t pos = f->pos;
    if (t->parent == NULL && t->parentexpr == NULL)
        return;
    for (a = t->parent; a; a = a->parent) {
        if (a->hasdeinit)
            known = 1;
        if (a->parent == NULL && a->parentexpr)
            runtime = 1;
    }
    if (t->parent == NULL)
        runtime = 1;
    if (!known && !runtime)
        return;
    c = (tkc_ECall *)(void *)mknode(r, TKC_ECALL, pos, sizeof(tkc_ECall));
    c->fn = mknode(r, TKC_ESUPER, pos, sizeof(tkc_EField));
    ((tkc_EField *)(void *)c->fn)->name = NM(r, DEINIT);
    call = mkstmt(r, &c->h);
    if (!known) {
        /* if super.deinit != nil { super.deinit() } */
        uint32_t base = r->C->stktop;
        tkc_Node *sf = mknode(r, TKC_ESUPER, pos, sizeof(tkc_EField));
        ((tkc_EField *)(void *)sf)->name = NM(r, DEINIT);
        tkc_push(r->C, call);
        call = mkif(r, mkbinary(r, TKC_BNE, sf, mknode(r, TKC_ENIL, pos, sizeof(tkc_Node)), pos), NULL,
                    mkblock(r, TKC_SBLOCK, base, pos));
    }
    items = (tkc_Node **)tkc_arena(r->C, (body->n + 1) * sizeof(tkc_Node *));
    if (body->n)
        memcpy(items, body->items, body->n * sizeof(tkc_Node *));
    items[body->n] = call;
    body->items = items;
    body->n++;
}

static void rmemberfunc(R *r, tkc_TypeInfo *t, tkc_Func *f, int isinit, int mutating)
{
    int im = r->inmutating;
    tkc_TypeInfo *st = r->type;
    uint16_t md = r->methoddepth;
    int sc = r->staticctx, ii = r->ininit;
    r->type = t;
    r->methoddepth = (uint16_t)(r->depth + 1);
    r->staticctx = (f->flags & TKC_FF_STATIC) != 0;
    r->ininit = isinit;
    r->inmutating = isinit || mutating;
    f->type = t;
    rfunc(r, f);
    r->type = st;
    r->methoddepth = md;
    r->staticctx = sc;
    r->ininit = ii;
    r->inmutating = im;
}

static TKC_NOINLINE void rtypebody(R *r, tkc_SType *s)
{
    tkc_TypeInfo *t = s->info;
    uint32_t i, mark;
    for (i = 0; i < s->ninh; i++) {
        tkc_EType *et = (tkc_EType *)(void *)s->inherits[i];
        if (t->parentexpr == et->path)
            t->parentexpr = et->path = rtypeuse(r, et->path);
        else if (i == 0 && t->parent && s->h.op == TKC_TCLASS)
            et->path = rtypeuse(r, et->path); /* the known parent, read at declaration */
    }
    if (s->h.op == TKC_TCLASS) {
        /* The constructor's frozen layout carries literal defaults;
           __fill is needed only for evaluation or a dynamic parent. */
        t->ispublic = (s->h.flags & TKC_NF_PUBLIC) != 0;
        t->hasfill = (uint8_t)needfill(t);
        if (t->hasfill) {
            s->fill = synthfill(r, s, t);
            rsynth(r, s->fill);
        }
        t->needfields = (uint8_t)(hassubscript(t) || runtimeparent(t));
        /* The constructor (the metatable's __call) only for a type that
           may be called as a value: public, or used as one. A module's
           types know that at its end. */
        t->decl = s;
        if (t->local && (t->local->flags & TKC_LF_MODULE)) {
            s->nextctor = NULL;
            *r->lastctor = s;
            r->lastctor = &s->nextctor;
        } else {
            s->ctor = synthctor(r, s, t);
            rsynth(r, s->ctor);
        }
    }
    if (s->h.op != TKC_TEXTENSION)
        t->hassub = (uint8_t)hassubscript(t);
    else if (t->kind == TKC_TEXTENSION)
        t->hassub = 1; /* a type from elsewhere gets its subscript here */
    for (i = 0; i < s->nmem && s->h.op == TKC_TEXTENSION; i++)
        if (s->mems[i].kind == TKC_MSUBSCRIPT)
            break;
    if ((s->h.op != TKC_TEXTENSION && (t->hassub || (s->h.op == TKC_TCLASS && runtimeparent(t)))) ||
        (s->h.op == TKC_TEXTENSION && t->kind == TKC_TEXTENSION && i < s->nmem)) {
        s->index = synthindex(r, s, t);
        rsynth(r, s->index);
    }
    mark = bindmembers(r, t);
    for (i = 0; i < s->nmem; i++) {
        tkc_Member *m = &s->mems[i];
        switch (m->kind) {
        case TKC_MPROP:
            if (m->value && (m->flags & TKC_MF_LET))
                seallit(m->value, 1); /* a let property's literal (docs/language/variables.md) */
            if (m->value && (m->flags & TKC_MF_STATIC)) {
                /* Instance defaults cannot see self; static ones see the
                   statics (docs/language/variables.md). */
                tkc_TypeInfo *st = r->type;
                int sc = r->staticctx;
                uint16_t md = r->methoddepth;
                r->type = (m->flags & TKC_MF_STATIC) ? t : NULL;
                r->staticctx = 1;
                r->methoddepth = (uint16_t)(r->depth + 1);
                m->value = rexpect(r, m->value, m->tname);
                r->type = st;
                r->staticctx = sc;
                r->methoddepth = md;
            }
            break;
        case TKC_MSUBSCRIPT:
            if (m->f->nparams != 2)
                ERR(r, E1138, m->pos, "a subscript has one key");
            rmemberfunc(r, t, m->f, 0, (m->flags & TKC_MF_MUTATING) != 0);
            if (m->f2)
                rmemberfunc(r, t, m->f2, 0, 0);
            break;
        case TKC_MCASE:
            if (m->nassoc > 0) {
                m->f = synthcase(r, t, m);
                rsynth(r, m->f);
            }
            break;
        case TKC_MDEINIT:
            superdeinit(r, t, m->f);
            rmemberfunc(r, t, m->f, 0, (m->flags & TKC_MF_MUTATING) != 0);
            break;
        default:
            if ((m->flags & TKC_MF_MUTATING) && !t->is_value)
                ERR(r, E1185, m->pos, "mutating is only for an instance method of a struct");
            rmemberfunc(r, t, m->f, m->kind == TKC_MINIT, (m->flags & TKC_MF_MUTATING) != 0);
            break;
        }
    }
    unbindmembers(r, mark);
}

/* ---- Statements. ---- */

static TKC_NOINLINE void rconds(R *r, tkc_Cond *c, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        if (c[i].bind) {
            tkc_TypeInfo *vt;
            c[i].e = rexpect(r, c[i].e, c[i].bind->tname);
            vt = resolve_vtype_name(c[i].bind->tname);
            if (!vt)
                vt = expr_vtype(r, c[i].e);
            if (!nostructtype(c[i].bind->tname))
                c[i].e = wrap_struct_copy(r, c[i].e, c[i].e->pos);
            if (declare(r, c[i].bind, TKC_LF_LET))
                c[i].bind->local->vtype = vt;
        } else {
            c[i].e = rexpr(r, c[i].e);
        }
    }
}

static int isexit(const tkc_Node *s)
{
    if (s->kind == TKC_SBLOCK) {
        const tkc_EList *b = (const tkc_EList *)(const void *)s;
        return b->n > 0 && isexit(b->items[b->n - 1]);
    }
    return s->kind == TKC_SRETURN || s->kind == TKC_STHROW || s->kind == TKC_SBREAK ||
           s->kind == TKC_SCONTINUE;
}

static int literal(const tkc_Node *e)
{
    if (e->kind == TKC_EUNARY && e->op == TKC_UNEG) {
        e = ((const tkc_EUnary *)(const void *)e)->e;
        return e->kind == TKC_ENUMBER;
    }
    return e->kind == TKC_ENUMBER || e->kind == TKC_EINTEGER || e->kind == TKC_ESTRING ||
           e->kind == TKC_ETRUE || e->kind == TKC_EFALSE || e->kind == TKC_ENIL;
}

static void checkpublic(R *r, const tkc_Node *s)
{
    if (s->flags & (TKC_NF_PUBLIC | TKC_NF_PRIVATE)) {
        if (!atmodule(r))
            ERR(r, E1139, s->pos, "public and private declarations must be at module level");
        if (s->flags & TKC_NF_PUBLIC)
            r->publics++;
    }
}

/* A module-level declaration has run: its name can be used from here on. */
static tkc_Local *declared(R *r, tkc_Bind *b)
{
    tkc_Local *l = b->name->bound;
    if (r->queries) rqueries(r, TKC_ANN_BIND, b->pos);
    if (l == NULL || l->func != r->main || !(l->flags & TKC_LF_MODULE))
        ERR(r, E1140, b->pos, "internal error: '%s' was not hoisted", b->name->data);
    l->flags |= TKC_LF_DECLARED;
    b->local = l;
    return l;
}

/* async let x = f(a): Task(f, a), with no closure when the value is
   a plain call or a method call on a name; anything else runs in a
   closure (docs/language/concurrency.md). */
static tkc_Node *rasynclet(R *r, tkc_Node *v)
{
    tkc_Node **args;
    uint32_t i;
    if (v->kind == TKC_ECALL) {
        tkc_ECall *c = (tkc_ECall *)(void *)v;
        tkc_Node *fn = c->fn, *obj = NULL;
        int direct = 0;
        if (fn->kind == TKC_ENAME) {
            tkc_Name *n = ((tkc_EName *)(void *)fn)->name;
            direct = visiblemember(r, n) == NULL && !(n->bound && (n->bound->flags & TKC_LF_TYPE)) &&
                     !(n == NM(r, TASK) && n->bound == NULL);
        } else if (fn->kind == TKC_EFIELD && !(fn->flags & TKC_NF_OPT)) {
            obj = ((tkc_EField *)(void *)fn)->obj;
            direct = obj->kind == TKC_ENAME &&
                     visiblemember(r, ((tkc_EName *)(void *)obj)->name) == NULL &&
                     !(((tkc_EName *)(void *)obj)->name->bound &&
                       (((tkc_EName *)(void *)obj)->name->bound->flags & TKC_LF_TYPE));
        }
        if (direct) {
            v = rexpr(r, v);
            if (v->kind == TKC_ECALL && (v->res == TKC_CPLAIN || v->res == TKC_CMETHOD)) {
                int self = v->res == TKC_CMETHOD;
                c = (tkc_ECall *)(void *)v;
                args = (tkc_Node **)tkc_arena(r->C, (c->n + 2) * sizeof(tkc_Node *));
                args[0] = c->fn;
                if (self) {
                    tkc_Node *o = ((tkc_EField *)(void *)c->fn)->obj;
                    if (o->kind == TKC_ENAME) {
                        tkc_Node *copy = (tkc_Node *)tkc_arena(r->C, sizeof(tkc_EName));
                        memcpy(copy, o, sizeof(tkc_EName));
                        args[1] = copy;
                    } else {
                        args[1] = o;
                    }
                }
                for (i = 0; i < c->n; i++)
                    args[i + 1 + self] = c->args[i];
                return taskcall(r, NULL, c->n + 1 + (uint32_t)self, args, v->pos);
            }
            ERR(r, E1141, v->pos, "async let needs a function call or a closure here");
        }
    }
    {
        uint32_t base = r->C->stktop;
        tkc_Func *f;
        tkc_push(r->C, mkreturn(r, v));
        f = mkfunc(r, v->pos, NULL, TKC_FF_CLOSURE | TKC_FF_TASKBODY, 0, NULL, mkblock(r, TKC_SBLOCK, base, v->pos));
        tkc_EFunc *x = (tkc_EFunc *)(void *)mknode(r, TKC_EFUNC, v->pos, sizeof(tkc_EFunc));
        x->f = f;
        args = (tkc_Node **)tkc_arena(r->C, sizeof(tkc_Node *));
        args[0] = rexpr(r, &x->h);
        return taskcall(r, NULL, 1, args, v->pos);
    }
}

static TKC_NOINLINE void rlocal(R *r, tkc_SLocal *s)
{
    uint32_t i;
    checkpublic(r, &s->h);
    if (s->h.op & TKC_BIND_ASYNC) {
        if (!asyncctx(r))
            ERR(r, E1142, s->h.pos, "'async let' is only allowed in an async function or closure");
        for (i = 0; i < s->nv; i++)
            s->vals[i] = rasynclet(r, s->vals[i]);
        for (i = 0; i < s->nt; i++) {
            tkc_Local *l = atmodule(r) ? declared(r, &s->targets[i])
                                       : declare(r, &s->targets[i], TKC_LF_LET);
            l->flags |= TKC_LF_ASYNC;
        }
        return;
    }
    if (s->nv == 1 && s->vals[0]->kind == TKC_ETUPLE && (s->h.op & TKC_BIND_TUPLE)) {
        tkc_EList *t = (tkc_EList *)(void *)s->vals[0];
        s->nv = t->n;
        s->vals = t->items;
    }
    for (i = 0; i < s->nv; i++)
        s->vals[i] = rexpect(r, s->vals[i], s->nt == 1 ? s->targets[0].tname : NULL);
    if ((s->h.op & TKC_BIND_LET) && s->nv == 0)
        ERR(r, E1143, s->h.pos, "a let needs a value");
    for (i = 0; i < s->nt; i++) {
        tkc_Local *l;
        if (atmodule(r))
            l = declared(r, &s->targets[i]);
        else
            l = declare(r, &s->targets[i], (s->h.op & TKC_BIND_LET) ? TKC_LF_LET : 0);
        if (l) {
            tkc_TypeInfo *vt = resolve_vtype_name(s->targets[i].tname);
            if (!vt && i < s->nv)
                vt = expr_vtype(r, s->vals[i]);
            l->vtype = vt;
            l->nostruct = nostructtype(s->targets[i].tname) ? 2 :
                          s->nt == s->nv && nostruct(s->vals[i]) ? ((s->h.op & TKC_BIND_LET) ? 2 : 1) : 0;
            l->elem_vtype = resolve_vtype_name(s->targets[i].elem_tname);
        }
        if (i < s->nv && !nostructtype(s->targets[i].tname))
            s->vals[i] = wrap_struct_copy(r, s->vals[i], s->vals[i]->pos);
        if ((s->h.op & TKC_BIND_LET) && s->nt == 1 && s->nv == 1 && literal(s->vals[0]) &&
            !(s->h.op & TKC_BIND_ASYNC) && !r->C->keepconst) {
            l->flags |= TKC_LF_CONST;
            l->value.konst = s->vals[0];
        }
        if ((s->h.op & TKC_BIND_LET) && !(s->h.op & TKC_BIND_ASYNC) && s->nt == s->nv && l &&
            (s->vals[i]->kind == TKC_EARRAY || s->vals[i]->kind == TKC_ETABLE)) {
            seallit(s->vals[i], !atmodule(r));
            if (atmodule(r))
                l->sealend = 1;
        }
    }
}

/* A let's table literal is built read-only, and so are the literals written
   inside it (docs/language/variables.md#constant-tables); self is 0 for a
   module-level let, sealed when the module's top level ends instead. */
static void seallit(tkc_Node *e, int self)
{
    uint32_t i;
    if (e->kind == TKC_EARRAY) {
        tkc_EList *l = (tkc_EList *)(void *)e;
        if (self)
            e->flags |= TKC_NF_SEAL;
        for (i = 0; i < l->n; i++)
            if (l->items[i]->kind == TKC_EARRAY || l->items[i]->kind == TKC_ETABLE)
                seallit(l->items[i], 1);
    } else if (e->kind == TKC_ETABLE) {
        tkc_ETable *t = (tkc_ETable *)(void *)e;
        if (self)
            e->flags |= TKC_NF_SEAL;
        for (i = 0; i < t->n; i++)
            if (t->vals[i]->kind == TKC_EARRAY || t->vals[i]->kind == TKC_ETABLE)
                seallit(t->vals[i], 1);
    }
}

/* self can be assigned: the method is a struct's and mutating. */
static int setsself(const R *r, const tkc_Local *l)
{
    return l && (l->flags & TKC_LF_SELF) && r->inmutating && !r->ininit && r->type && r->type->is_value;
}

/* self = v in a mutating method stores v's properties into self
   (docs/language/types.md#constants-and-mutating): the statement becomes
   the block { let new = v; self.p = new.p, for each property p }. */
static void rsetself(R *r, tkc_SAssign *s)
{
    uint32_t i, base = r->C->stktop, pos = s->h.pos;
    tkc_Name *self = NM(r, SELF), *tmp = tkc_intern(r->C, "(new)", 5);
    tkc_Node *v = s->vals[0], *b;
    int ii = r->ininit;
    tkc_push(r->C, mklet(r, tmp, v));
    for (i = 0; i < r->type->nfields; i++) {
        tkc_Name *p = r->type->fields[i]->name;
        tkc_push(r->C, mkassign(r, field(r, mkname(r, self, pos), p, pos), field(r, mkname(r, tmp, pos), p, pos)));
    }
    b = mkblock(r, TKC_SBLOCK, base, pos);
    memcpy(s, b, sizeof(tkc_EList));
    r->ininit = 1; /* let properties too */
    rblock(r, &s->h);
    r->ininit = ii;
}

static TKC_NOINLINE void rassign(R *r, tkc_SAssign *s)
{
    uint32_t i;
    for (i = 0; i < s->nv; i++) {
        s->vals[i] = rexpr(r, s->vals[i]);
        if (s->h.op == TKC_BNONE)
            s->vals[i] = wrap_struct_copy(r, s->vals[i], s->vals[i]->pos);
    }
    for (i = 0; i < s->nt; i++) {
        tkc_Node *t = s->targets[i];
        uint32_t tpos = t->pos;
        if (t->kind == TKC_ENAME) {
            tkc_Local *tl;
            s->targets[i] = rname(r, (tkc_EName *)(void *)t, 1);
            tl = s->targets[i]->kind == TKC_ENAME ? ((tkc_EName *)(void *)s->targets[i])->local : NULL;
            if (tl && tl->nostruct == 1 && !(s->nt == s->nv && nostruct(s->vals[i])))
                tl->nostruct = 0;
            if (tl && (tl->flags & TKC_LF_PARAM) && tl->vtype)
                ERR(r, E1183, tpos, "cannot change '%s': it is a constant struct (copy it with var)", tl->name->data);
        } else {
            s->targets[i] = rexpr(r, t);
            if (t->kind == TKC_EFIELD) {
                /* self.x = v on a let property, outside init. */
                tkc_EField *f = (tkc_EField *)(void *)t;
                if (f->obj->kind == TKC_ENAME && ((tkc_EName *)(void *)f->obj)->local &&
                    (((tkc_EName *)(void *)f->obj)->local->flags & TKC_LF_SELF) && r->type &&
                    !r->ininit) {
                    tkc_Member *m = findmember(r->type, f->name, 0);
                    if (m && m->kind == TKC_MPROP && (m->flags & TKC_MF_LET))
                        ERR(r, E1103, t->pos, "cannot assign to '%s': it is a let property", f->name->data);
                }
            }
        }
        if (s->targets[i]->kind == TKC_EFIELD)
            checkchange(r, ((tkc_EField *)(void *)s->targets[i])->obj, tpos);
    }
}

static int samelit(const tkc_Node *a, const tkc_Node *b)
{
    if (a->kind == TKC_EUNARY && b->kind == TKC_EUNARY)
        return samelit(((const tkc_EUnary *)(const void *)a)->e, ((const tkc_EUnary *)(const void *)b)->e);
    if (a->kind != b->kind)
        return 0;
    switch (a->kind) {
    case TKC_ENUMBER: return ((const tkc_ENumber *)(const void *)a)->n == ((const tkc_ENumber *)(const void *)b)->n;
    case TKC_EINTEGER: return ((const tkc_EInteger *)(const void *)a)->i == ((const tkc_EInteger *)(const void *)b)->i;
    case TKC_ESTRING: return ((const tkc_EString *)(const void *)a)->s == ((const tkc_EString *)(const void *)b)->s;
    default: return 1;
    }
}

/* `case .name` compares with the case's value (docs/language/types.md). The
   subject's enum is not known, so the enums declared so far decide: a raw
   value they agree on, or the name; the tag of a case table is compared
   when the pattern has bindings, or when the case may have associated
   values (TKC_PAT_TAG). */
static void rcasepat(R *r, tkc_Pat *pt)
{
    tkc_TypeInfo *t;
    tkc_Node *raw = NULL;
    int found = 0, assoc = 0, plain = 0;
    for (t = r->enums; t; t = t->nextenum) {
        tkc_MemberLink *k;
        for (k = t->mems; k; k = k->next) {
            tkc_Member *m = k->m;
            if (m->kind != TKC_MCASE || m->name != pt->name)
                continue;
            found++;
            if (m->nassoc)
                assoc = 1;
            else if (m->value == NULL)
                plain = 1;
            if (m->value) {
                if (raw && !samelit(raw, m->value))
                    ERR(r, E1144, pt->pos, "'.%s' names cases with different raw values; write the enum's name", pt->name->data);
                raw = m->value;
            }
        }
    }
    if (raw && (assoc || plain))
        ERR(r, E1144, pt->pos, "'.%s' names cases with different raw values; write the enum's name", pt->name->data);
    if (raw && pt->binds)
        ERR(r, E1111, pt->pos, "case '%s' has no associated values", pt->name->data);
    pt->a = raw ? raw : strnode(r, pt->name, pt->pos);
    if (pt->binds || !found || assoc)
        pt->flags |= TKC_PAT_TAG;
}

static TKC_NOINLINE void rpatterns(R *r, tkc_Case *c)
{
    uint32_t i, j, nb0 = 0;
    tkc_Bind *b0[64];
    for (i = 0; i < c->npat; i++) {
        tkc_Pat *pt = &c->pats[i];
        tkc_Bind *bs[64];
        uint32_t nb = 0;
        switch (pt->kind) {
        case TKC_PEXPR:
            pt->a = rexpr(r, pt->a);
            break;
        case TKC_PRANGE:
            pt->a = rexpr(r, pt->a);
            pt->b = rexpr(r, pt->b);
            break;
        case TKC_PLET:
            bs[nb++] = &pt->bind;
            break;
        case TKC_PIS:
            rtype_is(r, (tkc_EType *)(void *)pt->a);
            break;
        case TKC_PCASE:
            rcasepat(r, pt);
            for (j = 0; j < pt->nbind; j++) {
                tkc_PatBind *pb = &pt->binds[j];
                if (pb->kind == TKC_PBLET) {
                    if (nb == 64)
                        ERR(r, E1145, pb->b.pos, "too many bindings in a pattern");
                    bs[nb++] = &pb->b;
                } else if (pb->kind == TKC_PBEXPR) {
                    pb->e = rexpr(r, pb->e);
                }
            }
            break;
        }
        if (i == 0) {
            for (j = 0; j < nb; j++) {
                declare(r, bs[j], TKC_LF_LET);
                b0[j] = bs[j];
            }
            nb0 = nb;
        } else {
            /* Every pattern of a case binds the same names. */
            if (nb != nb0)
                ERR(r, E1146, pt->pos, "every pattern of a case must bind the same names");
            for (j = 0; j < nb; j++) {
                if (bs[j]->name != b0[j]->name)
                    ERR(r, E1146, bs[j]->pos, "every pattern of a case must bind the same names");
                bs[j]->local = b0[j]->local;
            }
        }
    }
}

static TKC_NOINLINE void rfor(R *r, tkc_SFor *s)
{
    uint32_t mark, i;
    if ((s->h.flags & TKC_NF_STRIDE) && NM(r, STRIDE)->bound == NULL &&
        visiblemember(r, NM(r, STRIDE)) == NULL) {
        tkc_ECall *c = (tkc_ECall *)(void *)s->a;
        s->h.op = TKC_FSTRIDE;
        s->a = c->args[0];
        s->b = c->args[1];
        s->c = c->args[2];
        if (s->nvars != 1)
            ERR(r, E1147, s->h.pos, "a stride loop has one variable");
    }
    s->h.flags &= (uint8_t)~TKC_NF_STRIDE;
    s->a = rexpr(r, s->a);
    if (s->b)
        s->b = rexpr(r, s->b);
    if (s->c)
        s->c = rexpr(r, s->c);
    mark = scopebegin(r);
    for (i = 0; i < s->nvars; i++)
        declare(r, &s->vars[i], TKC_LF_LET);
    if ((s->h.op == TKC_FNUM || s->h.op == TKC_FSTRIDE || s->h.op == TKC_FENUM) && s->vars[0].local)
        s->vars[0].local->nostruct = 2;
    if (s->h.op == TKC_FARRAY && s->vars[0].local && s->a->kind == TKC_ENAME && ((tkc_EName *)(void *)s->a)->local)
        s->vars[0].local->vtype = ((tkc_EName *)(void *)s->a)->local->elem_vtype;
    r->loops++;
    rblock(r, s->body);
    r->loops--;
    scopeend(r, mark);
}

static void rstmt(R *r, tkc_Node *s)
{
    uint32_t mark, i;
    if (r->queries) {
        rqueries(r, TKC_ANN_ALIAS, s->pos);
        rqueries(r, TKC_ANN_TUPLE, s->pos);
        rqueries(r, TKC_ANN_GEN, s->pos);
    }
    switch (s->kind) {
    case TKC_SLOCAL:
        rlocal(r, (tkc_SLocal *)(void *)s);
        break;
    case TKC_SASSIGN: {
        tkc_SAssign *a = (tkc_SAssign *)(void *)s;
        if (s->op == TKC_BNONE && a->nt == 1 && a->nv == 1 && !r->C->ontype && a->targets[0]->kind == TKC_ENAME &&
            ((tkc_EName *)(void *)a->targets[0])->name == NM(r, SELF) &&
            setsself(r, ((tkc_EName *)(void *)a->targets[0])->name->bound))
            rsetself(r, a);
        else
            rassign(r, a);
    }
        break;
    case TKC_SBLOCK: /* synthesized: an annotated nonliteral default */
        rblock(r, s);
        break;
    case TKC_SEXPR: case TKC_STHROW: {
        tkc_SExpr *x = (tkc_SExpr *)(void *)s;
        x->e = rexpr(r, x->e);
        if (s->kind == TKC_STHROW)
            x->e = wrap_struct_copy(r, x->e, x->e->pos);
        break;
    }
    case TKC_SRETURN: {
        tkc_EList *l = (tkc_EList *)(void *)s;
        if (r->C->check_contracts && !r->incontract && hascontract(r->fn, TKC_AK_ENSURES) && l->n <= 1) {
            uint32_t base = r->C->stktop;
            const tkc_Attr *a;
            tkc_Node *val = l->n == 1 ? l->items[0] : mknode(r, TKC_ENIL, s->pos, sizeof(tkc_Node));
            tkc_Node *ret;
            tkc_push(r->C, mklet(r, NM(r, RESULT), val));
            for (a = r->fn->contracts; a; a = a->next)
                if (a->kind == TKC_AK_ENSURES)
                    tkc_push(r->C, mkcontractcheck(r, a, "contract violation: @ensures failed", 1));
            if (l->n == 1) {
                ret = mkreturn(r, mkname(r, NM(r, RESULT), s->pos));
            } else {
                ret = mknode(r, TKC_SRETURN, s->pos, sizeof(tkc_EList));
            }
            tkc_push(r->C, ret);
            l->h.kind = TKC_SBLOCK;
            l->n = r->C->stktop - base;
            l->items = (tkc_Node **)tkc_collect(r->C, base);
            r->incontract = 1;
            rblock(r, s);
            r->incontract = 0;
            break;
        }
        if (l->n == 1 && l->items[0]->kind == TKC_ETUPLE) {
            tkc_EList *t = (tkc_EList *)(void *)l->items[0];
            l->n = t->n;
            l->items = t->items;
        }
        if (l->n == 1 && r->fn->rtype)
            l->items[0] = rexpect(r, l->items[0], r->fn->rtype);
        else
            rlist(r, l);
        for (i = 0; i < l->n; i++) {
            tkc_Node *ri = l->items[i];
            if (ri && ri->kind != TKC_ENAME)
                l->items[i] = wrap_struct_copy(r, ri, ri->pos);
            else if (ri && ri->kind == TKC_ENAME) {
                tkc_Local *rl = ((tkc_EName *)(void *)ri)->local;
                if (rl && (rl->func != r->fn || (rl->flags & (TKC_LF_SELF | TKC_LF_CAPTURED))))
                    l->items[i] = wrap_struct_copy(r, ri, ri->pos);
            }
        }
        if (r->fn == r->main && l->n > 0 && r->returnpos == 0)
            r->returnpos = s->pos + 1;
        if ((r->fn->flags & TKC_FF_INIT) && l->n > 0)
            ERR(r, E1148, s->pos, "init cannot return a value");
        break;
    }
    case TKC_SBREAK:
        if (r->loops == 0 && r->switches == 0)
            ERR(r, E1149, s->pos, "break outside a loop or switch");
        break;
    case TKC_SCONTINUE:
        if (r->loops == 0)
            ERR(r, E1150, s->pos, "continue outside a loop");
        break;
    case TKC_SIF: {
        tkc_SIf *x = (tkc_SIf *)(void *)s;
        mark = scopebegin(r);
        rconds(r, x->conds, x->n);
        rblock(r, x->body);
        scopeend(r, mark);
        if (x->orelse) {
            if (x->orelse->kind == TKC_SIF)
                rstmt(r, x->orelse);
            else
                rblock(r, x->orelse);
        }
        break;
    }
    case TKC_SGUARD: {
        /* The bindings are visible after the guard, not in its else block
           (docs/language/control-flow.md). */
        tkc_SIf *x = (tkc_SIf *)(void *)s;
        tkc_EList *b = (tkc_EList *)(void *)x->body;
        mark = scopebegin(r);
        rconds(r, x->conds, x->n);
        scopeend(r, mark);
        rblock(r, x->body);
        if (b->n == 0 || !isexit(b->items[b->n - 1]))
            ERR(r, E1151, s->pos, "the else block of guard must end with return, throw, break or continue");
        for (i = 0; i < x->n; i++)
            if (x->conds[i].bind) {
                tkc_Local *l = x->conds[i].bind->local, *old = l->name->bound;
                if (old && old->depth == r->depth && old->func == r->fn)
                    redeclared(r, l->name, l->pos, old);
                l->depth = r->depth;
                bindlocal(r, l);
            }
        break;
    }
    case TKC_SWHILE: {
        tkc_SIf *x = (tkc_SIf *)(void *)s;
        mark = scopebegin(r);
        rconds(r, x->conds, x->n);
        r->loops++;
        rblock(r, x->body);
        r->loops--;
        scopeend(r, mark);
        break;
    }
    case TKC_SREPEAT: {
        /* The condition sees the body's locals. */
        tkc_SRepeat *x = (tkc_SRepeat *)(void *)s;
        mark = scopebegin(r);
        r->loops++;
        rstmts(r, x->body);
        r->loops--;
        x->cond = rexpr(r, x->cond);
        scopeend(r, mark);
        break;
    }
    case TKC_SFOR:
        rfor(r, (tkc_SFor *)(void *)s);
        break;
    case TKC_SSWITCH: {
        tkc_SSwitch *x = (tkc_SSwitch *)(void *)s;
        x->subj = rexpr(r, x->subj);
        r->switches++;
        for (i = 0; i < x->ncase; i++) {
            tkc_Case *c = &x->cases[i];
            mark = scopebegin(r);
            rpatterns(r, c);
            if (c->where)
                c->where = rexpr(r, c->where);
            rblock(r, c->body);
            scopeend(r, mark);
        }
        if (x->dflt)
            rblock(r, x->dflt);
        r->switches--;
        break;
    }
    case TKC_SDO: {
        tkc_SDo *x = (tkc_SDo *)(void *)s;
        rblock(r, x->body);
        for (i = 0; i < x->ncatch; i++) {
            tkc_Catch *c = &x->catches[i];
            mark = scopebegin(r);
            if (c->type)
                rtype_is(r, (tkc_EType *)(void *)c->type);
            declare(r, &c->bind, TKC_LF_LET);
            rblock(r, c->body);
            scopeend(r, mark);
        }
        break;
    }
    case TKC_SFUNC: {
        tkc_SFunc *x = (tkc_SFunc *)(void *)s;
        checkpublic(r, s);
        if (x->npath == 1) {
            tkc_Local *l = atmodule(r) ? declared(r, &x->b)
                                       : declare(r, &x->b, TKC_LF_FUNC | TKC_LF_LET);
            l->decl = x->f;
        } else {
            if (x->h.flags & TKC_NF_PUBLIC)
                ERR(r, E1152, s->pos, "a function declared into a table cannot be public");
            x->target = rexpr(r, x->target);
        }
        rfunc(r, x->f);
        break;
    }
    case TKC_STYPE: {
        tkc_SType *x = (tkc_SType *)(void *)s;
        checkpublic(r, s);
        if (x->h.op == TKC_TPROTOCOL) {
            if (!atmodule(r))
                declare(r, &x->b, TKC_LF_PROTOCOL | TKC_LF_LET);
            break;
        }
        if (x->h.op == TKC_TEXTENSION) {
            if (!atmodule(r))
                ERR(r, E1153, s->pos, "an extension must be at module level");
            x->target = rtypeuse(r, mkname(r, x->name, s->pos));
            rtypebody(r, x);
            break;
        }
        if (atmodule(r)) {
            declared(r, &x->b);
        } else {
            /* A local type: known from its declaration on. */
            tkc_Local *l = declare(r, &x->b, TKC_LF_TYPE | TKC_LF_LET);
            l->type = newtype(r, x);
            l->type->local = l;
            linktype(r, x);
            layout(r, l->type);
        }
        rtypebody(r, x);
        break;
    }
    case TKC_SIMPORT: {
        tkc_SImport *x = (tkc_SImport *)(void *)s;
        if (!atmodule(r))
            ERR(r, E1154, s->pos, "import must be at module level");
        declared(r, &x->b);
        x->root->flags |= TKC_LF_DECLARED;
        break;
    }
    default:
        ERR(r, E1155, s->pos, "unexpected statement");
    }
}

static void rstmts(R *r, tkc_Node *b)
{
    tkc_EList *l = (tkc_EList *)(void *)b;
    uint32_t i;
    for (i = 0; i < l->n; i++)
        rstmt(r, l->items[i]);
}

static void rblock(R *r, tkc_Node *b)
{
    uint32_t mark = scopebegin(r);
    rstmts(r, b);
    scopeend(r, mark);
}

/* ---- Module scope (docs/language/variables.md). ---- */

static tkc_Local *hoist(R *r, tkc_Bind *b, int flags)
{
    tkc_Local *old = b->name->bound, *l;
    if (old && old->depth == r->depth && old->func == r->fn)
        redeclared(r, b->name, b->pos, old);
    l = newlocal(r, b->name, b->pos, flags | TKC_LF_MODULE);
    bindlocal(r, l);
    b->local = l;
    return l;
}

static void hoistall(R *r, tkc_EList *body)
{
    uint32_t i, j;
    for (i = 0; i < body->n; i++) {
        tkc_Node *s = body->items[i];
        switch (s->kind) {
        case TKC_SLOCAL: {
            tkc_SLocal *x = (tkc_SLocal *)(void *)s;
            for (j = 0; j < x->nt; j++)
                hoist(r, &x->targets[j], (x->h.op & TKC_BIND_LET) ? TKC_LF_LET
                                         : r->C->repl && !(x->h.op & TKC_BIND_ASYNC) ? TKC_LF_GLOBAL : 0);
            break;
        }
        case TKC_SFUNC: {
            tkc_SFunc *x = (tkc_SFunc *)(void *)s;
            if (x->npath == 1)
                hoist(r, &x->b, TKC_LF_FUNC | TKC_LF_LET)->decl = x->f;
            break;
        }
        case TKC_STYPE: {
            tkc_SType *x = (tkc_SType *)(void *)s;
            if (x->h.op == TKC_TPROTOCOL) {
                hoist(r, &x->b, TKC_LF_PROTOCOL | TKC_LF_LET | TKC_LF_DECLARED);
            } else if (x->h.op != TKC_TEXTENSION) {
                tkc_Local *l = hoist(r, &x->b, TKC_LF_TYPE | TKC_LF_LET);
                l->type = newtype(r, x);
                l->type->local = l;
                if (r->C->repl)
                    l->type->escapes = 1; /* later entries call it as a global */
            }
            break;
        }
        case TKC_SIMPORT: {
            tkc_SImport *x = (tkc_SImport *)(void *)s, *prior;
            tkc_Name *module = x->module ? x->module : x->b.name;
            tkc_Local *l = hoist(r, &x->b, TKC_LF_IMPORT | TKC_LF_LET);
            for (prior = r->imports; prior; prior = prior->next)
                if (!x->path && !prior->path &&
                    (prior->module ? prior->module : prior->b.name) == module)
                    break;
            x->first = prior == NULL;
            x->root = prior ? prior->root : l;
            if (x->module && r->C->submodule)
                x->submodule = r->C->submodule(r->C->submoduleud, x->module->data, x->b.name->data);
            if (!prior && x->module) {
                tkc_Name *name = r->C->repl ? replroot(r, module->data, module->len) : module;
                x->root = newlocal(r, name, s->pos, TKC_LF_IMPORT | TKC_LF_LET | TKC_LF_MODULE);
            }
            if (x->module || x->root != l)
                l->value.import = x;
            x->next = r->imports;
            r->imports = x;
            break;
        }
        default:
            break;
        }
    }
    /* Then what needs every name: parents, extensions, layouts, and the
       func t.f declarations of docs/language/types.md. */
    for (i = 0; i < body->n; i++) {
        tkc_Node *s = body->items[i];
        if (s->kind == TKC_STYPE && s->op != TKC_TPROTOCOL && s->op != TKC_TEXTENSION)
            linktype(r, (tkc_SType *)(void *)s);
    }
    for (i = 0; i < body->n; i++) {
        tkc_Node *s = body->items[i];
        if (s->kind == TKC_STYPE && s->op == TKC_TEXTENSION)
            extend(r, (tkc_SType *)(void *)s);
    }
    for (i = 0; i < body->n; i++) {
        tkc_Node *s = body->items[i];
        if (s->kind == TKC_STYPE && s->op != TKC_TPROTOCOL && s->op != TKC_TEXTENSION)
            layout(r, ((tkc_SType *)(void *)s)->info);
        if (s->kind == TKC_SFUNC) {
            tkc_SFunc *x = (tkc_SFunc *)(void *)s;
            tkc_Local *l = x->path[0]->bound;
            if (x->npath == 2 && l && (l->flags & TKC_LF_MODULE)) {
                tkc_FieldFunc *ff = tkc_new(r->C, tkc_FieldFunc);
                ff->table = l;
                ff->method = (x->f->flags & TKC_FF_METHOD) != 0;
                ff->next = (tkc_FieldFunc *)x->path[1]->fields;
                x->path[1]->fields = ff;
                l->flags |= TKC_LF_FIELDS;
            }
        }
    }
}

void tkc_resolve(tkc_C *C, tkc_Func *main)
{
    R rs, *r = &rs;
    uint32_t mark;
    Pending *pd;
    memset(r, 0, sizeof *r);
    r->C = C;
    r->main = main;
    r->fn = main;
    if (C->queries && C->queries->count) {
        tkc_TypeQuery *q;
        uint32_t i = 0;
        r->queries = (tkc_TypeQuery **)tkc_arena(C, C->queries->count * sizeof(*r->queries));
        for (q = C->queries->first; q; q = q->next) r->queries[i++] = q;
        qsort(r->queries, C->queries->count, sizeof(*r->queries), queryorder);
    }
    mark = scopebegin(r);
    r->moddepth = r->depth;
    r->lastctor = &r->ctors;
    hoistall(r, (tkc_EList *)(void *)main->body);
    rstmts(r, main->body);
    {
        tkc_SType *s;
        for (s = r->ctors; s; s = s->nextctor) {
            tkc_TypeInfo *t = s->info;
            if (t->escapes || t->ispublic) {
                s->ctor = synthctor(r, s, t);
                rsynth(r, s->ctor);
            }
        }
    }
    if (r->publics && r->returnpos)
        ERR(r, E1156, r->returnpos - 1, "a module cannot both declare public names and return a value");
    for (pd = r->pending; pd; pd = pd->next)
        pd->call->h.res = (pd->local->flags & TKC_LF_ASSIGNED) ? TKC_CMETHOD : TKC_CPLAIN;
    scopeend(r, mark);
}

#endif
