/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** tork lint
** (docs/toolchain/lint.md): the lint rules, on the resolved AST and the recorded tokens.
**
** The resolver adds nodes of its own (constructors, task calls); a name
** whose source text is not that name is one of them and is skipped.
*/
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "tkt_front.h"
#include "tkt_flow.h"
#include "tkt_tools.h"

const char *tkt_rulename(int rule)
{
    const tkt_DiagnosticRule *r = tkt_lintrule(rule);
    return r ? r->context : NULL;
}

int tkt_rule(const char *name)
{
    size_t i;
    const tkt_DiagnosticRule *r;
    for (i = 0; (r = tkt_diagnosticentry(i)) != NULL; i++)
        if (r->rule >= 0 && r->state == TKT_ACTIVE &&
            (strcmp(r->context, name) == 0 || strcmp(r->code, name) == 0))
            return r->rule;
    return -1;
}

/* ---- State. ---- */

/* V_LOCAL is a let or var, the only bindings reported
   unused; V_ARG a function's parameter (UnusedParameter). */
enum { V_LOCAL, V_BIND, V_PARAM, V_LOOP, V_FUNC, V_IMPORT, V_TYPE, V_ARG };

/* NamingConvention's classes (docs/toolchain/lint.md#names). */
enum { N_NONE, N_LOWER, N_UPPER, N_VALUE, N_DEF };

typedef struct Var {
    const tkc_Local *l;
    tkc_Name *name;             /* NULL until its declaration is seen */
    uint32_t pos;
    uint8_t kind;
    uint8_t noinit;             /* a var without a value */
    uint8_t exported;           /* public */
    uint8_t unwraps;            /* if let x = x */
    uint8_t nclass;             /* N_*: the name's convention */
    uint8_t keepparam;          /* a parameter the signature fixes: never UnusedParameter */
    uint8_t apiname;            /* exported by assignment under its own name (M.Name = Name) */
    const tkc_Node *value;      /* the value it is declared with, for N_VALUE */
    uint32_t reads, writes;
    uint32_t *uses;             /* positions of written uses, for a rename */
    uint32_t nuses, capuses;
} Var;

typedef struct Glob {
    tkc_Name *name;
    uint32_t firstpos;
    uint8_t firstwrite;
    uint8_t manyfuncs;
    const tkc_Func *func;       /* the one function that uses it */
    uint32_t reads, writes;
} Glob;

typedef struct Ref {
    tkc_Name *name;
    uint32_t pos;
} Ref;

typedef struct Warn {
    int rule;
    uint32_t pos, end, seq;
    uint16_t code;
    uint8_t severity;
    char *msg;
    char *title;                /* a fix (docs/toolchain/lint.md#fixes), or NULL */
    tkt_Edit *edits;
    uint32_t nedits, capedits;
    uint8_t safe;
} Warn;

/* PreferForIn: an index loop being walked, and the xs[i] it reads. */
typedef struct ForIn {
    const tkc_SFor *loop;
    const tkc_Local *i, *xs;    /* xs NULL: a global named xsname */
    const tkc_Name *xsname;
    int bad;
    uint32_t *uses;             /* each xs[i]: its start and end, in pairs */
    uint32_t nuses, capuses;
} ForIn;
#define MAXFORIN 8

typedef struct Fn {
    const tkc_Func *f;
    uint32_t retpos;            /* first `return` with values, + 1 */
} Fn;

typedef struct Lint {
    tkt_Src *S;
    const tkt_Lint *opt;
    Var *vars;
    uint32_t nvars, capvars;
    uint32_t *vmap;             /* open addressing: index + 1 */
    uint32_t vmask;
    Glob *globs;
    uint32_t nglobs, capglobs;
    Ref *reads;                 /* global reads, for UnknownGlobal */
    uint32_t nreads, capreads;
    Warn *warns;
    uint32_t nwarns, capwarns;
    Fn fn;                      /* the function being walked */
    ForIn forin[MAXFORIN];      /* PreferForIn's loops, innermost last */
    int nforin;
    const tkc_Node *skipobj, *skipkey; /* an xs[i] read being walked */
    int argclosure;             /* the next function is a closure written as a call argument */
    int keepparams;             /* the next function's parameters are fixed by a protocol or override */
    int loopdepth;              /* enclosing loop depth inside current function (AllocInLoop) */
    int defs;                   /* a definition file */
    int oom;
} Lint;

static void *lresize(Lint *L, void *p, size_t old, size_t n)
{
    void *q = L->S->C.alloc(L->S->C.ud, p, old, n);
    if (n && !q) L->oom = 1;
    return q;
}

static void *grow(Lint *L, void *p, uint32_t *cap, size_t size)
{
    uint32_t n = *cap ? *cap * 2 : 64;
    void *np = lresize(L, p, *cap * size, n * size);
    if (np == NULL) {
        L->oom = 1;
        return NULL;
    }
    *cap = n;
    return np;
}

/* A finding; returns its index, for a fix, or -1. */
static int warn(Lint *L, int rule, uint32_t pos, const char *fmt, ...)
{
    char msg[512];
    va_list ap;
    Warn *w;
    if (!L->opt->on[rule])
        return -1;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (L->nwarns == L->capwarns) {
        Warn *p = (Warn *)grow(L, L->warns, &L->capwarns, sizeof *p);
        if (p == NULL)
            return -1;
        L->warns = p;
    }
    w = &L->warns[L->nwarns];
    memset(w, 0, sizeof *w);
    w->msg = (char *)lresize(L, NULL, 0, strlen(msg) + 1);
    if (w->msg == NULL) {
        L->oom = 1;
        return -1;
    }
    strcpy(w->msg, msg);
    w->rule = rule;
    w->pos = pos;
    w->end = tkt_spanend(L->S, pos);
    w->code = tkt_lintrule(rule)->id;
    w->severity = L->opt->severity[rule] ? L->opt->severity[rule] : TKT_WARNING;
    w->seq = L->nwarns++;
    return (int)w->seq;
}

static char *lstrdup(Lint *L, const char *s, size_t n)
{
    char *p = (char *)lresize(L, NULL, 0, n + 1);
    if (p == NULL)
        return NULL;
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

/* The fix of finding w: its title, and whether --fix may apply it. */
static void fixtitle(Lint *L, int w, int safe, const char *fmt, ...)
{
    char title[256];
    va_list ap;
    if (w < 0)
        return;
    va_start(ap, fmt);
    vsnprintf(title, sizeof title, fmt, ap);
    va_end(ap);
    L->warns[w].title = lstrdup(L, title, strlen(title));
    L->warns[w].safe = (uint8_t)safe;
}

/* An edit of finding w's fix: replace [start, end) with text (n bytes). */
static void addedit(Lint *L, int w, uint32_t start, uint32_t end, const char *text, size_t n)
{
    Warn *x;
    if (w < 0)
        return;
    x = &L->warns[w];
    if (x->nedits == x->capedits) {
        tkt_Edit *p = (tkt_Edit *)grow(L, x->edits, &x->capedits, sizeof *p);
        if (p == NULL)
            return;
        x->edits = p;
    }
    x->edits[x->nedits].start = start;
    x->edits[x->nedits].end = end;
    x->edits[x->nedits].text = lstrdup(L, text, n);
    if (x->edits[x->nedits].text)
        x->nedits++;
}

static void push(Lint *L, uint32_t **a, uint32_t *n, uint32_t *cap, uint32_t v)
{
    if (*n == *cap) {
        uint32_t *p = (uint32_t *)grow(L, *a, cap, sizeof *p);
        if (p == NULL)
            return;
        *a = p;
    }
    (*a)[(*n)++] = v;
}

static unsigned lineof(Lint *L, uint32_t pos)
{
    unsigned line, col;
    tkt_where(L->S, pos, &line, &col);
    return line;
}

/* Whether the source at pos spells name: the resolver's own nodes don't. */
static int written(Lint *L, uint32_t pos, const tkc_Name *name)
{
    const char *src = L->S->src;
    unsigned char c;
    if (pos + name->len > L->S->len || memcmp(src + pos, name->data, name->len) != 0)
        return 0;
    if (pos + name->len == L->S->len)
        return 1;
    c = (unsigned char)src[pos + name->len];
    return !(c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'));
}

static Var *var(Lint *L, const tkc_Local *l)
{
    uint32_t h, i;
    if (L->vmap == NULL || L->nvars * 2 >= L->vmask) {
        uint32_t mask = L->vmap ? L->vmask * 2 + 1 : 255, j;
        uint32_t *map = (uint32_t *)lresize(L, NULL, 0, (mask + 1) * sizeof *map);
        if (map == NULL) {
            L->oom = 1;
            return NULL;
        }
        memset(map, 0, (mask + 1) * sizeof *map);
        for (j = 0; j < L->nvars; j++) {
            h = (uint32_t)(((uintptr_t)L->vars[j].l >> 3) * 2654435761u) & mask;
            while (map[h])
                h = (h + 1) & mask;
            map[h] = j + 1;
        }
        lresize(L, L->vmap, (L->vmask + 1) * sizeof *L->vmap, 0);
        L->vmap = map;
        L->vmask = mask;
    }
    h = (uint32_t)(((uintptr_t)l >> 3) * 2654435761u) & L->vmask;
    while ((i = L->vmap[h]) != 0) {
        if (L->vars[i - 1].l == l)
            return &L->vars[i - 1];
        h = (h + 1) & L->vmask;
    }
    if (L->nvars == L->capvars) {
        Var *p = (Var *)grow(L, L->vars, &L->capvars, sizeof *p);
        if (p == NULL)
            return NULL;
        L->vars = p;
    }
    memset(&L->vars[L->nvars], 0, sizeof(Var));
    L->vars[L->nvars].l = l;
    L->vmap[h] = ++L->nvars;
    return &L->vars[L->nvars - 1];
}

static Glob *glob(Lint *L, tkc_Name *name)
{
    uint32_t i;
    for (i = 0; i < L->nglobs; i++)
        if (L->globs[i].name == name)
            return &L->globs[i];
    if (L->nglobs == L->capglobs) {
        Glob *p = (Glob *)grow(L, L->globs, &L->capglobs, sizeof *p);
        if (p == NULL)
            return NULL;
        L->globs = p;
    }
    memset(&L->globs[L->nglobs], 0, sizeof(Glob));
    L->globs[L->nglobs].name = name;
    return &L->globs[L->nglobs++];
}

/* ---- Names. ---- */

static void globalref(Lint *L, const tkc_EName *n, int write)
{
    Glob *g;
    if (!written(L, n->h.pos, n->name))
        return;
    g = glob(L, n->name);
    if (g == NULL)
        return;
    if (g->reads + g->writes == 0) {
        g->firstpos = n->h.pos;
        g->firstwrite = (uint8_t)write;
        g->func = L->fn.f;
    } else if (g->func != L->fn.f) {
        g->manyfuncs = 1;
    }
    if (write) {
        g->writes++;
        if (L->opt->known && L->opt->known(L->opt->ud, n->name->data) == 2)
            warn(L, TKT_BUILTINGLOBALWRITE, n->h.pos,
                 "built-in global '%s' is overwritten here; use a local or another name", n->name->data);
    } else {
        g->reads++;
        if (n->name->len == 1 && n->name->data[0] == '_')
            warn(L, TKT_PLACEHOLDERREAD, n->h.pos, "placeholder '_' is read here; use a named variable");
        if (L->nreads == L->capreads) {
            Ref *p = (Ref *)grow(L, L->reads, &L->capreads, sizeof *p);
            if (p == NULL)
                return;
            L->reads = p;
        }
        L->reads[L->nreads].name = n->name;
        L->reads[L->nreads++].pos = n->h.pos;
    }
}

/* Whether an import's name appears in a type annotation, which binds no
   read: Module.Type, or the module's interface (docs/language/modules.md). */
static int typeuse(Lint *L, const Var *v)
{
    uint32_t i;
    for (i = 0; i < L->S->n; i++) {
        const tkt_Item *it = &L->S->items[i];
        if (it->t == TKC_NAME && it->pos != v->pos && it->end - it->pos == v->name->len &&
            memcmp(L->S->src + it->pos, v->name->data, v->name->len) == 0)
            return 1;
    }
    return 0;
}

/* PreferForIn: a use of a loop's index or array other than an xs[i] read
   spoils the loop. */
static void foruse(Lint *L, const tkc_EName *n, const tkc_Local *local)
{
    int k;
    if ((const tkc_Node *)n == L->skipobj || (const tkc_Node *)n == L->skipkey)
        return;
    for (k = 0; k < L->nforin; k++) {
        ForIn *fi = &L->forin[k];
        if ((local && (local == fi->i || local == fi->xs)) ||
            (!local && !fi->xs && n->h.res == TKC_RGLOBAL && n->name == fi->xsname))
            fi->bad = 1;
    }
}

static void nameref(Lint *L, const tkc_EName *n, int write)
{
    Var *v;
    const tkc_Local *local = (n->h.flags & TKC_NF_SELECT) && n->h.kind == TKC_ENAME
        ? ((const tkc_ESelectedName *)(const void *)n)->alias : n->local;
    if (L->nforin)
        foruse(L, n, n->h.res == TKC_RGLOBAL ? NULL : local);
    if (n->h.res == TKC_RGLOBAL) {
        globalref(L, n, write);
        return;
    }
    if (local == NULL || (v = var(L, local)) == NULL)
        return;
    if (!written(L, n->h.pos, n->name)) {
        v->reads++; /* the resolver's own uses still use it */
        return;
    }
    if (n->name == v->name || v->name == NULL)
        push(L, &v->uses, &v->nuses, &v->capuses, n->h.pos);
    if (write)
        v->writes++;
    else
        v->reads++;
}

/* ---- NamingConvention (docs/toolchain/lint.md#names). ---- */

static int upper(int c) { return c >= 'A' && c <= 'Z'; }
static int lower(int c) { return c >= 'a' && c <= 'z'; }

static int keyword(const char *s)
{
    int t;
    for (t = TKC_FIRSTKW; t <= TKC_LASTKW; t++)
        if (strcmp(tkc_tokname(t), s) == 0)
            return 1;
    return 0;
}

/* Whether a value stands for a module or a type: require(...), a name or
   field that starts with an uppercase letter, or a keyed table literal. */
static int typeref(const tkc_Node *e)
{
    const tkc_Name *n = NULL;
    if (e == NULL)
        return 0;
    if (e->kind == TKC_ETABLE) {
        /* [name: ...]: a namespace table, as Foundation's JSON. */
        const tkc_ETable *t = (const tkc_ETable *)(const void *)e;
        uint32_t i;
        for (i = 0; i < t->n; i++)
            if (t->keys[i] && t->keys[i]->kind == TKC_ESTRING && (t->keys[i]->flags & TKC_NF_FIELDKEY))
                return 1;
        return 0;
    }
    if (e->kind == TKC_ECALL) {
        const tkc_Node *fn = ((const tkc_ECall *)(const void *)e)->fn;
        return fn->kind == TKC_ENAME && strcmp(((const tkc_EName *)(const void *)fn)->name->data, "require") == 0;
    }
    if (e->kind == TKC_ENAME)
        n = ((const tkc_EName *)(const void *)e)->name;
    else if (e->kind == TKC_EFIELD)
        n = ((const tkc_EField *)(const void *)e)->name;
    return n && upper((unsigned char)n->data[0]);
}

/* Whether a name of class cls breaks the convention; fix receives the
   corrected name, or "" when there is none. */
static int badname(const char *s, int cls, const tkc_Node *value, char *fix, size_t cap)
{
    size_t n = strlen(s), i, k = 0;
    int inner = 0, letters = 0, lowers = 0, allcaps, up, word = 0, start = 1;
    fix[0] = 0;
    if (n == 0 || s[0] == '_' || cls == N_NONE)
        return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        inner |= c == '_';
        letters += upper(c) || lower(c);
        lowers += lower(c);
    }
    allcaps = letters >= 2 && lowers == 0;
    switch (cls) {
    case N_LOWER: if (!inner && !upper((unsigned char)s[0])) return 0; break;
    case N_UPPER: if (!inner && !lower((unsigned char)s[0])) return 0; break;
    case N_VALUE: if (!inner && !(allcaps && !typeref(value))) return 0; break;
    default: if (!inner) return 0; break;
    }
    /* The words between '_' joined, each capitalized but the first; an
       all-caps name is lowered first. */
    up = cls == N_UPPER || (cls != N_LOWER && !allcaps && upper((unsigned char)s[0]));
    for (i = 0; i < n && k + 1 < cap; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '_') {
            word = 0;
            continue;
        }
        if (allcaps && upper(c))
            c = (unsigned char)(c + 32);
        if (word == 0 && (start ? up : 1) && lower(c))
            c = (unsigned char)(c - 32);
        else if (word == 0 && start && !up && upper(c))
            c = (unsigned char)(c + 32);
        start = 0;
        word++;
        fix[k++] = (char)c;
    }
    fix[k] = 0;
    if (k == 0 || strcmp(fix, s) == 0 || keyword(fix))
        fix[0] = 0;
    return 1;
}

static const char *const classword[] = {"", "lowerCamelCase", "UpperCamelCase", "lowerCamelCase", "lowerCamelCase"};

/* Reports a declared name that breaks its convention; returns the finding. */
static int checkname(Lint *L, const tkc_Name *name, uint32_t pos, int cls, const tkc_Node *value, char *fix,
                     size_t cap)
{
    const char *what = cls == N_UPPER ? "type " : "";
    if (!L->opt->on[TKT_NAMINGCONVENTION] || !written(L, pos, name) ||
        !badname(name->data, cls, value, fix, cap))
        return -1;
    if (cls == N_VALUE && upper((unsigned char)name->data[0]) && !strchr(name->data, '_'))
        return warn(L, TKT_NAMINGCONVENTION, pos, "'%s' should be lowerCamelCase%s%s%s", name->data,
                    fix[0] ? ": '" : "", fix, fix[0] ? "'" : "");
    return warn(L, TKT_NAMINGCONVENTION, pos, "%s'%s' should be %s%s%s%s", what, name->data, classword[cls],
                fix[0] ? ": '" : "", fix, fix[0] ? "'" : "");
}

/* Whether a name appears as a name token anywhere in the file. */
static int nameused(Lint *L, const char *name)
{
    uint32_t i;
    size_t n = strlen(name);
    for (i = 0; i < L->S->n; i++) {
        const tkt_Item *it = &L->S->items[i];
        if (it->t == TKC_NAME && it->end - it->pos == n && memcmp(L->S->src + it->pos, name, n) == 0)
            return 1;
    }
    return 0;
}

/* Declares a binding. same is the value bound, for `if let x = x`. */
static void declare(Lint *L, const tkc_Bind *b, int kind, int exported, const tkc_Node *same)
{
    Var *v;
    if (b->local == NULL || b->name == NULL || (v = var(L, b->local)) == NULL)
        return;
    v->name = b->name;
    v->pos = b->pos;
    v->kind = (uint8_t)kind;
    v->nclass = (uint8_t)(kind == V_LOCAL ? N_VALUE : kind == V_FUNC || kind == V_ARG ? N_LOWER
                          : kind == V_TYPE ? N_UPPER : N_NONE);
    v->exported = (uint8_t)exported;
    v->unwraps = same && same->kind == TKC_ENAME && ((const tkc_EName *)(const void *)same)->name == b->name;
    if (!written(L, b->pos, b->name))
        v->exported = 1; /* made by the resolver: never reported */
}

/* ShadowedLocal: a used local hiding another of
   the same function. */
static void shadows(Lint *L, const Var *v)
{
    const tkc_Local *sh = v->l->shadow;
    if (sh && v->reads > 0 && !v->exported && v->name->data[0] != '_' && !v->unwraps &&
        !(v->l->flags & TKC_LF_SELF) && sh->func == v->l->func && sh->pos < v->pos)
        warn(L, TKT_SHADOWEDLOCAL, v->pos, "'%s' shadows a declaration at line %u", v->name->data,
             lineof(L, sh->pos));
}

/* ---- Expressions. ---- */

static void expr(Lint *L, const tkc_Node *e);
static void function(Lint *L, const tkc_Func *f);

#define AS(T, e) ((const T *)(const void *)(e))

static int isglobal(const tkc_Node *e, const char *name)
{
    return e && e->kind == TKC_ENAME && e->res == TKC_RGLOBAL &&
           strcmp(AS(tkc_EName, e)->name->data, name) == 0;
}

/* lib.name, with lib a global. */
static const char *libfield(const tkc_Node *e, const char *lib)
{
    if (e && e->kind == TKC_EFIELD && isglobal(AS(tkc_EField, e)->obj, lib))
        return AS(tkc_EField, e)->name->data;
    return NULL;
}

static const tkc_Name *strconst(const tkc_Node *e)
{
    return e && e->kind == TKC_ESTRING && !(e->flags & TKC_NF_FIELDKEY) ? AS(tkc_EString, e)->s : NULL;
}

/* Structural equality, for DuplicateCondition. */
static int same(const tkc_Node *a, const tkc_Node *b)
{
    uint32_t i;
    if (a == NULL || b == NULL)
        return a == b;
    if (a->kind != b->kind || a->op != b->op)
        return 0;
    switch (a->kind) {
    case TKC_ENIL: case TKC_ETRUE: case TKC_EFALSE: case TKC_EVARARG:
        return 1;
    case TKC_ENUMBER: return AS(tkc_ENumber, a)->n == AS(tkc_ENumber, b)->n;
    case TKC_EINTEGER: return AS(tkc_EInteger, a)->i == AS(tkc_EInteger, b)->i;
    case TKC_ESTRING: return AS(tkc_EString, a)->s == AS(tkc_EString, b)->s;
    case TKC_ENAME:
        return AS(tkc_EName, a)->name == AS(tkc_EName, b)->name && AS(tkc_EName, a)->local == AS(tkc_EName, b)->local;
    case TKC_EFIELD: case TKC_EMEMBER: case TKC_ESUPER:
        return AS(tkc_EField, a)->name == AS(tkc_EField, b)->name && a->flags == b->flags &&
               same(AS(tkc_EField, a)->obj, AS(tkc_EField, b)->obj);
    case TKC_EINDEX:
        return same(AS(tkc_EIndex, a)->obj, AS(tkc_EIndex, b)->obj) && same(AS(tkc_EIndex, a)->key, AS(tkc_EIndex, b)->key);
    case TKC_EUNARY: case TKC_EPAREN:
        return same(AS(tkc_EUnary, a)->e, AS(tkc_EUnary, b)->e);
    case TKC_EBINARY:
        return same(AS(tkc_EBinary, a)->l, AS(tkc_EBinary, b)->l) && same(AS(tkc_EBinary, a)->r, AS(tkc_EBinary, b)->r);
    case TKC_ECALL: {
        const tkc_ECall *x = AS(tkc_ECall, a), *y = AS(tkc_ECall, b);
        if (x->n != y->n || !same(x->fn, y->fn) || (x->labels == NULL) != (y->labels == NULL))
            return 0;
        for (i = 0; i < x->n; i++)
            if (!same(x->args[i], y->args[i]) || (x->labels && x->labels[i] != y->labels[i]))
                return 0;
        return 1;
    }
    default:
        return 0;
    }
}

static const char *const opspell[] = {
    "=", "+", "-", "*", "/", "~/", "%", "^", "..", "==", "!=", "<", "<=", ">", ">=", "&&", "||", "??"
};

static void binary(Lint *L, const tkc_EBinary *b)
{
    int op = b->h.op;
    if (L->loopdepth > 0 && op == TKC_BCONCAT)
        warn(L, TKT_ALLOCINLOOP, b->h.pos, "string concatenation allocates inside a loop");
    if ((op == TKC_BAND || op == TKC_BOR) && same(b->l, b->r)) {
        unsigned line, col;
        tkt_where(L->S, b->l->pos, &line, &col);
        warn(L, TKT_DUPLICATECONDITION, b->r->pos, "condition has already been checked on column %u", col);
    }
    if (op == TKC_BOR && b->l->kind == TKC_EBINARY && b->l->op == TKC_BAND) {
        const tkc_Node *mid = AS(tkc_EBinary, b->l)->r;
        if (mid->kind == TKC_EFALSE || mid->kind == TKC_ENIL)
            warn(L, TKT_MISLEADINGANDOR, b->h.pos,
                 "'a && %s || c' always evaluates to c; use 'a ? %s : c'",
                 mid->kind == TKC_EFALSE ? "false" : "nil", mid->kind == TKC_EFALSE ? "false" : "nil");
    }
    /* Chained comparisons are a syntax error, so only `!a == b` is left. */
    if (op == TKC_BEQ || op == TKC_BNE) {
        if (b->l->kind == TKC_EUNARY && b->l->op == TKC_UNOT)
            warn(L, TKT_COMPARISONPRECEDENCE, b->h.pos,
                 "'!a %s b' is the same as '(!a) %s b'; add parentheses, or use '!(a %s b)'",
                 opspell[op], opspell[op], opspell[op]);
    }
    if (op == TKC_BEQ || op == TKC_BNE) {
        static const char *const types[] = {
            "nil", "boolean", "number", "integer", "string", "table", "function", "thread",
            "userdata", "buffer", "vector", NULL
        };
        const tkc_Node *call = NULL, *s = NULL;
        if (b->l->kind == TKC_ECALL)
            call = b->l, s = b->r;
        else if (b->r->kind == TKC_ECALL)
            call = b->r, s = b->l;
        if (call && strconst(s) && AS(tkc_ECall, call)->n == 1 && isglobal(AS(tkc_ECall, call)->fn, "type")) {
            int i;
            for (i = 0; types[i]; i++)
                if (strcmp(types[i], strconst(s)->data) == 0)
                    break;
            if (types[i] == NULL)
                warn(L, TKT_UNKNOWNTYPE, s->pos, "unknown type '%s'", strconst(s)->data);
        }
    }
    expr(L, b->l);
    expr(L, b->r);
}

/* ---- Format strings and patterns (FormatString). ---- */

static const char *checkformat(const char *s, size_t n)
{
    size_t i = 0;
    while (i < n) {
        int k;
        if (s[i++] != '%')
            continue;
        if (i < n && s[i] == '%') {
            i++;
            continue;
        }
        while (i < n && strchr("-+ #0", s[i]))
            i++;
        for (k = 0; i < n && s[i] >= '0' && s[i] <= '9'; k++)
            i++;
        if (k > 2)
            return "invalid width (at most two digits)";
        if (i < n && s[i] == '.') {
            i++;
            for (k = 0; i < n && s[i] >= '0' && s[i] <= '9'; k++)
                i++;
            if (k > 2)
                return "invalid precision (at most two digits)";
        }
        if (i >= n)
            return "unfinished format specifier";
        if (!strchr("cdiouxXeEfgGqsaA*", s[i]))
            return "invalid format specifier: must be a string format specifier or %";
        i++;
    }
    return NULL;
}

static const char *checkpattern(const char *s, size_t n, int *caps)
{
    size_t i = 0;
    int open[32], depth = 0, opened = 0;
    while (i < n) {
        char c = s[i++];
        if (c == '%') {
            if (i >= n)
                return "pattern ends with '%'";
            c = s[i++];
            if (c == 'b') {
                if (i + 2 > n)
                    return "'%b' needs two characters";
                i += 2;
            } else if (c == 'f') {
                if (i >= n || s[i] != '[')
                    return "'%f' needs a set in brackets";
            } else if (c >= '1' && c <= '9') {
                int k = c - '0', j;
                if (k > opened)
                    return "back reference to a capture that does not exist";
                for (j = 0; j < depth; j++)
                    if (open[j] == k)
                        return "back reference to a capture that is not closed";
            }
        } else if (c == '[') {
            if (i < n && s[i] == '^')
                i++;
            if (i < n && s[i] == ']')
                i++; /* a ] first is a character of the set */
            while (i < n && s[i] != ']') {
                if (s[i] == '%')
                    i++;
                i++;
            }
            if (i >= n)
                return "unfinished set: expected ']'";
            i++;
        } else if (c == '(') {
            if (depth == 32)
                return "too many captures";
            opened++;
            if (i < n && s[i] == ')')
                i++; /* a position capture */
            else
                open[depth++] = opened;
        } else if (c == ')') {
            if (depth == 0)
                return "unexpected ')'";
            depth--;
        }
    }
    if (depth > 0)
        return "unfinished capture: expected ')'";
    if (caps)
        *caps = opened;
    return NULL;
}

static const char *checkreplacement(const char *s, size_t n, int caps)
{
    size_t i;
    for (i = 0; i < n; i++) {
        if (s[i] != '%')
            continue;
        if (++i >= n)
            return "replacement ends with '%'";
        if (s[i] == '%')
            continue;
        if (s[i] < '0' || s[i] > '9')
            return "'%' in a replacement must be followed by a digit or '%'";
        if (s[i] - '0' > (caps > 0 ? caps : 1))
            return "replacement refers to a capture that does not exist";
    }
    return NULL;
}

static const char *checkpack(const char *s, size_t n)
{
    size_t i = 0;
    while (i < n) {
        char c = s[i++];
        int digits = 0;
        unsigned size = 0;
        if (!strchr("<>=!bBhHlLjJTiIfdnszxXc ", c))
            return "unknown option in a pack format";
        while (i < n && s[i] >= '0' && s[i] <= '9') {
            size = size * 10 + (unsigned)(s[i++] - '0');
            digits++;
        }
        if (digits && !strchr("!iIsXc", c))
            return "only '!', 'i', 'I', 's', 'c' and 'X' take a size";
        if (c == 'c' && !digits)
            return "'c' needs a size";
        if ((c == 'i' || c == 'I') && digits && (size < 1 || size > 16))
            return "integer size must be from 1 to 16";
        if (c == 'X' && (i >= n || s[i] == ' '))
            return "'X' needs an option to align to";
    }
    return NULL;
}

static const char *checkdate(const char *s, size_t n)
{
    size_t i = 0;
    if (i < n && s[i] == '!')
        i++;
    if (i + 1 < n + 1 && n - i >= 2 && s[i] == '*' && s[i + 1] == 't')
        return NULL;
    for (; i < n; i++) {
        if (s[i] != '%')
            continue;
        if (++i >= n)
            return "format ends with '%'";
        if (!strchr("aAbBcdHIjmMpSUwWxXyYZ%", s[i]))
            return "invalid conversion in a date format";
    }
    return NULL;
}

/* The first label of a call of type value T, before the compiler's rewrite
   of T(label: x) to T.label(x) (docs/language/functions.md#labeled-initializers). */
static const char *typelabel(const tkc_ECall *c, const char *t)
{
    if (c->labels && c->labels[0] && isglobal(c->fn, t))
        return c->labels[0]->data;
    return NULL;
}

/* Formats and patterns given as constants (docs/library/README.md):
   String.format, Buffer.packing, Buffer.packedSize, b.unpacked, os.date and
   the string methods whose names say "match". */
static void formatcheck(Lint *L, const tkc_ECall *c)
{
    const char *name = NULL, *err = NULL;
    const tkc_Node *subject = NULL, *arg1 = NULL, *arg2 = NULL;
    const tkc_Name *s;
    int caps = 0;
    if ((name = libfield(c->fn, "String")) != NULL || (name = typelabel(c, "String")) != NULL ||
        (name = libfield(c->fn, "Buffer")) != NULL || (name = typelabel(c, "Buffer")) != NULL) {
        subject = c->n > 0 ? c->args[0] : NULL;
    } else if (c->h.res == TKC_CMETHOD && c->fn->kind == TKC_EFIELD) {
        name = AS(tkc_EField, c->fn)->name->data;
        subject = AS(tkc_EField, c->fn)->obj;
        arg1 = c->n > 0 ? c->args[0] : NULL;
        arg2 = c->n > 1 ? c->args[1] : NULL;
    } else if ((name = libfield(c->fn, "OS")) != NULL && strcmp(name, "date") == 0) {
        if (c->n > 0 && (s = strconst(c->args[0])) != NULL && (err = checkdate(s->data, s->len)) != NULL)
            warn(L, TKT_FORMATSTRING, c->args[0]->pos, "invalid date format: %s", err);
        return;
    } else {
        return;
    }
    if (strcmp(name, "format") == 0 && c->h.res != TKC_CMETHOD) {
        if ((s = strconst(subject)) != NULL && (err = checkformat(s->data, s->len)) != NULL)
            warn(L, TKT_FORMATSTRING, subject->pos, "invalid format string: %s", err);
    } else if ((strcmp(name, "packing") == 0 || strcmp(name, "packedSize") == 0) && c->h.res != TKC_CMETHOD) {
        if ((s = strconst(subject)) != NULL && (err = checkpack(s->data, s->len)) != NULL)
            warn(L, TKT_FORMATSTRING, subject->pos, "invalid pack format: %s", err);
    } else if (strcmp(name, "unpacked") == 0 && c->h.res == TKC_CMETHOD) {
        if ((s = strconst(arg1)) != NULL && (err = checkpack(s->data, s->len)) != NULL)
            warn(L, TKT_FORMATSTRING, arg1->pos, "invalid pack format: %s", err);
    } else if (c->h.res == TKC_CMETHOD &&
               (strcmp(name, "firstMatch") == 0 || strcmp(name, "rangeOfFirstMatch") == 0 ||
                strcmp(name, "matches") == 0 || strcmp(name, "replacingMatches") == 0)) {
        if ((s = strconst(arg1)) != NULL && (err = checkpattern(s->data, s->len, &caps)) != NULL)
            warn(L, TKT_FORMATSTRING, arg1->pos, "invalid pattern: %s", err);
        else if (s && strcmp(name, "replacingMatches") == 0 && (s = strconst(arg2)) != NULL &&
                 (err = checkreplacement(s->data, s->len, caps)) != NULL)
            warn(L, TKT_FORMATSTRING, arg2->pos, "invalid replacement: %s", err);
    }
}

static int isconst(const tkc_Node *e, double v)
{
    return e && ((e->kind == TKC_ENUMBER && AS(tkc_ENumber, e)->n == v) ||
                 (e->kind == TKC_EINTEGER && (double)AS(tkc_EInteger, e)->i == v));
}

/* #t, with t the same expression. */
static int islength(const tkc_Node *e, const tkc_Node *t)
{
    return e && e->kind == TKC_EUNARY && e->op == TKC_ULEN && same(AS(tkc_EUnary, e)->e, t);
}

/* TableOperations, without types: the insert and remove methods and
   Array(repeating:count:) (docs/language/values.md#table-methods). */
static void tableops(Lint *L, const tkc_ECall *c)
{
    tkc_Node *const *a = c->args;
    const tkc_Node *t;
    const char *f;
    static const char zero[] = "%s uses index 0, but arrays start at 1";
    if (isglobal(c->fn, "Array") && c->n == 2) {
        const tkc_Node *v = a[0];
        if (v->kind == TKC_EPAREN && (v->flags & TKC_NF_CAST))
            v = AS(tkc_EUnary, v)->e;
        if (v->kind == TKC_EARRAY || v->kind == TKC_ETABLE)
            warn(L, TKT_TABLEOPERATIONS, v->pos,
                 "Array(repeating:count:) puts this one table in every item; make one per item with a for loop");
        return;
    }
    if (c->h.res != TKC_CMETHOD || c->fn->kind != TKC_EFIELD)
        return;
    f = AS(tkc_EField, c->fn)->name->data;
    t = AS(tkc_EField, c->fn)->obj;
    if (strcmp(f, "insert") == 0 && c->n == 2) {
        if (isconst(a[1], 0))
            warn(L, TKT_TABLEOPERATIONS, a[1]->pos, zero, "insert");
        else if (islength(a[1], t))
            warn(L, TKT_TABLEOPERATIONS, a[1]->pos, "insert puts the value before the last item; use append to add it at the end");
        else if (a[1]->kind == TKC_EBINARY && a[1]->op == TKC_BADD && islength(AS(tkc_EBinary, a[1])->l, t) &&
                 isconst(AS(tkc_EBinary, a[1])->r, 1))
            warn(L, TKT_TABLEOPERATIONS, a[1]->pos, "insert at the end is append, which is faster");
    } else if (strcmp(f, "remove") == 0 && c->n == 1) {
        if (isconst(a[0], 0))
            warn(L, TKT_TABLEOPERATIONS, a[0]->pos, zero, "remove");
        else if (islength(a[0], t))
            warn(L, TKT_TABLEOPERATIONS, a[0]->pos, "remove at the end is removeLast, which is faster");
        else if (a[0]->kind == TKC_EBINARY && a[0]->op == TKC_BSUB && islength(AS(tkc_EBinary, a[0])->l, t) &&
                 isconst(AS(tkc_EBinary, a[0])->r, 1))
            warn(L, TKT_TABLEOPERATIONS, a[0]->pos, "remove takes the item before the last one, which is likely a bug");
    }
}

static int is_scalar_tname(const tkc_Name *n)
{
    if (!n)
        return 0;
    return strcmp(n->data, "Double") == 0 || strcmp(n->data, "Int") == 0 ||
           strcmp(n->data, "Number") == 0 || strcmp(n->data, "Bool") == 0 ||
           strcmp(n->data, "Vector") == 0;
}

static int member_is_scalar(const tkc_Member *m)
{
    if (m->vtype != NULL && m->vtype->is_value)
        return 1;
    if (m->tname != NULL)
        return is_scalar_tname(m->tname);
    if (m->value != NULL) {
        switch (m->value->kind) {
        case TKC_ENUMBER:
        case TKC_EINTEGER:
        case TKC_ETRUE:
        case TKC_EFALSE:
            return 1;
        default:
            return 0;
        }
    }
    return 0;
}

static int has_subclass_in(const tkc_Node *n, const tkc_TypeInfo *ti)
{
    uint32_t i;
    if (!n)
        return 0;
    if (n->kind == TKC_SBLOCK) {
        const tkc_EList *b = AS(tkc_EList, n);
        for (i = 0; i < b->n; i++)
            if (has_subclass_in(b->items[i], ti))
                return 1;
    } else if (n->kind == TKC_STYPE) {
        const tkc_SType *st = AS(tkc_SType, n);
        if (st->info && st->info->parent == ti)
            return 1;
    }
    return 0;
}

static int class_struct_eligible(Lint *L, const tkc_TypeInfo *ti)
{
    uint32_t i;
    if (!ti || ti->kind != TKC_TCLASS || ti->is_value || ti->parent || ti->parentexpr ||
        ti->hasdeinit || ti->hassub || ti->nfields == 0)
        return 0;
    for (i = 0; i < ti->nfields; i++)
        if (!member_is_scalar(ti->fields[i]))
            return 0;
    if (L->S->main && has_subclass_in(L->S->main->body, ti))
        return 0;
    return 1;
}

/* PreferForIn: a change through xs[i] (xs[i].x = v, or a mutating method) spoils
   the loop: a struct element is a constant copy in `for x in xs`. */
static void forchange(Lint *L, const tkc_Node *path)
{
    while (L->nforin) {
        if (path->kind == TKC_EFIELD) {
            path = AS(tkc_EField, path)->obj;
        } else if (path->kind == TKC_EUNARY || path->kind == TKC_EPAREN) {
            path = AS(tkc_EUnary, path)->e;
        } else if (path->kind == TKC_EINDEX) {
            const tkc_EIndex *x = AS(tkc_EIndex, path);
            if (x->obj->kind == TKC_ENAME && x->key->kind == TKC_ENAME) {
                const tkc_EName *key = AS(tkc_EName, x->key);
                foruse(L, key, key->h.res == TKC_RGLOBAL ? NULL : key->local);
            }
            path = x->obj;
        } else {
            return;
        }
    }
}

/* Whether the source declares a `mutating func` with this name. */
static int ismutating(Lint *L, const tkc_Name *name)
{
    uint32_t i;
    for (i = 0; i + 2 < L->S->n; i++) {
        const tkt_Item *t = &L->S->items[i];
        if (t[1].t == TKC_FUNC && t[0].t == TKC_NAME && t[0].end - t[0].pos == 8 &&
            memcmp(L->S->src + t[0].pos, "mutating", 8) == 0 && t[2].end - t[2].pos == name->len &&
            memcmp(L->S->src + t[2].pos, name->data, name->len) == 0)
            return 1;
    }
    return 0;
}

static void call(Lint *L, const tkc_ECall *c)
{
    uint32_t i;
    if (L->loopdepth > 0 && c->h.res == TKC_CCTOR && c->type &&
        c->type->kind == TKC_TCLASS && !c->type->is_value) {
        if (class_struct_eligible(L, c->type))
            warn(L, TKT_ALLOCINLOOP, c->h.pos,
                 "constructing class '%s' allocates on the heap inside a loop (all fields are scalar; consider 'struct')",
                 c->type->name->data);
        else
            warn(L, TKT_ALLOCINLOOP, c->h.pos,
                 "constructing class '%s' allocates on the heap inside a loop",
                 c->type->name->data);
    }
    formatcheck(L, c);
    tableops(L, c);
    if (L->nforin && c->fn->kind == TKC_EFIELD && ismutating(L, AS(tkc_EField, c->fn)->name))
        forchange(L, AS(tkc_EField, c->fn)->obj);
    expr(L, c->fn);
    for (i = 0; i < c->n; i++) {
        L->argclosure = c->args[i]->kind == TKC_EFUNC;
        expr(L, c->args[i]);
        L->argclosure = 0;
    }
}

/* IntegerParsing: a hexadecimal or binary literal beyond 64
   bits, which is clamped to 2^64. */
static void number(Lint *L, const tkc_Node *e)
{
    const char *s = L->S->src + e->pos, *p, *end = L->S->src + L->S->len;
    int bits = 0, hex;
    if (e->kind != TKC_ENUMBER || s + 1 >= end || s[0] != '0' || ((s[1] | 32) != 'x' && (s[1] | 32) != 'b'))
        return;
    hex = (s[1] | 32) == 'x';
    for (p = s + 2; p < end; p++) {
        int d;
        if (*p == '_')
            continue;
        if (*p >= '0' && *p <= '9')
            d = *p - '0';
        else if (hex && (*p | 32) >= 'a' && (*p | 32) <= 'f')
            d = (*p | 32) - 'a' + 10;
        else
            break;
        if (bits == 0) {
            while (d >> bits)
                bits++;
        } else {
            bits += hex ? 4 : 1;
        }
    }
    if (bits > 64)
        warn(L, TKT_INTEGERPARSING, e->pos, "%s literal %.*s is beyond 64 bits and is clamped to 2^64",
             hex ? "hexadecimal" : "binary", (int)(p - s), s);
}

static void table(Lint *L, const tkc_ETable *t)
{
    uint32_t i, j;
    for (i = 0; i < t->n; i++) {
        const tkc_Node *k = t->keys[i];
        for (j = 0; j < i; j++)
            if (k->kind == t->keys[j]->kind && same(k, t->keys[j]) && k->kind != TKC_ECALL) {
                if (k->kind == TKC_ESTRING)
                    warn(L, TKT_TABLELITERAL, k->pos, "table key '%s' is given twice; the first is at line %u",
                         AS(tkc_EString, k)->s->data, lineof(L, t->keys[j]->pos));
                else
                    warn(L, TKT_TABLELITERAL, k->pos, "table key is given twice; the first is at line %u",
                         lineof(L, t->keys[j]->pos));
                break;
            }
        if (!(k->flags & TKC_NF_FIELDKEY))
            expr(L, k);
        expr(L, t->vals[i]);
    }
}

static void expr(Lint *L, const tkc_Node *e)
{
    if (L->S->work) L->S->work(L->S->workud);
    uint32_t i;
    if (e == NULL || L->oom)
        return;
    switch (e->kind) {
    case TKC_ENUMBER:
    case TKC_EINTEGER:
        number(L, e);
        break;
    case TKC_ENAME:
        nameref(L, AS(tkc_EName, e), 0);
        break;
    case TKC_EFIELD:
    case TKC_ESUPER:
    case TKC_EMEMBER:
        if (e->kind == TKC_EFIELD && (e->flags & TKC_NF_SELECT)) {
            const tkc_ESelected *a = AS(tkc_ESelected, e);
            tkc_EName n;
            memset(&n, 0, sizeof n);
            n.h = *e;
            n.h.res = TKC_RLOCAL;
            n.name = a->field.name;
            n.local = a->alias;
            nameref(L, &n, 0);
        } else
            expr(L, AS(tkc_EField, e)->obj);
        break;
    case TKC_EINDEX: {
        const tkc_EIndex *x = AS(tkc_EIndex, e);
        int k, hit = 0;
        for (k = 0; k < L->nforin && x->obj->kind == TKC_ENAME && x->key->kind == TKC_ENAME; k++) {
            ForIn *fi = &L->forin[k];
            const tkc_EName *o = AS(tkc_EName, x->obj), *key = AS(tkc_EName, x->key);
            if (key->local == fi->i && key->h.res != TKC_RGLOBAL &&
                (fi->xs ? o->h.res != TKC_RGLOBAL && o->local == fi->xs
                        : o->h.res == TKC_RGLOBAL && o->name == fi->xsname)) {
                uint32_t at = tkt_find(L->S, x->key->pos) + 1;
                if (at < L->S->n && L->S->items[at].t == TKC_RBRACKET) {
                    push(L, &fi->uses, &fi->nuses, &fi->capuses, x->obj->pos);
                    push(L, &fi->uses, &fi->nuses, &fi->capuses, L->S->items[at].end);
                    hit = 1;
                } else {
                    fi->bad = 1;
                }
            }
        }
        if (hit) {
            L->skipobj = x->obj;
            L->skipkey = x->key;
        }
        expr(L, x->obj);
        expr(L, x->key);
        if (hit)
            L->skipobj = L->skipkey = NULL;
        break;
    }
    case TKC_ECALL:
        call(L, AS(tkc_ECall, e));
        break;
    case TKC_EUNARY:
    case TKC_EPAREN:
        expr(L, AS(tkc_EUnary, e)->e);
        break;
    case TKC_EBINARY:
        binary(L, AS(tkc_EBinary, e));
        break;
    case TKC_EIS:
        expr(L, AS(tkc_EIs, e)->e);
        expr(L, AS(tkc_EIs, e)->type);
        break;
    case TKC_ETYPE:
        if (e->op == 0)
            expr(L, AS(tkc_EType, e)->path); /* not a builtin type */
        break;
    case TKC_ETERNARY:
        expr(L, AS(tkc_ETernary, e)->c);
        expr(L, AS(tkc_ETernary, e)->a);
        expr(L, AS(tkc_ETernary, e)->b);
        break;
    case TKC_EINTERP:
        if (L->loopdepth > 0)
            warn(L, TKT_ALLOCINLOOP, e->pos, "string interpolation allocates inside a loop");
        for (i = 0; i < AS(tkc_EList, e)->n; i++)
            expr(L, AS(tkc_EList, e)->items[i]);
        break;
    case TKC_ETUPLE:
        for (i = 0; i < AS(tkc_EList, e)->n; i++)
            expr(L, AS(tkc_EList, e)->items[i]);
        break;
    case TKC_EARRAY:
        if (L->loopdepth > 0)
            warn(L, TKT_ALLOCINLOOP, e->pos, "array literal allocates on the heap inside a loop");
        for (i = 0; i < AS(tkc_EList, e)->n; i++)
            expr(L, AS(tkc_EList, e)->items[i]);
        break;
    case TKC_ETABLE:
        if (L->loopdepth > 0)
            warn(L, TKT_ALLOCINLOOP, e->pos, "table literal allocates on the heap inside a loop");
        table(L, AS(tkc_ETable, e));
        break;
    case TKC_EFUNC:
        if (L->loopdepth > 0)
            warn(L, TKT_ALLOCINLOOP, e->pos, "closure literal allocates inside a loop");
        function(L, AS(tkc_EFunc, e)->f);
        break;
    default:
        break;
    }
}

static void target(Lint *L, const tkc_Node *t)
{
    if (t->kind == TKC_ENAME) {
        nameref(L, AS(tkc_EName, t), 1);
    } else if (t->kind == TKC_EINDEX && L->nforin) {
        /* xs[i] = v writes xs: plain uses, which spoil PreferForIn. */
        expr(L, AS(tkc_EIndex, t)->obj);
        expr(L, AS(tkc_EIndex, t)->key);
    } else {
        if (t->kind == TKC_EFIELD)
            forchange(L, t);
        expr(L, t);
    }
}

/* ---- Statements. ---- */

#define T_RETURN TKT_RETURN
#define T_THROW TKT_THROW
#define T_BREAK TKT_BREAK
#define T_CONTINUE TKT_CONTINUE
#define T_LOOP TKT_LOOP

static int stmt(Lint *L, const tkc_Node *s, const tkc_Node *block);

static const char *endspell(int t)
{
    return (t & T_RETURN) ? "returns" : (t & T_THROW) ? "throws" : (t & T_BREAK) ? "breaks" : "continues";
}

typedef struct Defined {
    const tkc_SFunc *f;
} Defined;

static int sameflat(const tkc_SFunc *a, const tkc_SFunc *b)
{
    uint32_t i;
    if (a->npath != b->npath)
        return 0;
    for (i = 0; i < a->npath; i++)
        if (a->path[i] != b->path[i])
            return 0;
    return 1;
}

static int block(Lint *L, const tkc_Node *b)
{
    const tkc_EList *l = AS(tkc_EList, b);
    uint32_t i, j;
    int term = 0;
    if (b == NULL)
        return 0;
    for (i = 0; i < l->n && !L->oom; i++) {
        const tkc_Node *s = l->items[i];
        int t;
        if (s->kind == TKC_SFUNC && AS(tkc_SFunc, s)->npath > 1)
            for (j = 0; j < i; j++)
                if (l->items[j]->kind == TKC_SFUNC && sameflat(AS(tkc_SFunc, l->items[j]), AS(tkc_SFunc, s))) {
                    char path[256];
                    size_t n = 0;
                    uint32_t k;
                    for (k = 0; k < AS(tkc_SFunc, s)->npath && n < sizeof path - 1; k++)
                        n += (size_t)snprintf(path + n, sizeof path - n, "%s%s", k ? "." : "",
                                              AS(tkc_SFunc, s)->path[k]->data);
                    warn(L, TKT_DUPLICATEFUNCTION, s->pos, "function '%s' is already declared at line %u", path,
                         lineof(L, l->items[j]->pos));
                    break;
                }
        t = stmt(L, s, b);
        if (t && !term) {
            term = t;
            /* A loop is not reported, nor error() before a last return. */
            if (t == T_THROW && s->kind == TKC_SEXPR && i + 2 == l->n && l->items[i + 1]->kind == TKC_SRETURN)
                continue;
            if (i + 1 < l->n && t != T_LOOP)
                warn(L, TKT_UNREACHABLECODE, l->items[i + 1]->pos,
                     "unreachable code (the statement before always %s)", endspell(t));
        }
    }
    return term;
}

static void conds(Lint *L, const tkc_Cond *c, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        expr(L, c[i].e);
        if (c[i].bind)
            declare(L, c[i].bind, V_BIND, 0, c[i].e);
    }
}

static int ifchain(Lint *L, const tkc_SIf *x)
{
    const tkc_SIf *links[64];
    int nlinks = 0, t1, t2;
    const tkc_SIf *k;
    uint32_t i;
    int j;
    /* DuplicateCondition: a test an earlier link of the chain made. */
    for (k = x; k && nlinks < 64; k = k->orelse && k->orelse->kind == TKC_SIF ? AS(tkc_SIf, k->orelse) : NULL)
        links[nlinks++] = k;
    if (links[0] == x)
        for (j = 1; j < nlinks; j++)
            for (i = 0; i < links[j]->n; i++) {
                int a;
                uint32_t b;
                if (links[j]->conds[i].bind)
                    continue;
                for (a = 0; a < j; a++)
                    for (b = 0; b < links[a]->n; b++)
                        if (!links[a]->conds[b].bind && same(links[a]->conds[b].e, links[j]->conds[i].e)) {
                            warn(L, TKT_DUPLICATECONDITION, links[j]->conds[i].e->pos,
                                 "condition has already been checked on line %u",
                                 lineof(L, links[a]->conds[b].e->pos));
                            goto next;
                        }
            next:;
            }
    conds(L, x->conds, x->n);
    t1 = block(L, x->body);
    if (x->orelse == NULL)
        t2 = 0;
    else if (x->orelse->kind == TKC_SIF)
        t2 = stmt(L, x->orelse, NULL);
    else
        t2 = block(L, x->orelse);
    return tkt_flowbranches(t1, t2) ? t1 | t2 : 0;
}

static int isnum(const tkc_Node *e, double *v)
{
    if (e == NULL)
        return 0;
    if (e->kind == TKC_ENUMBER) {
        *v = AS(tkc_ENumber, e)->n;
        return 1;
    }
    if (e->kind == TKC_EINTEGER) {
        *v = (double)AS(tkc_EInteger, e)->i;
        return 1;
    }
    if (e->kind == TKC_EUNARY && e->op == TKC_UNEG && isnum(AS(tkc_EUnary, e)->e, v)) {
        *v = -*v;
        return 1;
    }
    return 0;
}

static void forrange(Lint *L, const tkc_SFor *x)
{
    double a, b, c;
    int excl = (x->h.flags & TKC_NF_EXCL) != 0;
    if (x->h.op == TKC_FNUM) {
        if (isnum(x->a, &a) && isnum(x->b, &b) && a > b)
            warn(L, TKT_FORRANGE, x->a->pos, "the range goes down, so the loop never runs; count down with stride(from:%s:by: -1)",
                 excl ? "to" : "through");
        else if (isnum(x->a, &a) && isnum(x->b, &b) && excl && a == b)
            warn(L, TKT_FORRANGE, x->a->pos, "the range is empty, so the loop never runs");
        else if (x->a->kind == TKC_EUNARY && x->a->op == TKC_ULEN && isnum(x->b, &b))
            warn(L, TKT_FORRANGE, x->a->pos,
                 "the range counts up from a length to %g, so the loop runs at most once; count down with stride(from:through:by: -1)", b);
        else if (isnum(x->a, &a) && a == 0 && x->b->kind == TKC_EUNARY && x->b->op == TKC_ULEN)
            warn(L, TKT_FORRANGE, x->a->pos, "the loop starts at 0, but arrays start at 1");
    } else if (x->h.op == TKC_FSTRIDE && isnum(x->a, &a) && isnum(x->b, &b) && isnum(x->c, &c)) {
        if (c == 0)
            warn(L, TKT_FORRANGE, x->c->pos, "a stride of 0 never reaches the end");
        else if ((c > 0 && (excl ? a >= b : a > b)) || (c < 0 && (excl ? a <= b : a < b)))
            warn(L, TKT_FORRANGE, x->a->pos, "the stride goes away from its end, so the loop never runs");
    }
}

static int switchstmt(Lint *L, const tkc_SSwitch *x)
{
    uint32_t i, j, k;
    int covered = L->S->coverage && L->S->coverage(L->S->flowud, &x->h) == 1;
    int all = x->dflt != NULL || covered, term = 0, t;
    expr(L, x->subj);
    for (i = 0; i < x->ncase; i++) {
        const tkc_Case *c = &x->cases[i];
        for (j = 0; j < c->npat; j++) {
            const tkc_Pat *p = &c->pats[j];
            switch (p->kind) {
            case TKC_PEXPR: expr(L, p->a); break;
            case TKC_PRANGE: expr(L, p->a); expr(L, p->b); break;
            case TKC_PLET: declare(L, &p->bind, V_BIND, 0, NULL); break;
            case TKC_PIS: expr(L, p->a); break;
            case TKC_PCASE:
                for (k = 0; k < p->nbind; k++) {
                    if (p->binds[k].kind == TKC_PBLET)
                        declare(L, &p->binds[k].b, V_BIND, 0, NULL);
                    else if (p->binds[k].kind == TKC_PBEXPR)
                        expr(L, p->binds[k].e);
                }
                break;
            }
        }
        expr(L, c->where);
        t = block(L, c->body);
        if (L->S->coverage && L->S->coverage(L->S->flowud, c->body) == 2) continue;
        if (t == 0 || (t & T_BREAK))
            all = 0;
        term |= t;
    }
    if (x->dflt) {
        t = block(L, x->dflt);
        if (!covered) {
            if (t == 0 || (t & T_BREAK)) all = 0;
            term |= t;
        }
    }
    return all ? term : 0;
}

/* ---- PreferForIn. ---- */

/* `for i in 1...#xs` or `for i in 1..<#xs + 1` over a name xs: starts
   tracking its uses, returning its index, or -1. */
static int forinstart(Lint *L, const tkc_SFor *x)
{
    const tkc_Node *len = x->b;
    const tkc_EName *xs;
    ForIn *fi;
    double one;
    if (!L->opt->on[TKT_PREFERFORIN] || x->h.op != TKC_FNUM || x->nvars != 1 || x->vars[0].local == NULL ||
        x->vars[0].name == NULL || x->c || !isnum(x->a, &one) || one != 1 || L->nforin == MAXFORIN)
        return -1;
    if (x->h.flags & TKC_NF_EXCL) {
        double plus;
        if (len->kind != TKC_EBINARY || len->op != TKC_BADD || !isnum(AS(tkc_EBinary, len)->r, &plus) || plus != 1)
            return -1;
        len = AS(tkc_EBinary, len)->l;
    }
    if (len->kind != TKC_EUNARY || len->op != TKC_ULEN || AS(tkc_EUnary, len)->e->kind != TKC_ENAME)
        return -1;
    xs = AS(tkc_EName, AS(tkc_EUnary, len)->e);
    if (!written(L, xs->h.pos, xs->name))
        return -1;
    fi = &L->forin[L->nforin];
    memset(fi, 0, sizeof *fi);
    fi->loop = x;
    fi->i = x->vars[0].local;
    fi->xs = xs->h.res == TKC_RGLOBAL ? NULL : xs->local;
    fi->xsname = xs->name;
    return L->nforin++;
}

/* The loop's element name: the singular of xs, or xsElement. */
static void elementname(const tkc_Name *xs, char *out, size_t cap)
{
    size_t n = xs->len;
    if (n > 1 && xs->data[n - 1] == 's' && xs->data[n - 2] != 's')
        snprintf(out, cap, "%.*s", (int)(n - 1), xs->data);
    else
        snprintf(out, cap, "%sElement", xs->data);
}

static void forinend(Lint *L, int k)
{
    ForIn *fi = &L->forin[k];
    const tkc_SFor *x = fi->loop;
    L->nforin = k;
    if (!fi->bad && fi->nuses > 0 && !tkt_breaks(x->body)) {
        char name[128], head[300];
        const tkc_Node *last = (x->h.flags & TKC_NF_EXCL) ? AS(tkc_EBinary, x->b)->r : AS(tkc_EUnary, x->b)->e;
        int w, ok;
        uint32_t u;
        elementname(fi->xsname, name, sizeof name);
        ok = !keyword(name) && !nameused(L, name);
        w = warn(L, TKT_PREFERFORIN, x->h.pos, "this loop only reads '%s[%s]': write 'for %s in %s'", fi->xsname->data,
                 x->vars[0].name->data, ok ? name : "x", fi->xsname->data);
        if (ok && w >= 0) {
            int n = snprintf(head, sizeof head, "%s in %s", name, fi->xsname->data);
            if (n > 0 && (size_t)n < sizeof head) {
                fixtitle(L, w, 1, "Write 'for %s in %s'", name, fi->xsname->data);
                addedit(L, w, x->vars[0].pos, tkt_spanend(L->S, last->pos), head, (size_t)n);
                for (u = 0; u + 1 < fi->nuses; u += 2)
                    addedit(L, w, fi->uses[u], fi->uses[u + 1], name, strlen(name));
            }
        }
    }
    lresize(L, fi->uses, fi->capuses * sizeof *fi->uses, 0);
    fi->uses = NULL;
}

/* ---- EmptyCatch. ---- */

static void emptycatch(Lint *L, const tkc_Catch *c)
{
    const tkt_Src *S = L->S;
    uint32_t i;
    if (c->body == NULL || c->body->kind != TKC_SBLOCK || AS(tkc_EList, c->body)->n > 0)
        return;
    i = tkt_find(S, c->body->pos);
    if (i >= S->n || S->items[i].t != TKC_LBRACE)
        return;
    for (i++; i < S->n && S->items[i].t != TKC_RBRACE; i++)
        if (S->items[i].t == TKC_COMMENT)
            return; /* the reason is written down */
    warn(L, TKT_EMPTYCATCH, c->pos, "this catch discards every error; handle it, say why in a comment, or use 'try?'");
}

/* ---- Members. ---- */

/* Whether a method of type x may have its parameters fixed by a protocol:
   a type it names after `:` declares a method of that name, or is not
   declared in this file. */
static int conforms(Lint *L, const tkc_SType *x, const tkc_Name *name)
{
    const tkc_EList *body = AS(tkc_EList, L->S->main->body);
    uint32_t i, j, k;
    for (i = 0; i < x->ninh; i++) {
        const tkc_Node *path = AS(tkc_EType, x->inherits[i])->path;
        const tkc_Name *inh = path && path->kind == TKC_ENAME ? AS(tkc_EName, path)->name : NULL;
        int found = 0;
        if (inh == NULL)
            return 1;
        for (j = 0; j < body->n; j++) {
            const tkc_SType *t;
            if (body->items[j]->kind != TKC_STYPE)
                continue;
            t = AS(tkc_SType, body->items[j]);
            if ((t->name ? t->name : t->b.name) != inh)
                continue;
            found = 1;
            if (t->h.op == TKC_TPROTOCOL)
                for (k = 0; k < t->nmem; k++)
                    if (t->mems[k].name == name)
                        return 1;
        }
        if (!found)
            return 1;
    }
    return 0;
}

static void member(Lint *L, const tkc_SType *x, const tkc_Member *m)
{
    char fix[128];
    if (m->name && (m->kind == TKC_MFUNC || m->kind == TKC_MCASE))
        checkname(L, m->name, m->pos, N_LOWER, NULL, fix, sizeof fix);
    else if (m->name && m->kind == TKC_MPROP)
        checkname(L, m->name, m->pos, N_VALUE, m->value, fix, sizeof fix);
    expr(L, m->value);
    L->keepparams = (m->flags & TKC_MF_OVERRIDE) || x->h.op == TKC_TPROTOCOL || m->kind == TKC_MOP ||
                    (m->name && x->ninh > 0 && conforms(L, x, m->name));
    if (m->f)
        function(L, m->f);
    L->keepparams = x->h.op == TKC_TPROTOCOL;
    if (m->f2)
        function(L, m->f2);
    L->keepparams = 0;
}


static int stmt(Lint *L, const tkc_Node *s, const tkc_Node *blk)
{
    if (L->S->work) L->S->work(L->S->workud);
    uint32_t i;
    int pub = (s->flags & TKC_NF_PUBLIC) != 0;
    (void)blk;
    switch (s->kind) {
    case TKC_SLOCAL: {
        const tkc_SLocal *x = AS(tkc_SLocal, s);
        for (i = 0; i < x->nv; i++)
            expr(L, x->vals[i]);
        for (i = 0; i < x->nt; i++) {
            declare(L, &x->targets[i], V_LOCAL, pub, x->nt == 1 && x->nv == 1 ? x->vals[0] : NULL);
            if (x->targets[i].local) {
                Var *v = var(L, x->targets[i].local);
                if (v && x->nv == 0)
                    v->noinit = 1;
                if (v)
                    v->value = x->nt == x->nv ? x->vals[i] : NULL;
            }
        }
        if (x->nv > 0 && x->nt != x->nv) {
            const tkc_Node *last = x->vals[x->nv - 1];
            if (x->nv > x->nt)
                warn(L, TKT_UNBALANCEDASSIGNMENT, s->pos, "%u values are bound to %u name%s; the rest are unused",
                     (unsigned)x->nv, (unsigned)x->nt, x->nt == 1 ? "" : "s");
            else if (last->kind != TKC_ECALL && last->kind != TKC_EVARARG &&
                     !(last->kind == TKC_EUNARY && (last->op == TKC_UAWAIT || last->op == TKC_UTRY || last->op == TKC_UTRYQ)))
                warn(L, TKT_UNBALANCEDASSIGNMENT, s->pos, "%u value%s bound to %u names, so the rest are nil; add 'nil' to say so",
                     (unsigned)x->nv, x->nv == 1 ? " is" : "s are", (unsigned)x->nt);
        }
        return 0;
    }
    case TKC_SASSIGN: {
        const tkc_SAssign *x = AS(tkc_SAssign, s);
        if (x->nt == 1 && x->nv == 1 && x->targets[0]->kind == TKC_EFIELD && L->fn.f == L->S->main) {
            /* M.Name = Name, or M.Name = f(Name): the export's name is the module's API. */
            const tkc_Node *val = x->vals[0];
            if (val->kind == TKC_ECALL && AS(tkc_ECall, val)->n == 1)
                val = AS(tkc_ECall, val)->args[0];
            if (val->kind == TKC_ENAME && AS(tkc_EField, x->targets[0])->name == AS(tkc_EName, val)->name &&
                AS(tkc_EName, val)->local) {
                Var *v = var(L, AS(tkc_EName, val)->local);
                if (v)
                    v->apiname = 1;
            }
        }
        for (i = 0; i < x->nv; i++)
            expr(L, x->vals[i]);
        for (i = 0; i < x->nt; i++)
            target(L, x->targets[i]);
        if (L->loopdepth > 0 && x->h.op == TKC_BCONCAT)
            warn(L, TKT_ALLOCINLOOP, s->pos, "string concatenation allocates inside a loop");
        if (x->nv > 0 && x->nt != x->nv && x->h.op == TKC_BNONE) {
            const tkc_Node *last = x->vals[x->nv - 1];
            if (x->nv > x->nt)
                warn(L, TKT_UNBALANCEDASSIGNMENT, s->pos, "%u values are assigned to %u target%s; the rest are unused",
                     (unsigned)x->nv, (unsigned)x->nt, x->nt == 1 ? "" : "s");
            else if (last->kind != TKC_ECALL && last->kind != TKC_EVARARG)
                warn(L, TKT_UNBALANCEDASSIGNMENT, s->pos, "%u value%s assigned to %u targets, so the rest are nil; add 'nil' to say so",
                     (unsigned)x->nv, x->nv == 1 ? " is" : "s are", (unsigned)x->nt);
        }
        return 0;
    }
    case TKC_SEXPR: {
        const tkc_Node *e = AS(tkc_SExpr, s)->e;
        expr(L, e);
        return tkt_exitcall(e) ? T_THROW : 0;
    }
    case TKC_STHROW:
        expr(L, AS(tkc_SExpr, s)->e);
        return T_THROW;
    case TKC_SRETURN: {
        const tkc_EList *x = AS(tkc_EList, s);
        for (i = 0; i < x->n; i++)
            expr(L, x->items[i]);
        if (x->n > 0 && L->fn.retpos == 0)
            L->fn.retpos = s->pos + 1;
        for (i = 0; i < (uint32_t)L->nforin; i++)
            L->forin[i].bad = 1;
        return T_RETURN;
    }
    case TKC_SBREAK:
        return T_BREAK;
    case TKC_SCONTINUE:
        return T_CONTINUE;
    case TKC_SIF:
        return ifchain(L, AS(tkc_SIf, s));
    case TKC_SGUARD: {
        const tkc_SIf *x = AS(tkc_SIf, s);
        for (i = 0; i < x->n; i++)
            expr(L, x->conds[i].e);
        block(L, x->body);
        for (i = 0; i < x->n; i++)
            if (x->conds[i].bind)
                declare(L, x->conds[i].bind, V_BIND, 0, x->conds[i].e);
        return 0;
    }
    case TKC_SWHILE: {
        const tkc_SIf *x = AS(tkc_SIf, s);
        L->loopdepth++;
        conds(L, x->conds, x->n);
        block(L, x->body);
        L->loopdepth--;
        return x->n == 1 && !x->conds[0].bind && x->conds[0].e->kind == TKC_ETRUE && !tkt_breaks(x->body) ? T_LOOP : 0;
    }
    case TKC_SREPEAT: {
        const tkc_SRepeat *x = AS(tkc_SRepeat, s);
        int t;
        L->loopdepth++;
        t = block(L, x->body);
        expr(L, x->cond);
        L->loopdepth--;
        if (x->cond->kind == TKC_ETRUE && !tkt_breaks(x->body))
            return T_LOOP;
        return t & (T_RETURN | T_THROW) && !(t & (T_BREAK | T_CONTINUE)) ? t : 0;
    }
    case TKC_SFOR: {
        const tkc_SFor *x = AS(tkc_SFor, s);
        int k;
        forrange(L, x);
        expr(L, x->a);
        expr(L, x->b);
        expr(L, x->c);
        for (i = 0; i < x->nvars; i++)
            declare(L, &x->vars[i], V_LOOP, 0, NULL);
        k = forinstart(L, x);
        L->loopdepth++;
        block(L, x->body);
        L->loopdepth--;
        if (k >= 0)
            forinend(L, k);
        return 0;
    }
    case TKC_SSWITCH:
        return switchstmt(L, AS(tkc_SSwitch, s));
    case TKC_SDO: {
        const tkc_SDo *x = AS(tkc_SDo, s);
        int t = block(L, x->body);
        for (i = 0; i < x->ncatch; i++) {
            const tkc_Catch *c = &x->catches[i];
            int tc;
            expr(L, c->type);
            declare(L, &c->bind, V_PARAM, 0, NULL);
            emptycatch(L, c);
            tc = block(L, c->body);
            t = t && tc ? t | tc : 0;
        }
        return t;
    }
    case TKC_SBLOCK:
        return block(L, s);
    case TKC_SFUNC: {
        const tkc_SFunc *x = AS(tkc_SFunc, s);
        if (L->loopdepth > 0)
            warn(L, TKT_ALLOCINLOOP, s->pos, "nested function declaration allocates a closure inside a loop");
        if (x->npath == 1)
            declare(L, &x->b, V_FUNC, pub, NULL);
        else
            expr(L, AS(tkc_EField, x->target)->obj);
        function(L, x->f);
        return 0;
    }
    case TKC_STYPE: {
        const tkc_SType *x = AS(tkc_SType, s);
        if (x->h.op != TKC_TEXTENSION)
            declare(L, &x->b, V_TYPE, pub, NULL);
        else
            expr(L, x->target);
        /* Raw types and protocols after `:` are names, not reads. */
        for (i = 0; i < x->ninh; i++) {
            const tkc_Node *path = AS(tkc_EType, x->inherits[i])->path;
            if (!(path->kind == TKC_ENAME && path->res == TKC_RGLOBAL && !(x->info && x->info->parentexpr == path)))
                expr(L, path);
        }
        for (i = 0; i < x->nmem; i++)
            member(L, x, &x->mems[i]);
        return 0;
    }
    case TKC_SIMPORT:
        declare(L, &AS(tkc_SImport, s)->b, V_IMPORT, 0, NULL);
        return 0;
    default:
        return 0;
    }
}

static void function(Lint *L, const tkc_Func *f)
{
    Fn saved = L->fn;
    int saved_loop = L->loopdepth;
    uint32_t i;
    int t;
    int keep = L->keepparams || L->argclosure || !f->body || (f->flags & TKC_FF_DOLLAR);
    L->keepparams = L->argclosure = 0;
    L->loopdepth = 0;
    L->fn.f = f;
    L->fn.retpos = 0;
    for (i = 0; i < f->nparams; i++) {
        expr(L, f->params[i].def);
        declare(L, &f->params[i].b, V_ARG, 0, NULL);
        if (f->params[i].b.local) {
            Var *v = var(L, f->params[i].b.local);
            if (v)
                v->keepparam = (uint8_t)(keep || (i == 0 && (f->flags & TKC_FF_METHOD)));
        }
    }
    t = block(L, f->body);
    if (L->fn.retpos && !(t & (T_RETURN | T_THROW | T_LOOP)) && !(f->flags & (TKC_FF_EXPRBODY | TKC_FF_INIT | TKC_FF_DEINIT)) &&
        f->body && f->name)
        warn(L, TKT_IMPLICITRETURN, f->pos,
             "function '%s' can reach its end and return no values, though it returns values at line %u; add a return at its end",
             f->name->data, lineof(L, L->fn.retpos - 1));
    else if (L->fn.retpos && !(t & (T_RETURN | T_THROW | T_LOOP)) && !(f->flags & (TKC_FF_EXPRBODY | TKC_FF_INIT | TKC_FF_DEINIT)) &&
             f->body && f->parent)
        warn(L, TKT_IMPLICITRETURN, f->pos,
             "this closure can reach its end and return no values, though it returns values at line %u; add a return at its end",
             lineof(L, L->fn.retpos - 1));
    L->fn = saved;
    L->loopdepth = saved_loop;
}

/* ---- Tokens: MultilineStatement. ---- */

static int contafter(const tkt_Item *a, int inner)
{
    switch (a->t) {
    case TKC_COMMA: return inner != TKC_LPAREN && inner != TKC_LBRACKET;
    case TKC_QUESTION: return (a->flags & TKC_TF_SP) != 0;
    case TKC_DOT: case TKC_ASSIGN: case TKC_ADDEQ: case TKC_SUBEQ: case TKC_MULEQ: case TKC_DIVEQ:
    case TKC_IDIVEQ: case TKC_MODEQ: case TKC_POWEQ: case TKC_CONCATEQ: case TKC_COALESCEEQ:
    case TKC_EQ: case TKC_NE: case TKC_LE: case TKC_GE: case TKC_AND: case TKC_OR: case TKC_COALESCE:
    case TKC_ARROW: case TKC_FATARROW: case TKC_CONCAT: case TKC_STAR: case TKC_SLASH: case TKC_IDIV: case TKC_PERCENT:
    case TKC_CARET: case TKC_PLUS: case TKC_MINUS: case TKC_LT: case TKC_GT: case TKC_PIPE: case TKC_AMP:
        return 1;
    default:
        return 0;
    }
}

static void multiline(Lint *L)
{
    const tkt_Src *S = L->S;
    uint8_t kinds[1024];
    unsigned cols[1024];
    int depth = 0;
    uint32_t i;
    const tkt_Item *prev = NULL;
    unsigned line = 0;
    cols[0] = 1;
    kinds[0] = 0;
    for (i = 0; i < S->n && S->items[i].t != TKC_EOF; i++) {
        const tkt_Item *it = &S->items[i];
        unsigned l, c;
        if (it->t == TKC_COMMENT)
            continue;
        tkt_where(S, it->pos, &l, &c);
        if (l != line && depth < 1024) {
            int cont = prev && (contafter(prev, kinds[depth]) ||
                                ((it->t == TKC_DOT || it->t == TKC_QDOT) &&
                                 !(prev->t == TKC_COMMA || prev->t == TKC_LPAREN || prev->t == TKC_LBRACKET || prev->t == TKC_COLON)) ||
                                (it->t != TKC_MINUS && it->t != TKC_NOT && it->t != TKC_DOT && contafter(it, 0) && it->t != TKC_COMMA));
            if (it->t == TKC_RBRACE || it->t == TKC_RPAREN || it->t == TKC_RBRACKET)
                cont = 0;
            if (!cont)
                cols[depth] = c;
            else if (c <= cols[depth])
                warn(L, TKT_MULTILINESTATEMENT, it->pos,
                     "the statement continues on a line that is not indented deeper than its first line");
            line = l;
        }
        if (it->t == TKC_LBRACE || it->t == TKC_LPAREN || it->t == TKC_LBRACKET) {
            if (++depth < 1024) {
                /* An import group's `{` (after `.`) lists names, as `[` does. */
                kinds[depth] = it->t == TKC_LBRACE && prev && prev->t == TKC_DOT ? TKC_LBRACKET : it->t;
                cols[depth] = 0;
            }
        } else if ((it->t == TKC_RBRACE || it->t == TKC_RPAREN || it->t == TKC_RBRACKET) && depth > 0) {
            depth--;
        } else if (it->t == TKC_ISTART) {
            depth++;
            if (depth < 1024) {
                kinds[depth] = TKC_LPAREN;
                cols[depth] = 0;
            }
        } else if (it->t == TKC_IEND && depth > 0) {
            depth--;
        }
        prev = it;
    }
}

/* ---- UndocumentedPublic (docs/toolchain/lint.md#public-declarations). ---- */

#define MAXDOCPARAMS 32

typedef struct DocCheck {
    Lint *L;
    uint32_t *seen;             /* names already checked, by position */
    uint32_t nseen, capseen;
} DocCheck;

/* A comment line's text after `///` and one space. */
static const char *docline(const tkt_Src *S, const tkt_Item *it, size_t *n)
{
    const char *s = S->src + it->pos + 3;
    *n = it->end - it->pos - 3;
    if (*n > 0 && *s == ' ')
        s++, (*n)--;
    return s;
}

static int startswith(const char *s, size_t n, const char *prefix)
{
    size_t k = strlen(prefix);
    return n >= k && memcmp(s, prefix, k) == 0;
}

/* The parameter names in a parenthesized list from item open, with no
   name ("") where a type is written without one; returns the count, or
   -1 when there is no list. */
static int sigparams(const tkt_Src *S, uint32_t open, uint32_t end, int typed, const char **names, size_t *lens,
                     uint32_t *close)
{
    uint32_t i, first = open + 1, colon = 0;
    int depth = 0, n = 0;
    if (open >= end || S->items[open].t != TKC_LPAREN)
        return -1;
    for (i = open; i < end; i++) {
        int t = S->items[i].t;
        if (t == TKC_COMMENT)
            continue;
        if (t == TKC_LPAREN || t == TKC_LBRACKET || t == TKC_LBRACE || t == TKC_LT)
            depth++;
        else if (t == TKC_RPAREN || t == TKC_RBRACKET || t == TKC_RBRACE || t == TKC_GT)
            depth--;
        if (depth == 1 && t == TKC_COLON && !colon)
            colon = i;
        if ((depth == 1 && t == TKC_COMMA) || depth == 0) {
            if (i > first && n < MAXDOCPARAMS) {
                /* `label name: T`, `_ name: T`, `name: T`; a bare `name` in a declaration. */
                uint32_t at = 0;
                if (colon && colon > first)
                    at = colon - 1;
                else if (!typed && i == first + 1 && S->items[first].t == TKC_NAME)
                    at = first;
                if (S->items[first].t == TKC_ELLIPSIS && i == first + 1) {
                    /* a bare `...`: no parameter to describe */
                } else if (at && S->items[at].t == TKC_NAME) {
                    names[n] = S->src + S->items[at].pos;
                    lens[n++] = S->items[at].end - S->items[at].pos;
                } else if (at && S->items[at].t == TKC_SELF) {
                    /* self is never described */
                } else {
                    names[n] = "";
                    lens[n++] = 0;
                }
            }
            first = i + 1;
            colon = 0;
            if (depth == 0) {
                *close = i;
                return n;
            }
        }
    }
    return -1;
}

/* Whether a function without a declared result returns a value: an
   expression body that is not a call, or a `return` with a value. */
static int returnsvalue(const tkc_Node *s)
{
    uint32_t i;
    if (s == NULL)
        return 0;
    switch (s->kind) {
    case TKC_SRETURN:
        return AS(tkc_EList, s)->n > 0;
    case TKC_SBLOCK:
        for (i = 0; i < AS(tkc_EList, s)->n; i++)
            if (returnsvalue(AS(tkc_EList, s)->items[i]))
                return 1;
        return 0;
    case TKC_SIF:
        return returnsvalue(AS(tkc_SIf, s)->body) || returnsvalue(AS(tkc_SIf, s)->orelse);
    case TKC_SGUARD: case TKC_SWHILE:
        return returnsvalue(AS(tkc_SIf, s)->body);
    case TKC_SREPEAT:
        return returnsvalue(AS(tkc_SRepeat, s)->body);
    case TKC_SFOR:
        return returnsvalue(AS(tkc_SFor, s)->body);
    case TKC_SSWITCH: {
        const tkc_SSwitch *x = AS(tkc_SSwitch, s);
        for (i = 0; i < x->ncase; i++)
            if (returnsvalue(x->cases[i].body))
                return 1;
        return returnsvalue(x->dflt);
    }
    case TKC_SDO: {
        const tkc_SDo *x = AS(tkc_SDo, s);
        for (i = 0; i < x->ncatch; i++)
            if (returnsvalue(x->catches[i].body))
                return 1;
        return returnsvalue(x->body);
    }
    default:
        return 0;
    }
}

static int bodyvalue(const tkc_Func *f)
{
    if (f->flags & TKC_FF_EXPRBODY) {
        const tkc_EList *b = AS(tkc_EList, f->body);
        const tkc_Node *e = b->n == 1 && b->items[0]->kind == TKC_SRETURN && AS(tkc_EList, b->items[0])->n == 1
                                ? AS(tkc_EList, b->items[0])->items[0] : NULL;
        while (e && e->kind == TKC_EUNARY && (e->op == TKC_UTRY || e->op == TKC_UAWAIT))
            e = AS(tkc_EUnary, e)->e;
        return e && e->kind != TKC_ECALL;
    }
    return returnsvalue(f->body);
}

/* The editor-only fix of a declaration with no comment: a skeleton to fill in. */
static void skeleton(Lint *L, int w, uint32_t start, const char **names, const size_t *lens, int nparams,
                     int needret, int needthrow)
{
    const char *src = L->S->src;
    uint32_t at = L->S->items[start].pos, line = at;
    char text[2048], indent[64];
    size_t n = 0, ni;
    int k, named = 0;
    while (line > 0 && src[line - 1] != '\n')
        line--;
    ni = at - line < sizeof indent - 1 ? at - line : sizeof indent - 1;
    memcpy(indent, src + line, ni);
    indent[ni] = 0;
    for (k = 0; k < nparams; k++)
        named += lens[k] > 0;
#define ADD(...) (n += (size_t)snprintf(text + n, n < sizeof text ? sizeof text - n : 0, __VA_ARGS__))
    ADD("%s/// <#summary#>\n", indent);
    if (named || needret || needthrow)
        ADD("%s///\n", indent);
    if (named == 1) {
        for (k = 0; k < nparams; k++)
            if (lens[k])
                ADD("%s/// - Parameter %.*s: <#description#>\n", indent, (int)lens[k], names[k]);
    } else if (named > 1) {
        ADD("%s/// - Parameters:\n", indent);
        for (k = 0; k < nparams; k++)
            if (lens[k])
                ADD("%s///   - %.*s: <#description#>\n", indent, (int)lens[k], names[k]);
    }
    if (needret)
        ADD("%s/// - Returns: <#description#>\n", indent);
    if (needthrow)
        ADD("%s/// - Throws: <#description#>\n", indent);
#undef ADD
    if (n >= sizeof text)
        return;
    fixtitle(L, w, 0, "Add a documentation comment");
    addedit(L, w, line, line, text, n);
}

static void doccheck(void *ud, const tkt_DocEntry *e)
{
    DocCheck *dc = (DocCheck *)ud;
    Lint *L = dc->L;
    const tkt_Src *S = L->S;
    const char *names[MAXDOCPARAMS], *documented[MAXDOCPARAMS];
    size_t lens[MAXDOCPARAMS], dlens[MAXDOCPARAMS];
    int nparams = -1, ndoc = 0, returns = 0, throws = 0, summary = 0, inlist = 0, needret = 0, needthrow = 0, k, j;
    uint32_t i, at, open, close = 0;
    char name[128];
    for (i = 0; i < dc->nseen; i++)
        if (dc->seen[i] == e->pos)
            return;
    push(L, &dc->seen, &dc->nseen, &dc->capseen, e->pos);
    snprintf(name, sizeof name, "%.*s", (int)e->len, e->name);
    /* The comment's markup. */
    for (i = e->comment; i < e->start; i++) {
        size_t n;
        const char *s;
        if (S->items[i].t != TKC_COMMENT)
            continue;
        s = docline(S, &S->items[i], &n);
        if (!summary && n > 0 && !startswith(s, n, "- "))
            summary = 1;
        if (startswith(s, n, "- Parameters:")) {
            inlist = 1;
        } else if (startswith(s, n, "- Parameter ")) {
            const char *p = s + 12, *c = memchr(p, ':', n - 12);
            inlist = 0;
            if (c && ndoc < MAXDOCPARAMS)
                documented[ndoc] = p, dlens[ndoc++] = (size_t)(c - p);
        } else if (inlist && n > 4 && s[0] == ' ' && s[1] == ' ' && s[2] == '-' && s[3] == ' ') {
            const char *p = s + 4, *c = memchr(p, ':', n - 4);
            if (c && ndoc < MAXDOCPARAMS)
                documented[ndoc] = p, dlens[ndoc++] = (size_t)(c - p);
        } else if (startswith(s, n, "- ")) {
            inlist = 0;
            returns |= startswith(s, n, "- Returns:");
            throws |= startswith(s, n, "- Throws:");
        } else if (n == 0 || (s[0] != ' ')) {
            inlist = inlist && n > 0 && s[0] == ' ';
        }
    }
    /* The signature: the parameter list after the name, or after `name:` in a type. */
    at = tkt_find(S, e->pos);
    open = at + 1;
    if (open < e->end && S->items[open].t == TKC_COLON)
        open++;
    if (e->f) {
        while (open < e->end && S->items[open].t != TKC_LPAREN)
            open++;
    } else if (!e->typed) {
        open = e->end; /* a type, property or constant: only its summary */
    }
    nparams = sigparams(S, open, e->end, e->typed, names, lens, &close);
    if (e->f) {
        /* A function's parameters are its own: `func`, `init`, or a closure after `=`. */
        nparams = 0;
        for (k = 0; k < e->f->nparams && nparams < MAXDOCPARAMS; k++) {
            const tkc_Bind *b = &e->f->params[k].b;
            if ((k == 0 && (e->f->flags & TKC_FF_METHOD)) || b->name == NULL || strcmp(b->name->data, "self") == 0 ||
                strcmp(b->name->data, "_") == 0)
                continue;
            names[nparams] = b->name->data;
            lens[nparams++] = b->name->len;
        }
    }
    if (nparams >= 0) {
        int depth = 0, arrow = 0;
        uint32_t r = 0;
        for (i = close ? close + 1 : e->end; i < e->end; i++) {
            int t = S->items[i].t;
            if (t == TKC_LPAREN || t == TKC_LBRACKET || t == TKC_LT)
                depth++;
            else if (t == TKC_RPAREN || t == TKC_RBRACKET || t == TKC_GT)
                depth--;
            if (t == TKC_NAME && S->items[i].end - S->items[i].pos == 6 &&
                memcmp(S->src + S->items[i].pos, "throws", 6) == 0)
                needthrow = 1;
            if (depth == 0 && t == TKC_ARROW && !arrow)
                arrow = 1, r = i + 1;
        }
        if (arrow) {
            /* `-> ()` and `-> Void` are no result. */
            /* `-> ()`, `-> Void` and `-> Never` return nothing to describe. */
            int empty = (r + 1 < e->end && S->items[r].t == TKC_LPAREN && S->items[r + 1].t == TKC_RPAREN) ||
                        (r < e->end && S->items[r].t == TKC_NAME && S->items[r].end - S->items[r].pos == 4 &&
                         memcmp(S->src + S->items[r].pos, "Void", 4) == 0) ||
                        (r < e->end && S->items[r].t == TKC_NAME && S->items[r].end - S->items[r].pos == 5 &&
                         memcmp(S->src + S->items[r].pos, "Never", 5) == 0);
            needret = !empty;
        } else if (!e->f) {
            nparams = -1; /* not a function type: a parenthesized type */
        } else if (!(e->f->flags & (TKC_FF_INIT | TKC_FF_DEINIT)) && e->f->body) {
            needret = bodyvalue(e->f);
        }
    }
    if (e->f && (e->f->flags & TKC_FF_THROWS))
        needthrow = 1;
    if (e->comment == e->start) {
        int w = warn(L, TKT_UNDOCUMENTEDPUBLIC, e->pos, "'%s' has no documentation comment", name);
        if (w >= 0)
            skeleton(L, w, e->start, names, lens, nparams, needret, needthrow);
        return;
    }
    if (!summary) {
        warn(L, TKT_UNDOCUMENTEDPUBLIC, e->pos, "the documentation of '%s' has no summary", name);
        return;
    }
    /* An operator or a subscript needs only its summary: its operands are the type's values. */
    if (strcmp(name, "subscript") == 0 || !(name[0] == '_' || upper((unsigned char)name[0]) || lower((unsigned char)name[0])))
        return;
    if (nparams >= 0) {
        for (k = 0; k < nparams; k++) {
            int found = lens[k] == 0;
            for (j = 0; j < ndoc && !found; j++)
                found = dlens[j] == lens[k] && memcmp(documented[j], names[k], lens[k]) == 0;
            if (!found)
                warn(L, TKT_UNDOCUMENTEDPUBLIC, e->pos, "the documentation of '%s' does not describe parameter '%.*s'",
                     name, (int)lens[k], names[k]);
        }
        int variadic = e->f && (e->f->flags & (TKC_FF_VARARG | TKC_FF_PACK));
        for (i = open; close && i < close; i++)
            variadic |= S->items[i].t == TKC_ELLIPSIS;
        for (j = 0; j < ndoc && !variadic; j++) {
            int found = 0, unnamed = 0;
            for (k = 0; k < nparams && !found; k++) {
                found = lens[k] == dlens[j] && memcmp(documented[j], names[k], lens[k]) == 0;
                unnamed += lens[k] == 0;
            }
            /* A type's unnamed parameters: only a list longer than the type's is wrong. */
            if (!found && (unnamed == 0 || j >= nparams))
                warn(L, TKT_UNDOCUMENTEDPUBLIC, e->pos,
                     "the documentation of '%s' describes parameter '%.*s', which it does not have", name,
                     (int)dlens[j], documented[j]);
        }
    }
    if (needret && !returns)
        warn(L, TKT_UNDOCUMENTEDPUBLIC, e->pos, "the documentation of '%s' does not describe its result", name);
    if (needthrow && !throws)
        warn(L, TKT_UNDOCUMENTEDPUBLIC, e->pos, "the documentation of '%s' does not describe what it throws", name);
}

/* NamingConvention in a definition file (docs/toolchain/lint.md#names). */
static void defname(void *ud, const tkt_DocEntry *e)
{
    DocCheck *dc = (DocCheck *)ud;
    Lint *L = dc->L;
    char name[128], fix[128];
    int cls = e->f && e->member ? N_LOWER : N_DEF, w = -1;
    snprintf(name, sizeof name, "%.*s", (int)e->len, e->name);
    if (!L->opt->on[TKT_NAMINGCONVENTION] || e->len == 0 || !badname(name, cls, NULL, fix, sizeof fix))
        return;
    w = warn(L, TKT_NAMINGCONVENTION, e->pos, "'%s' should be %s%s%s%s", name, cls == N_LOWER ? "lowerCamelCase" : "camelCase",
             fix[0] ? ": '" : "", fix, fix[0] ? "'" : "");
    (void)w;
}

static void docrules(Lint *L)
{
    DocCheck dc;
    memset(&dc, 0, sizeof dc);
    dc.L = L;
    if (L->opt->on[TKT_UNDOCUMENTEDPUBLIC]) {
        if (L->defs) {
            tkt_docvisit(L->S, TKT_DOCDEFS, doccheck, &dc);
        } else {
            tkt_docvisit(L->S, TKT_DOCPUBLIC, doccheck, &dc);
            tkt_docvisit(L->S, TKT_DOCMODULE, doccheck, &dc);
        }
    }
    if (L->defs) {
        const tkc_EList *body = AS(tkc_EList, L->S->main->body);
        uint32_t i;
        dc.nseen = 0;
        tkt_docvisit(L->S, TKT_DOCDEFS, defname, &dc);
        for (i = 0; i < body->n; i++)
            if (body->items[i]->kind == TKC_STYPE && AS(tkc_SType, body->items[i])->h.op != TKC_TEXTENSION) {
                const tkc_SType *x = AS(tkc_SType, body->items[i]);
                char fix[128];
                if (x->b.name)
                    checkname(L, x->b.name, x->b.pos, N_UPPER, NULL, fix, sizeof fix);
            }
    }
    lresize(L, dc.seen, dc.capseen * sizeof *dc.seen, 0);
}

/* ---- The pass. ---- */

static int bypos(const void *a, const void *b)
{
    const Warn *x = (const Warn *)a, *y = (const Warn *)b;
    if (x->pos != y->pos)
        return x->pos < y->pos ? -1 : 1;
    return x->seq < y->seq ? -1 : x->seq > y->seq;
}

/* NamingConvention of a declared local, with its rename when it is the
   file's own (docs/toolchain/lint.md#fixes). */
static void localname(Lint *L, const Var *v)
{
    char fix[128];
    int w = checkname(L, v->name, v->pos, v->apiname && v->nclass == N_LOWER ? N_VALUE : v->nclass, v->value,
                      fix, sizeof fix);
    uint32_t u;
    if (w < 0 || !fix[0] || v->exported || (v->kind != V_LOCAL && v->kind != V_FUNC) || nameused(L, fix))
        return;
    fixtitle(L, w, 1, "Rename '%s' to '%s'", v->name->data, fix);
    addedit(L, w, v->pos, v->pos + v->name->len, fix, strlen(fix));
    for (u = 0; u < v->nuses; u++)
        if (v->uses[u] != v->pos)
            addedit(L, w, v->uses[u], v->uses[u] + v->name->len, fix, strlen(fix));
}

/* UnusedImport's fix: the import's lines, from the line of `import` (at a)
   to the line of the import's last token (ending at z), when they hold only
   the import. */
static void importline(Lint *L, int w, uint32_t a, uint32_t z)
{
    const char *src = L->S->src;
    uint32_t k;
    while (a > 0 && src[a - 1] != '\n')
        a--;
    while (z < L->S->len && src[z] != '\n')
        z++;
    for (k = a; k < z && (src[k] == ' ' || src[k] == '\t'); k++)
        ;
    if (z - k < 7 || memcmp(src + k, "import ", 7) != 0 || memchr(src + k, ';', z - k))
        return;
    if (z < L->S->len)
        z++;
    fixtitle(L, w, 1, "Remove the unused import");
    addedit(L, w, a, z, "", 0);
}

/* Whether the import name at pos is used: read, or named in a type. */
static int importused(Lint *L, uint32_t pos)
{
    uint32_t i;
    for (i = 0; i < L->nvars; i++) {
        const Var *v = &L->vars[i];
        if (v->name && v->kind == V_IMPORT && v->pos == pos)
            return v->reads > 0 || v->exported || typeuse(L, v);
    }
    return 1;
}

/* UnusedImport's fix for the name of item i (docs/toolchain/lint.md#fixes).
   In import M.{a, b} (docs/language/modules.md#selective-imports) it
   removes the name and a comma, or the statement when no name of it is used;
   a group holding a comment gets no fix. */
static void importfix(Lint *L, int w, uint32_t pos)
{
    const tkt_Item *it = L->S->items;
    uint32_t n = L->S->n, i = tkt_find(L->S, pos), open, close, k;
    if (i >= n || it[i].pos != pos)
        return;
    for (open = i; open > 0 && (it[open - 1].t == TKC_NAME || it[open - 1].t == TKC_COMMA); open--)
        ;
    if (open < 4 || it[open - 1].t != TKC_LBRACE) {
        if (i > 0 && (it[i - 1].t == TKC_IMPORT || it[i - 1].t == TKC_AS || it[i - 1].t == TKC_DOT))
            importline(L, w, pos, it[i].end);
        return;
    }
    open--;
    if (it[open - 1].t != TKC_DOT || it[open - 2].t != TKC_NAME || it[open - 3].t != TKC_IMPORT)
        return;
    for (close = i + 1; close < n && (it[close].t == TKC_NAME || it[close].t == TKC_COMMA); close++)
        ;
    if (close >= n || it[close].t != TKC_RBRACE)
        return;
    for (k = open + 1; k < close; k++)
        if (it[k].t == TKC_NAME && importused(L, it[k].pos))
            break;
    if (k == close) {
        importline(L, w, it[open - 3].pos, it[close].end);
        return;
    }
    fixtitle(L, w, 1, "Remove the unused import");
    if (it[i + 1].t == TKC_COMMA && it[i + 2].t == TKC_NAME)
        addedit(L, w, it[i].pos, it[i + 2].pos, "", 0);         /* a, | b */
    else if (it[i - 1].t == TKC_COMMA && it[i + 1].t == TKC_COMMA)
        addedit(L, w, it[i - 1].end, it[i + 1].end, "", 0);     /* a,| b,| } */
    else if (it[i - 1].t == TKC_COMMA)
        addedit(L, w, it[i - 2].end, it[i].end, "", 0);         /* a|, b| } */
}

static int byedit(const void *a, const void *b)
{
    const tkt_Edit *x = (const tkt_Edit *)a, *y = (const tkt_Edit *)b;
    return x->start < y->start ? -1 : x->start > y->start;
}

static int lintsource(tkt_Src *S, const tkt_Lint *opt, int defs, char *err, size_t errcap)
{
    Lint L;
    uint32_t i;
    memset(&L, 0, sizeof L);
    L.S = S;
    L.opt = opt;
    L.defs = defs;
    if (!defs) {
        function(&L, S->main);
        multiline(&L);
    }
    docrules(&L);

    /* Locals. */
    for (i = 0; i < L.nvars; i++) {
        const Var *v = &L.vars[i];
        int w;
        if (v->name == NULL)
            continue;
        shadows(&L, v);
        if (v->nclass != N_NONE)
            localname(&L, v);
        if (v->exported || v->name->data[0] == '_' || (opt->used && strcmp(opt->used, v->name->data) == 0))
            continue;
        if (v->reads == 0) {
            if (v->kind == V_LOCAL) {
                w = warn(&L, TKT_UNUSEDLOCAL, v->pos, "'%s' is never read; prefix it with '_' to say so", v->name->data);
                fixtitle(&L, w, 1, "Prefix '%s' with _", v->name->data);
                addedit(&L, w, v->pos, v->pos, "_", 1);
            } else if (v->kind == V_ARG && !v->keepparam && strcmp(v->name->data, "self") != 0) {
                warn(&L, TKT_UNUSEDPARAMETER, v->pos, "parameter '%s' is never read; remove it or name it '_%s'",
                     v->name->data, v->name->data);
            } else if (v->kind == V_FUNC)
                warn(&L, TKT_UNUSEDFUNCTION, v->pos, "function '%s' is never used; prefix it with '_' to say so",
                     v->name->data);
            else if (v->kind == V_IMPORT && !typeuse(&L, v)) {
                w = warn(&L, TKT_UNUSEDIMPORT, v->pos, "import '%s' is never used", v->name->data);
                if (w >= 0)
                    importfix(&L, w, v->pos);
            }
        } else if (v->noinit && v->writes == 0) {
            warn(&L, TKT_UNINITIALIZEDLOCAL, v->pos, "'%s' is read but never given a value; write '= nil' to say so",
                 v->name->data);
        }
    }

    /* Globals. */
    for (i = 0; i < L.nreads; i++) {
        Glob *g = glob(&L, L.reads[i].name);
        if (g && g->writes == 0 && strcmp(g->name->data, "_") != 0 &&
            (!opt->known || opt->known(opt->ud, g->name->data) == 0))
            warn(&L, TKT_UNKNOWNGLOBAL, L.reads[i].pos, "unknown global '%s'", g->name->data);
    }
    for (i = 0; i < L.nglobs; i++) {
        const Glob *g = &L.globs[i];
        if (g->writes > 0 && g->firstwrite && !g->manyfuncs && g->func && g->func != S->main &&
            g->name->data[0] != '_' && (!opt->known || opt->known(opt->ud, g->name->data) == 0))
            warn(&L, TKT_GLOBALUSEDASLOCAL, g->firstpos,
                 "global '%s' is only used in the function at line %u; make it a local", g->name->data,
                 lineof(&L, g->func->pos));
    }

    if (!L.oom) {
        qsort(L.warns, L.nwarns, sizeof *L.warns, bypos);
        for (i = 0; i < L.nwarns; i++) {
            unsigned line, col;
            tkt_where(S, L.warns[i].pos, &line, &col);
            if (opt->diagnostic) {
                const Warn *w = &L.warns[i];
                tkt_Diagnostic d;
                memset(&d, 0, sizeof d);
                d.chunk = S->C.chunkname;
                d.src = S->src;
                d.len = S->len;
                d.message = w->msg;
                d.start = w->pos;
                d.end = w->end;
                d.line = line;
                d.col = col;
                d.id = w->code;
                d.severity = w->severity;
                if (w->title && w->nedits) {
                    qsort(w->edits, w->nedits, sizeof *w->edits, byedit);
                    d.fixtitle = w->title;
                    d.edits = w->edits;
                    d.nedits = w->nedits;
                    d.fixsafe = w->safe;
                }
                opt->diagnostic(opt->ud, &d);
            }
        }
    }
    for (i = 0; i < L.nwarns; i++) {
        Warn *w = &L.warns[i];
        uint32_t e;
        lresize(&L, w->msg, strlen(w->msg) + 1, 0);
        if (w->title)
            lresize(&L, w->title, strlen(w->title) + 1, 0);
        for (e = 0; e < w->nedits; e++)
            lresize(&L, (void *)w->edits[e].text, strlen(w->edits[e].text) + 1, 0);
        lresize(&L, w->edits, w->capedits * sizeof *w->edits, 0);
    }
    for (i = 0; i < L.nvars; i++)
        lresize(&L, L.vars[i].uses, L.vars[i].capuses * sizeof *L.vars[i].uses, 0);
    lresize(&L, L.warns, L.capwarns * sizeof *L.warns, 0);
    lresize(&L, L.vars, L.capvars * sizeof *L.vars, 0);
    lresize(&L, L.vmap, (L.vmask + 1) * sizeof *L.vmap, 0);
    lresize(&L, L.globs, L.capglobs * sizeof *L.globs, 0);
    lresize(&L, L.reads, L.capreads * sizeof *L.reads, 0);
    if (L.oom) {
        snprintf(err, errcap, "not enough memory");
        return 0;
    }
    return 1;
}

int tkt_lintsource(tkt_Src *S, const tkt_Lint *opt, char *err, size_t errcap)
{
    return lintsource(S, opt, 0, err, errcap);
}

/* The checker's type hook, unused: its presence selects a definition file's
   syntax, as in tork doc. */
static void notype(void *ud, int what, uint32_t pos, void *info)
{
    (void)ud;
    (void)what;
    (void)pos;
    (void)info;
}

/* A file named types.tork is a definition file (docs/toolchain/lint.md#definition-files). */
static int defsfile(const char *chunkname)
{
    size_t n = strlen(chunkname);
    return n >= 10 && strcmp(chunkname + n - 10, "types.tork") == 0 &&
           (n == 10 || chunkname[n - 11] == '/' || chunkname[n - 11] == '@' || chunkname[n - 11] == '\\');
}

int tkt_lint(const char *src, size_t len, const char *chunkname, const tkt_Lint *opt, char *err, size_t errcap)
{
    tkt_Src S;
    int defs = defsfile(chunkname);
    if (!(defs ? tkt_openhook(&S, src, len, chunkname, 0, 0, notype, NULL, NULL, err, errcap)
               : tkt_open(&S, src, len, chunkname, 1, err, errcap))) {
        if (S.C.status == TK_ERRSYNTAX && opt->diagnostic) {
            tkt_Diagnostic d;
            memset(&d, 0, sizeof d);
            d.chunk = chunkname;
            d.src = src;
            d.len = len;
            d.id = S.C.errcode;
            d.start = S.C.errpos;
            d.end = tkt_spanend(&S, d.start);
            d.message = S.C.errmsg;
            d.severity = TKT_ERROR;
            d.completeness = TKT_FATAL;
            tkt_where(&S, d.start, &d.line, &d.col);
            opt->diagnostic(opt->ud, &d);
        }
        tkt_close(&S);
        return 0;
    }
    {
        int ok = lintsource(&S, opt, defs, err, errcap);
        tkt_close(&S);
        return ok;
    }
}
