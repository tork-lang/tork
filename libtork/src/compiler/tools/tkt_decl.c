/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The checker's declarations (docs/toolchain/check.md): files and their
** annotations, type names, annotations as types, declared types, function
** signatures, definition files and modules.
*/
#include <stdio.h>
#include <stdlib.h>

#include "tkt_check.h"

/* ---- Pointer maps. ---- */

static uint32_t phash(const void *p)
{
    uint64_t h = (uint64_t)(uintptr_t)p * 0x9E3779B97F4A7C15ull;
    return (uint32_t)(h >> 32);
}

void *pget(const PMap *m, const void *key)
{
    uint32_t i;
    if (m->n == 0)
        return NULL;
    for (i = phash(key) & m->mask; m->k[i]; i = (i + 1) & m->mask)
        if (m->k[i] == key)
            return m->v[i];
    return NULL;
}

void pset(K *k, PMap *m, const void *key, void *val)
{
    uint32_t i;
    if ((m->n + 1) * 2 > m->mask) {
        uint32_t nmask = m->mask ? m->mask * 2 + 1 : 255, j;
        const void **nk = (const void **)kcalloc(k, nmask + 1, sizeof *nk);
        void **nv = (void **)kcalloc(k, nmask + 1, sizeof *nv);
        if (nk == NULL || nv == NULL) {
            kfree(k, nk);
            kfree(k, nv);
            k->oom = 1;
            TKC_LONGJMP(*k->jmp, 1);
        }
        for (j = 0; m->k && j <= m->mask; j++)
            if (m->k[j]) {
                for (i = phash(m->k[j]) & nmask; nk[i]; i = (i + 1) & nmask)
                    ;
                nk[i] = m->k[j];
                nv[i] = m->v[j];
            }
        kfree(k, m->k);
        kfree(k, m->v);
        kowner(k, nk, NULL, 0);
        kowner(k, nv, NULL, 0);
        m->k = nk;
        m->v = nv;
        m->mask = nmask;
    }
    for (i = phash(key) & m->mask; m->k[i]; i = (i + 1) & m->mask)
        if (m->k[i] == key) {
            m->v[i] = val;
            return;
        }
    m->k[i] = key;
    m->v[i] = val;
    m->n++;
}

void pfree(K *k, PMap *m)
{
    kfree(k, m->k);
    kfree(k, m->v);
    memset(m, 0, sizeof *m);
}

/* Delete one occupied bucket without allocation, repairing its probe chain. */
static void pdelete(PMap *m, uint32_t i)
{
    uint32_t j;
    m->k[i] = NULL;
    m->v[i] = NULL;
    m->n--;
    for (j = (i + 1) & m->mask; m->k[j]; j = (j + 1) & m->mask) {
        const void *key = m->k[j];
        void *value = m->v[j];
        uint32_t h;
        m->k[j] = NULL;
        m->v[j] = NULL;
        for (h = phash(key) & m->mask; m->k[h]; h = (h + 1) & m->mask) ;
        m->k[h] = key;
        m->v[h] = value;
    }
}

void pprune(K *k, PMap *m, File *f)
{
    (void)k;
    uint32_t i;
    uintptr_t first = UINTPTR_MAX, last = 0;
    const tkc_Chunk *chunk;
    for (chunk = f->S.C.chunks; chunk; chunk = chunk->next) {
        uintptr_t start = (uintptr_t)chunk;
        if (start < first) first = start;
        if (start + chunk->size > last) last = start + chunk->size;
    }
    for (i = 0; m->n && i <= m->mask; i++) {
        const tkc_Chunk *c;
        uintptr_t key = (uintptr_t)m->k[i];
        if (key < first || key >= last) continue;
        for (c = f->S.C.chunks; c; c = c->next)
            if ((uintptr_t)m->k[i] >= (uintptr_t)c &&
                (uintptr_t)m->k[i] - (uintptr_t)c < c->size) {
                pdelete(m, i);
                i = i ? i - 1 : UINT32_MAX; /* revisit a shifted bucket, including bucket zero */
                break;
            }
    }
}

/* ---- Annotations (docs/toolchain/check.md). ---- */

static uint32_t annhash(int what, uint32_t pos)
{
    return (pos * 2654435761u) ^ (uint32_t)what;
}

void onann(void *ud, int what, uint32_t pos, void *info)
{
    File *f = (File *)ud;
    K *k = f->owner;
    Ann *a;
    if (f->nann == f->capann) {
        uint32_t cap = f->capann ? f->capann * 2 : 64;
        Ann *p = (Ann *)krealloc(k, f->anns, cap * sizeof *p);
        if (p == NULL)
            return;
        kowner(k, p, f, 0);
        f->anns = p;
        f->capann = cap;
    }
    a = &f->anns[f->nann++];
    a->what = (uint8_t)what;
    a->pos = pos;
    a->info = info;
    kfree(k, f->annidx); /* rebuilt on the next lookup */
    f->annidx = NULL;
}

static void annindex(File *f)
{
    K *k = f->owner;
    uint32_t mask = 15, i;
    while (mask < f->nann * 2)
        mask = mask * 2 + 1;
    f->annidx = (uint32_t *)kcalloc(k, mask + 1, sizeof *f->annidx);
    kowner(k, f->annidx, f, 0);
    f->annmask = mask;
    if (f->annidx == NULL)
        return;
    for (i = 0; i < f->nann; i++) {
        uint32_t j = annhash(f->anns[i].what, f->anns[i].pos) & mask;
        while (f->annidx[j])
            j = (j + 1) & mask;
        f->annidx[j] = i + 1;
    }
    kowner(k, f->annidx, f, 1);
}

void *ann(File *f, int what, uint32_t pos)
{
    uint32_t j;
    if (f == NULL || f->nann == 0)
        return NULL;
    if (f->annidx == NULL) {
        annindex(f);
        if (f->annidx == NULL)
            return NULL;
    }
    for (j = annhash(what, pos) & f->annmask; f->annidx[j]; j = (j + 1) & f->annmask) {
        Ann *a = &f->anns[f->annidx[j] - 1];
        if (a->what == what && a->pos == pos)
            return a->info;
    }
    return NULL;
}

/* ---- Files. ---- */

/* A syntax error the parser passed over (docs/toolchain/check.md). */
static void onsyntax(void *ud, unsigned code, uint32_t pos, const char *msg)
{
    File *f = (File *)ud;
    K *k = f->owner;
    Err *e;
    const tkt_DiagnosticRule *rule = tkt_diagnosticrule(code);
    if (!rule || rule->state == TKT_INTERNAL)
        kabort(k, TKT_OP_INVARIANT);
    if (f->nserr == f->capserr) {
        uint32_t cap = f->capserr ? f->capserr * 2 : 8;
        Err *p = (Err *)krealloc(k, f->serrs, cap * sizeof *p);
        if (p == NULL)
            return;
        kowner(k, p, f, 0);
        f->serrs = p;
        f->capserr = cap;
    }
    e = &f->serrs[f->nserr];
    e->msg = (char *)kalloc(k, strlen(msg) + 1);
    if (e->msg == NULL)
        return;
    kowner(k, e->msg, f, 0);
    strcpy(e->msg, msg);
    e->pos = pos;
    e->end = tkt_spanend(&f->S, pos);
    e->code = (uint16_t)code;
    e->severity = TKT_ERROR;
    e->completeness = TKT_RECOVERED;
    e->related = NULL;
    e->nrelated = 0;
    f->nserr++;
}

/* Matching braces, for scopes. */
static void braces(File *f)
{
    K *k = f->owner;
    uint32_t n = f->S.n, i, top = 0;
    uint32_t *stack = (uint32_t *)kalloc(k, (n + 1) * sizeof *stack);
    f->close = (uint32_t *)kcalloc(k, n + 1, sizeof *f->close);
    kowner(k, f->close, f, 0);
    if (stack == NULL || f->close == NULL) {
        kfree(k, stack);
        return;
    }
    for (i = 0; i < n; i++) {
        int t = f->S.items[i].t;
        if (t == TKC_LBRACE)
            stack[top++] = i;
        else if (t == TKC_RBRACE && top > 0)
            f->close[stack[--top]] = i + 1;
    }
    kfree(k, stack);
}

static void frontwork(void *ud)
{
    File *f = (File *)ud;
    kwork(f->owner, KWORK_AST, f->S.pendingwork);
    f->S.pendingwork = 0;
}

/* Whether the host has the module ns.name, a namespace's module, for the
   compiler's calls through it (docs/language/modules.md#sub-modules). */
static int frontsubmodule(void *ud, const char *ns, const char *name)
{
    File *f = (File *)ud;
    K *k = f->owner;
    tkt_ModuleSrc ms;
    char full[512];
    int n = snprintf(full, sizeof full, "%s.%s", ns, name);
    if (k->host.module == NULL || n <= 0 || (size_t)n >= sizeof full)
        return 0;
    memset(&ms, 0, sizeof ms);
    return k->host.module(k->host.ud, f->origin ? f->origin : f->chunk, full, &ms) && ms.nmodules == 0;
}

File *kopen(K *k, const char *chunk, char *src, size_t len, int isdefs)
{
    File *f = (File *)kcalloc(k, 1, sizeof *f);
    char err[300];
    if (f == NULL) {
        kfree(k, src);
        k->oom = 1;
        TKC_LONGJMP(*k->jmp, 1);
    }
    f->chunk = (char *)kalloc(k, strlen(chunk) + 1);
    if (f->chunk)
        strcpy(f->chunk, chunk);
    f->owner = k;
    f->generation = ++k->generation;
    kowner(k, f, f, 0);
    kowner(k, src, f, 1);
    kowner(k, f->chunk, f, 1);
    f->src = src;
    f->len = len;
    f->isdefs = isdefs;
    f->next = k->files;
    k->files = f;
    f->tmask = 63;
    f->types = (TypeDef **)kcalloc(k, f->tmask + 1, sizeof *f->types);
    kowner(k, f->types, f, 0);
    if (f->chunk == NULL || f->types == NULL) {
        k->oom = 1;
        TKC_LONGJMP(*k->jmp, 1);
    }
    if (!tkt_openowned(&f->S, src, len, f->chunk, !isdefs, k->replmode, onann, onsyntax, f, kfrontalloc, f, frontwork, f,
                       frontsubmodule, f, err, sizeof err)) {
        if (f->S.C.status == TK_ERRMEM) {
            tkt_close(&f->S);
            k->oom = 1;
            TKC_LONGJMP(*k->jmp, 1);
        }
        onsyntax(f, f->S.C.errcode, f->S.C.errpos, f->S.C.errmsg);
        f->serrs[f->nserr - 1].completeness = TKT_FATAL;
        f->syntax = (int)f->nserr;
        f->checked = 1;
        f->module = TY_ANY;
        return f;
    }
    f->parsed = 1;
    braces(f);
    if (f->anns) kowner(k, f->anns, f, 1);
    if (f->close) kowner(k, f->close, f, 1);
    {
        uint32_t i;
        for (i = 0; i < f->nann; i++)
            if (f->anns[i].what == TKC_ANN_FIELD)
                pset(k, &k->fieldpos, f->anns[i].info, (void *)(uintptr_t)(f->anns[i].pos + 1));
    }
    if (f->nserr)
        f->syntax = (int)f->nserr;
    if (k->host.environment && !isdefs)
        f->environment = k->host.environment(k->host.ud, f->chunk);
    return f;
}

/* ---- Type names. ---- */

TypeDef *findtype(K *k, File *f, Atom *name)
{
    TypeDef *d;
    if (f) {
        for (d = f->types[name->hash & f->tmask]; d; d = d->next)
            if (d->name == name)
                return d;
    }
    {
        /* The REPL's earlier entries, the latest first. */
        uint32_t i;
        for (i = k->nrepl; i-- > 0;)
            if (k->replfiles[i] != f)
                for (d = k->replfiles[i]->types[name->hash & k->replfiles[i]->tmask]; d; d = d->next)
                    if (d->name == name)
                        return d;
    }
    if (k->std && k->std != f)
        for (d = k->std->types[name->hash & k->std->tmask]; d; d = d->next)
            if (d->name == name) {
                /* A native constructor exposed only through a namespace
                   does not also introduce an unqualified standard type. */
                if (d->cls && d->cls->decl && !sfield(k->globals, name)) {
                    uint32_t i;
                    for (i = 0; i < d->cls->decl->nmem; i++)
                        if (d->cls->decl->mems[i].kind == TKC_MINIT ||
                            (d->cls->decl->mems[i].flags & TKC_MF_STATIC))
                            return NULL;
                }
                return d;
            }
    return NULL;
}

TypeDef *deftype(K *k, File *f, Atom *name, uint32_t pos)
{
    TypeDef *d;
    for (d = f->types[name->hash & f->tmask]; d; d = d->next)
        if (d->name == name)
            return d;
    d = KNEW(k, TypeDef);
    d->name = name;
    d->file = f;
    d->pos = pos;
    d->next = f->types[name->hash & f->tmask];
    f->types[name->hash & f->tmask] = d;
    return d;
}

void gpush(K *k, Ty *g)
{
    if (k->ngscope == k->capgscope) {
        uint32_t cap = k->capgscope ? k->capgscope * 2 : 16;
        Ty **p = (Ty **)krealloc(k, k->gscope, cap * sizeof(Ty *));
        kowner(k, p, NULL, 0);
        k->gscope = p;
        k->capgscope = cap;
    }
    k->gscope[k->ngscope++] = g;
}

void gpop(K *k, uint32_t mark)
{
    k->ngscope = mark;
}

/* Type parameters, pushed in scope (the caller pops them). */
Ty **mkgenerics(K *k, File *f, const tkc_Generics *g, uint32_t *n)
{
    Ty **v;
    uint32_t i;
    *n = 0;
    if (g == NULL || g->n == 0)
        return NULL;
    v = (Ty **)karena(k, g->n * sizeof(Ty *));
    for (i = 0; i < g->n; i++) {
        Ty *t = tnew(k, g->pack[i] ? K_GPACK : K_GENERIC);
        t->u.gen.name = natom(k, g->names[i]);
        t->u.gen.id = ++k->genid;
        v[i] = t;
        gpush(k, t);
    }
    for (i = 0; i < g->n; i++)
        if (g->bounds[i])
            v[i]->u.gen.bound = conv(k, f, g->bounds[i]);
    *n = g->n;
    return v;
}

static Ty *builtin(K *k, Atom *a)
{
    static const struct { const char *name; Ty *t; } names[] = {
        { "Double", (Ty *)(const void *)&TY_NUMBER_ }, { "Int", (Ty *)(const void *)&TY_INT_ }, { "String", (Ty *)(const void *)&TY_STRING_ }, { "Bool", (Ty *)(const void *)&TY_BOOL_ },
        { "Nil", (Ty *)(const void *)&TY_NIL_ }, { "Vector", (Ty *)(const void *)&TY_VECTOR_ }, { "Buffer", (Ty *)(const void *)&TY_BUFFER_ }, { "Thread", (Ty *)(const void *)&TY_THREAD_ },
        { "Userdata", (Ty *)(const void *)&TY_USERDATA_ }, { "Any", (Ty *)(const void *)&TY_ANY_ }, { "Unknown", (Ty *)(const void *)&TY_UNKNOWN_ }, { "Never", (Ty *)(const void *)&TY_NEVER_ },
        { "Table", (Ty *)(const void *)&TY_TABLEANY_ }, { "Function", (Ty *)(const void *)&TY_FUNCANY_ }, { "Void", (Ty *)(const void *)&TY_NIL_ }
    };
    size_t i;
    (void)k;
    for (i = 0; i < sizeof names / sizeof names[0]; i++)
        if (strcmp(a->s, names[i].name) == 0)
            return names[i].t;
    return NULL;
}

/* An alias, a declared type or a type function, applied to args. */
/* Whether a typealias names a group of labeled parameters
   (docs/language/type-annotations.md#groups-of-labeled-parameters). */
static int isgroup(const TypeDef *d)
{
    return d && d->alias && d->alias->type && d->alias->type->kind == TKC_TYPACK && d->alias->type->names;
}

static Ty *applydef(K *k, TypeDef *d, Ty **args, uint32_t nargs, uint32_t pos)
{
    Ty *t;
    if (isgroup(d)) {
        kerror(k, E1173, pos, "'%s' is a group of labeled parameters: paste it into a function type with ...%s",
               d->name->s, d->name->s);
        return TY_ERR;
    }
    if (d->tfunc)
        return tfapply(k, d, args, nargs, pos);
    if (d->cls) {
        /* A pack, last, takes the arguments after the fixed ones, and is
           empty with none when the type has only a pack
           (docs/language/type-annotations.md). */
        Class *c = d->cls;
        int pack = cpack(c);
        uint32_t fixed = pack ? c->ngen - 1 : c->ngen;
        if (nargs && (pack ? nargs < fixed : nargs != c->ngen)) {
            if (pack)
                kerror(k, E1040, pos, "'%s' takes at least %u type arguments, but %u are given", d->name->s,
                       (unsigned)fixed, (unsigned)nargs);
            else
                kerror(k, E1040, pos, "'%s' takes %u type arguments, but %u are given", d->name->s,
                       (unsigned)c->ngen, (unsigned)nargs);
            return TY_ERR;
        }
        if (nargs == 0 && pack && fixed == 0)
            return tinstance(k, c, (Ty **)karena(k, sizeof(Ty *)), 0);
        if (nargs == 0)
            return c->ngen ? tinstance(k, c, NULL, 0) : c->self;
        return tinstance(k, c, args, nargs);
    }
    t = tdefresolve(k, d);
    if (d->ngen && (nargs || (d->ngen == 1 && d->gen[0]->k == K_GPACK))) {
        Subst s;
        int pack = d->gen[d->ngen - 1]->k == K_GPACK;
        uint32_t fixed = pack ? d->ngen - 1 : d->ngen, i;
        memset(&s, 0, sizeof s);
        if (pack ? nargs < fixed : nargs != d->ngen) {
            if (pack)
                kerror(k, E1040, pos, "'%s' takes at least %u type arguments, but %u are given", d->name->s,
                       (unsigned)fixed, (unsigned)nargs);
            else
                kerror(k, E1040, pos, "'%s' takes %u type arguments, but %u are given", d->name->s,
                       (unsigned)d->ngen, (unsigned)nargs);
            return TY_ERR;
        }
        s.n = d->ngen;
        s.from = d->gen;
        s.to = (Ty **)karena(k, d->ngen * sizeof(Ty *));
        s.packs = (TList **)karena(k, d->ngen * sizeof(TList *));
        memset(s.to, 0, d->ngen * sizeof(Ty *));
        memset(s.packs, 0, d->ngen * sizeof(TList *));
        for (i = 0; i < fixed; i++)
            s.to[i] = args[i];
        if (pack) {
            TList *l = KNEW(k, TList);
            l->n = nargs - fixed;
            l->v = l->n ? args + fixed : NULL;
            l->tail = NULL;
            if (l->n && l->v[l->n - 1]->k == K_GPACK) {
                l->tail = l->v[l->n - 1];
                l->n--;
            }
            s.packs[fixed] = l;
        }
        return tsubst(k, t, &s);
    }
    if (nargs) {
        kerror(k, E1041, pos, "'%s' takes no type arguments", d->name->s);
        return TY_ERR;
    }
    return t;
}

Ty *tdefresolve(K *k, TypeDef *d)
{
    uint32_t mark;
    if (d->state == 2)
        return d->t;
    if (d->cls)
        return d->cls->self;
    if (d->state == 1) {
        /* Recursive: a placeholder resolved on use. */
        Ty *t = tnew(k, K_LAZY);
        t->u.lazy.def = d;
        return t;
    }
    ktouchfile(k, d->file, d);
    d->state = 1;
    mark = k->ngscope;
    if (d->alias) {
        File *saved = k->cur;
        k->cur = d->file;
        d->gen = mkgenerics(k, d->file, d->alias->gen, &d->ngen);
        d->t = isgroup(d) ? TY_ANY : d->alias->type ? conv(k, d->file, d->alias->type) : TY_ANY;
        if (d->t->k == K_TABLE && d->t->u.tab->name == NULL && d->ngen == 0) {
            /* Name the shape after its alias, copying so other uses keep theirs. */
            Ty *c = tnew(k, K_TABLE);
            c->u.tab = KNEW(k, Shape);
            *c->u.tab = *d->t->u.tab;
            c->u.tab->name = d->name;
            d->t = c;
        }
        k->cur = saved;
    } else {
        d->t = TY_ANY;
    }
    gpop(k, mark);
    d->state = 2;
    return d->t;
}

/* The module bound to name by an import of f. */
static Import *findimport(File *f, Atom *name)
{
    Import *i;
    for (i = f ? f->imports : NULL; i; i = i->next)
        if (i->name == name)
            return i;
    return NULL;
}

/* The type a plain name denotes in f, or NULL: a generic in scope, a type,
   or a builtin. */
static Ty *namedtype(K *k, File *f, Atom *name, uint32_t pos)
{
    uint32_t i;
    TypeDef *d;
    for (i = k->ngscope; i-- > 0;)
        if (k->gscope[i]->u.gen.name == name)
            return k->gscope[i];
    d = findtype(k, f, name);
    if (d)
        return applydef(k, d, NULL, 0, pos);
    return builtin(k, name);
}

static Ty *convname(K *k, File *f, const tkc_Type *t)
{
    Atom *name = natom(k, t->name);
    Ty **args = NULL;
    uint32_t i, nargs = t->n;
    TypeDef *d;
    if (t->npath == 1 && nargs == 0 && strcmp(name->s, "Type") == 0) {
        /* X.Type, unless X is a module with its own type named Type
           (docs/language/type-annotations.md#metatypes). */
        Import *im = findimport(f, natom(k, t->path[0]));
        Ty *of;
        if (!(im && moduletype(k, im->module, name)) && (of = namedtype(k, f, natom(k, t->path[0]), t->pos)) != NULL)
            return tmeta(k, of);
    }
    if (nargs) {
        args = (Ty **)karena(k, nargs * sizeof(Ty *));
        for (i = 0; i < nargs; i++)
            args[i] = conv(k, f, t->items[i]);
    }
    if (t->npath) {
        Import *im = findimport(f, natom(k, t->path[0]));
        Field *global = k->globals ? sfield(k->globals, natom(k, t->path[0])) : NULL;
        Ty *ns = im ? im->module : global ? global->t : NULL;
        if (ns == NULL || t->npath > 1) {
            if (im && tisany(tresolve(k, im->module)))
                return TY_ANY;
            kerror(k, E1042, t->pos, "unknown type '%s.%s'", t->path[0]->data, name->s);
            return TY_ERR;
        }
        if (tisany(tresolve(k, ns)))
            return TY_ANY;
        d = moduletype(k, ns, name);
        if (d == NULL) {
            kerror(k, E1043, t->pos, "%s '%s' has no type '%s'", im ? "module" : "namespace", t->path[0]->data, name->s);
            return TY_ERR;
        }
        return applydef(k, d, args, nargs, t->pos);
    }
    for (i = k->ngscope; i-- > 0;)
        if (k->gscope[i]->u.gen.name == name)
            return k->gscope[i];
    {
        Import *im = findimport(f, name);
        if (im && im->decl->module && !im->sub) {
            if (tisany(tresolve(k, im->module)))
                return TY_ANY;
            d = moduletype(k, im->module, name);
            if (d == NULL) {
                kerror(k, E1043, t->pos, "module '%s' has no type '%s'", im->decl->module->data, name->s);
                return TY_ERR;
            }
            return applydef(k, d, args, nargs, t->pos);
        }
    }
    d = findtype(k, f, name);
    if (d)
        return applydef(k, d, args, nargs, t->pos);
    {
        Ty *b = builtin(k, name);
        if (b)
            return b;
    }
    kerror(k, E1044, t->pos, "unknown type '%s'", name->s);
    return TY_ERR;
}

TList convlist(K *k, File *f, const tkc_Type *t)
{
    TList l;
    uint32_t i;
    memset(&l, 0, sizeof l);
    if (t == NULL) {
        l.tail = TY_ANY;
        return l;
    }
    if (t->kind == TKC_TYNAME && t->npath == 0 && t->n == 0 && strcmp(t->name->data, "Void") == 0) {
        l.v = (Ty **)karena(k, sizeof(Ty *));
        return l;
    }
    if (t->kind != TKC_TYPACK) {
        l.n = 1;
        l.v = (Ty **)karena(k, sizeof(Ty *));
        if (t->kind == TKC_TYEACH)
            l.n = 0, l.tail = conv(k, f, t);
        else
            l.v[0] = conv(k, f, t);
        return l;
    }
    l.v = (Ty **)karena(k, (t->n ? t->n : 1) * sizeof(Ty *));
    for (i = 0; i < t->n; i++) {
        Ty *x = conv(k, f, t->items[i]);
        if (i + 1 == t->n && ((t->items[i]->flags & TKC_TYF_VARIADIC) || x->k == K_GPACK)) {
            l.tail = x;
            break;
        }
        l.v[l.n++] = x;
    }
    return l;
}

/* A function type's parameters with its pasted groups in place
   (docs/language/type-annotations.md#groups-of-labeled-parameters): each
   with the file its type is read in. */
typedef struct Param {
    File *f;
    const tkc_Type *t;
    tkc_Name *label;
    uint8_t skip;
} Param;

static TypeDef *groupdef(K *k, File *f, const tkc_Type *t)
{
    TypeDef *d = NULL;
    if (t->npath == 1) {
        Import *im = findimport(f, natom(k, t->path[0]));
        if (im && !tisany(tresolve(k, im->module)))
            d = moduletype(k, im->module, natom(k, t->name));
    } else if (t->npath == 0) {
        Import *im = findimport(f, natom(k, t->name));
        d = im && im->decl->module && !im->sub && !tisany(tresolve(k, im->module)) ? moduletype(k, im->module, natom(k, t->name))
                                                                         : findtype(k, f, natom(k, t->name));
    }
    return d;
}

static void params(K *k, File *f, const tkc_Type *t, Param **out, uint32_t *n, uint32_t *cap, int depth)
{
    uint32_t i;
    kwork(k, KWORK_TYPES, 1);
    for (i = 0; i < t->n; i++) {
        const tkc_Type *it = t->items[i];
        kwork(k, KWORK_TYPES, 1);
        if (it->flags & TKC_TYF_SPREAD) {
            TypeDef *d = groupdef(k, f, it);
            if (!isgroup(d)) {
                Import *im = it->npath ? findimport(f, natom(k, it->path[0])) : NULL;
                if (!(im && tisany(tresolve(k, im->module))))   /* from an unknown module: Any */
                    kerror(k, E1173, it->pos, "'%s' is not a group of labeled parameters", it->name->data);
                continue;
            }
            if (depth > 16) {
                kerror(k, E1173, it->pos, "'%s' pastes itself", it->name->data);
                continue;
            }
            params(k, d->file, d->alias->type, out, n, cap, depth + 1);
            continue;
        }
        if (*n == *cap) {
            Param *g = (Param *)karena(k, (*cap ? *cap * 2 : 16) * sizeof(Param));
            if (*n)
                if (*n) memcpy(g, *out, *n * sizeof(Param));
            *out = g;
            *cap = *cap ? *cap * 2 : 16;
        }
        (*out)[*n].f = f;
        (*out)[*n].t = it;
        (*out)[*n].label = t->names ? t->names[i] : NULL;
        (*out)[*n].skip = t->access ? t->access[i] : 0;
        (*n)++;
    }
}

static int hasspread(const tkc_Type *t)
{
    uint32_t i;
    for (i = 0; i < t->n; i++)
        if (t->items[i]->flags & TKC_TYF_SPREAD)
            return 1;
    return 0;
}

/* ---- Effect tags and function attributes. ---- */

int efhas(const EffectList *l, Atom *a)
{
    uint32_t i;
    if (!l || !a) return 0;
    for (i = 0; i < l->n; i++)
        if (l->v[i] == a)
            return 1;
    return 0;
}

int efadd(K *k, EffectList *l, Atom *a)
{
    Atom **nv;
    if (!l || !a || efhas(l, a)) return 0;
    nv = (Atom **)karena(k, (l->n + 1) * sizeof(Atom *));
    if (l->n)
        if (l->n) memcpy(nv, l->v, l->n * sizeof(Atom *));
    nv[l->n++] = a;
    l->v = nv;
    return 1;
}

int efunion(K *k, EffectList *dst, const EffectList *src)
{
    uint32_t i;
    int changed = 0;
    if (!dst || !src) return 0;
    for (i = 0; i < src->n; i++)
        changed |= efadd(k, dst, src->v[i]);
    return changed;
}

static void addeffectdecl(K *k, File *f, Atom *name, uint32_t pos, int ispublic)
{
    EffectDecl *ed;
    File *saved = k->cur;
    if (!f || !name) return;
    for (ed = f->edecls; ed; ed = ed->next)
        if (ed->name == name)
            return;
    k->cur = f;
    ed = KNEW(k, EffectDecl);
    ed->name = name;
    ed->file = f;
    ed->pos = pos;
    ed->ispublic = (uint8_t)(ispublic != 0);
    ed->next = f->edecls;
    f->edecls = ed;
    k->cur = saved;
}

static const EffectDecl *findeffectin(const File *g, Atom *name, int publiconly)
{
    const EffectDecl *ed;
    if (!g || !name) return NULL;
    for (ed = g->edecls; ed; ed = ed->next)
        if (ed->name == name && (!publiconly || ed->ispublic || g->isdefs))
            return ed;
    return NULL;
}

const EffectDecl *findeffect(K *k, File *f, Atom *name)
{
    const EffectDecl *ed;
    const Import *im;
    if (!name) return NULL;
    if (f && (ed = findeffectin(f, name, 0)) != NULL)
        return ed;
    if (k->std && (ed = findeffectin(k->std, name, 0)) != NULL)
        return ed;
    if (f && f->env && f->env->owner && (ed = findeffectin(f->env->owner, name, 0)) != NULL)
        return ed;
    if (f) {
        for (im = f->imports; im; im = im->next) {
            Ty *mt = im->module ? tresolve(k, im->module) : NULL;
            if (mt && mt->k == K_TABLE && mt->u.tab->owner) {
                if ((ed = findeffectin(mt->u.tab->owner, name, 1)) != NULL)
                    return ed;
            }
            if (im->chunk) {
                File *g;
                for (g = k->files; g; g = g->next)
                    if (!g->dead && strcmp(g->chunk, im->chunk) == 0) {
                        if ((ed = findeffectin(g, name, 1)) != NULL)
                            return ed;
                        break;
                    }
            }
        }
    }
    return NULL;
}

static void applyattrs(K *k, File *f, Fn *fn, const tkc_Attr *list)
{
    const tkc_Attr *a;
    uint32_t i;
    uint32_t purepos = 0, nothrowpos = 0, forbidpos = 0;
    if (!fn || !list) return;
    if (!fn->declfile) fn->declfile = f;
    for (a = list; a; a = a->next) {
        switch (a->kind) {
        case TKC_AK_DISCARD:
            fn->discardable = 1;
            break;
        case TKC_AK_PURE:
            fn->attrs |= FN_PURE | FN_NOTHROW;
            if (!purepos) purepos = a->pos;
            break;
        case TKC_AK_NOTHROW:
            fn->attrs |= FN_NOTHROW;
            if (!nothrowpos) nothrowpos = a->pos;
            break;
        case TKC_AK_BOUNDED:
            fn->attrs |= FN_BOUNDED;
            break;
        case TKC_AK_EFFECT:
            for (i = 0; i < a->nnames; i++) {
                Atom *nm = natom(k, a->names[i]);
                if (!findeffect(k, f, nm))
                    kerrorin(k, E1176, f, a->pos, "unknown effect '%s'; declare it with 'effect %s'", nm->s, nm->s);
                else
                    efadd(k, &fn->effects, nm);
            }
            break;
        case TKC_AK_FORBID:
            if (!forbidpos) forbidpos = a->pos;
            for (i = 0; i < a->nnames; i++) {
                Atom *nm = natom(k, a->names[i]);
                if (!findeffect(k, f, nm))
                    kerrorin(k, E1176, f, a->pos, "unknown effect '%s'; declare it with 'effect %s'", nm->s, nm->s);
                else
                    efadd(k, &fn->forbids, nm);
            }
            break;
        case TKC_AK_REQUIRES:
        case TKC_AK_ENSURES:
            if (!fn->contracts) fn->contracts = list;
            break;
        default:
            break;
        }
    }
    if ((fn->attrs & FN_PURE) && !k->quiet) {
        if (fn->throws)
            kerrorin(k, E1177, f, purepos, "'@pure' function cannot be declared 'throws'");
        if (fn->async)
            kerrorin(k, E1177, f, purepos, "'@pure' function cannot be declared 'async'");
        if (fn->effects.n > 0)
            kerrorin(k, E1177, f, purepos, "'@pure' function cannot declare '@effect(%s)'", fn->effects.v[0]->s);
    } else if ((fn->attrs & FN_NOTHROW) && fn->throws && !k->quiet) {
        kerrorin(k, E1162, f, nothrowpos, "'@nothrow' function cannot be declared 'throws'");
    }
    for (i = 0; i < fn->effects.n && !k->quiet; i++) {
        if (efhas(&fn->forbids, fn->effects.v[i]))
            kerrorin(k, E1179, f, forbidpos, "function declares '@effect(%s)' which is forbidden by '@forbid(%s)'",
                     fn->effects.v[i]->s, fn->effects.v[i]->s);
    }
}

static Ty *applytyattrs(K *k, File *f, Ty *t, int hasdisc, const tkc_Attr *al)
{
    Ty *rt;
    if (!t || (!hasdisc && !al))
        return t;
    rt = tresolve(k, t);
    if (rt->k == K_FUNC) {
        Fn *d = KNEW(k, Fn);
        *d = *rt->u.fn;
        if (hasdisc) d->discardable = 1;
        if (al) applyattrs(k, f, d, al);
        return tfunc(k, d);
    }
    if (rt->k == K_INTER) {
        uint32_t n;
        Ty **forms = (Ty **)karena(k, rt->u.set.n * sizeof(Ty *));
        for (n = 0; n < rt->u.set.n; n++) {
            Ty *form = tresolve(k, rt->u.set.v[n]);
            forms[n] = rt->u.set.v[n];
            if (form->k == K_FUNC) {
                Fn *d = KNEW(k, Fn);
                *d = *form->u.fn;
                if (hasdisc) d->discardable = 1;
                if (al) applyattrs(k, f, d, al);
                forms[n] = tfunc(k, d);
            }
        }
        return tinter(k, forms, rt->u.set.n);
    }
    return t;
}

Ty *conv(K *k, File *f, const tkc_Type *t)
{
    kwork(k, KWORK_TYPES, 1);
    uint32_t i;
    Ty *r;
    if (t == NULL)
        return TY_ANY;
    switch (t->kind) {
    case TKC_TYNAME:
        return convname(k, f, t);
    case TKC_TYSTRING:
        return tsingle(k, natom(k, t->name), 0);
    case TKC_TYTRUE:
        return tsingle(k, NULL, 1);
    case TKC_TYFALSE:
        return tsingle(k, NULL, 0);
    case TKC_TYNIL:
        return TY_NIL;
    case TKC_TYARRAY:
        return tarray(k, conv(k, f, t->a));
    case TKC_TYMAP:
        return tmap(k, conv(k, f, t->a), conv(k, f, t->b));
    case TKC_TYSHAPE:
        r = ttable(k, 0);
        for (i = 0; i < t->n; i++) {
            Ty *ft = conv(k, f, t->items[i]);
            Field *fl;
            const tkc_Attr *fa = t->fattrs ? t->fattrs[i] : NULL;
            ft = applytyattrs(k, f, ft, (t->access[i] & TKC_ACC_DISCARD) != 0, fa);
            fl = saddfield(k, r->u.tab, natom(k, t->names[i]), ft);
            fl->acc = t->access[i] & ~TKC_ACC_DISCARD;
            fl->file = f;
            fl->pos = t->items[i]->pos;
        }
        return r;
    case TKC_TYFUNC: {
        uint32_t mark = k->ngscope, ngen = 0;
        Ty **gen = mkgenerics(k, f, t->gen, &ngen);
        Fn *fn = KNEW(k, Fn);
        tkc_Type pk;
        memset(&pk, 0, sizeof pk);
        pk.kind = TKC_TYPACK;
        pk.n = t->n;
        pk.items = t->items;
        fn->ret = convlist(k, f, t->a);
        if (hasspread(t)) {
            Param *ps = NULL;
            uint32_t n = 0, cap = 0, j;
            params(k, f, t, &ps, &n, &cap, 0);
            fn->par.v = (Ty **)karena(k, (n ? n : 1) * sizeof(Ty *));
            fn->labels = (Atom **)karena(k, (n ? n : 1) * sizeof(Atom *));
            fn->skip = (uint8_t *)karena(k, n ? n : 1);
            for (i = 0; i < n; i++) {
                Ty *x = conv(k, ps[i].f, ps[i].t);
                if (i + 1 == n && (ps[i].t->flags & TKC_TYF_VARIADIC)) {
                    fn->par.tail = x;
                    break;
                }
                fn->labels[fn->par.n] = ps[i].label ? natom(k, ps[i].label) : NULL;
                fn->skip[fn->par.n] = ps[i].skip;
                for (j = 0; ps[i].label && j < fn->par.n; j++)
                    if (fn->labels[j] == fn->labels[fn->par.n])
                        kerror(k, E1174, ps[i].t->pos, "the label '%s:' is twice in the parameters", ps[i].label->data);
                fn->par.v[fn->par.n++] = x;
            }
        } else
            fn->par = convlist(k, f, &pk);
        if (t->names && !hasspread(t)) {
            /* Labels and = nil (docs/language/type-annotations.md). */
            fn->labels = (Atom **)karena(k, (fn->par.n ? fn->par.n : 1) * sizeof(Atom *));
            fn->skip = (uint8_t *)karena(k, fn->par.n ? fn->par.n : 1);
            for (i = 0; i < fn->par.n && i < t->n; i++) {
                fn->labels[i] = natom(k, t->names[i]);
                fn->skip[i] = t->access[i];
            }
        }
        fn->nreq = fn->par.n;
        while (fn->nreq > 0 && (tmaynil(k, fn->par.v[fn->nreq - 1]) ||
                                tisany(tresolve(k, fn->par.v[fn->nreq - 1])) ||
                                tresolve(k, fn->par.v[fn->nreq - 1])->k == K_UNKNOWN))
            fn->nreq--;
        fn->ngen = ngen;
        fn->gen = gen;
        fn->async = (t->flags & TKC_TYF_ASYNC) != 0;
        fn->throws = (t->flags & TKC_TYF_THROWS) != 0;
        if (t->attrs)
            applyattrs(k, f, fn, t->attrs);
        gpop(k, mark);
        return tfunc(k, fn);
    }
    case TKC_TYPACK:
        if (t->n == 1)
            return conv(k, f, t->items[0]);
        if (t->n == 0)
            return TY_NIL;
        kerror(k, E1045, t->pos, "a list of types is not a type here");
        return TY_ERR;
    case TKC_TYOPT:
        return toptional(k, conv(k, f, t->a));
    case TKC_TYUNION: case TKC_TYINTER: {
        Ty **v = (Ty **)karena(k, t->n * sizeof(Ty *));
        for (i = 0; i < t->n; i++)
            v[i] = conv(k, f, t->items[i]);
        return t->kind == TKC_TYUNION ? tunion(k, v, t->n) : tinter(k, v, t->n);
    }
    case TKC_TYTYPEOF:
        if (f->isdefs && t->e && t->e->kind == TKC_ENAME) {
            TypeDef *d = findtype(k, f, natom(k, ((const tkc_EName *)(const void *)t->e)->name));
            if (d && d->cls)
                return d->cls->typeobj;
        }
        return extype(k, t->e);
    case TKC_TYEACH: {
        Atom *name = natom(k, t->name);
        for (i = k->ngscope; i-- > 0;)
            if (k->gscope[i]->k == K_GPACK && k->gscope[i]->u.gen.name == name)
                return k->gscope[i];
        kerror(k, E1046, t->pos, "unknown type pack '%s'", name->s);
        return TY_ERR;
    }
    default:
        return TY_ANY;
    }
}

Ty *annot(K *k, File *f, int what, uint32_t pos)
{
    const tkc_Type *t = (const tkc_Type *)ann(f, what, pos);
    return t ? conv(k, f, t) : NULL;
}

/* ---- Function signatures. ---- */

Fn *sigof(K *k, File *f, const tkc_Func *fn, Class *cls)
{
    Fn *s = (Fn *)pget(&k->fns, fn);
    uint32_t i, mark, n = 0, req = 0;
    const tkc_Type *rt;
    if (s)
        return s;
    s = KNEW(k, Fn);
    pset(k, &k->fns, fn, s);
    mark = k->ngscope;
    if (cls)
        for (i = 0; i < cls->ngen; i++)
            gpush(k, cls->gen[i]);
    s->gen = mkgenerics(k, f, (const tkc_Generics *)ann(f, TKC_ANN_GEN, fn->pos), &s->ngen);
    s->par.v = (Ty **)karena(k, (fn->nparams ? fn->nparams : 1) * sizeof(Ty *));
    s->labels = (Atom **)karena(k, (fn->nparams ? fn->nparams : 1) * sizeof(Atom *));
    s->skip = (uint8_t *)karena(k, fn->nparams ? fn->nparams : 1);
    s->name = natom(k, fn->name);
    s->async = (fn->flags & TKC_FF_ASYNC) != 0;
    s->throws = (fn->flags & TKC_FF_THROWS) != 0;
    s->discardable = (fn->flags & TKC_FF_DISCARDABLE) != 0;
    s->declfile = f;
    s->declfunc = fn;
    {
        const tkc_Attr *al = (const tkc_Attr *)ann(f, TKC_ANN_ATTR, fn->pos);
        if (al) applyattrs(k, f, s, al);
    }
    for (i = 0; i < fn->nparams; i++) {
        const tkc_Param *pa = &fn->params[i];
        Ty *t = annot(k, f, TKC_ANN_BIND, pa->b.pos);
        if (i == 0 && (fn->flags & TKC_FF_METHOD) && pa->b.name && strcmp(pa->b.name->data, "self") == 0) {
            s->method = 1;
            if (t == NULL)
                t = cls ? cls->self : TY_ANY;
        }
        if (t == NULL)
            t = TY_ANY;
        /* In a definition file a last parameter of pack type takes the
           pack's values as separate arguments, as a native function receives
           them (docs/language/type-annotations.md). */
        if ((pa->flags & TKC_PF_VARIADIC) || (f && f->isdefs && i + 1 == fn->nparams && t->k == K_GPACK)) {
            s->par.tail = t;
            break;
        }
        s->labels[n] = natom(k, pa->label);
        s->skip[n] = pa->def != NULL;
        s->par.v[n++] = pa->def ? toptional(k, t) : t;
        if (!pa->def && !tmaynil(k, t) && !tisany(t) && t->k != K_UNKNOWN)
            req = n;
    }
    s->par.n = n;
    if (fn->flags & TKC_FF_VARARG)
        s->par.tail = TY_ANY;
    s->nreq = req;
    rt = (const tkc_Type *)ann(f, TKC_ANN_RET, fn->pos);
    if (rt)
        s->ret = convlist(k, f, rt);
    else
        s->ret.tail = TY_ANY, s->ret.v = (Ty **)karena(k, sizeof(Ty *));
    if (fn->flags & TKC_FF_INIT) {
        /* init returns the instance. */
        s->ret.n = 1;
        s->ret.v = (Ty **)karena(k, sizeof(Ty *));
        s->ret.v[0] = cls ? cls->self : TY_ANY;
        s->ret.tail = NULL;
    }
    gpop(k, mark);
    return s;
}

/* ---- Declared types. ---- */

Class *classfor(K *k, const void *key)
{
    return (Class *)pget(&k->classes, key);
}

Class *mkclass(K *k, File *f, const tkc_SType *s)
{
    if (s->h.op == TKC_TEXTENSION && !f->isdefs && !f->library) f->sharedwrite = 1;
    Class *c = classfor(k, s);
    TypeDef *d;
    uint32_t mark;
    if (c)
        return c;
    c = KNEW(k, Class);
    c->name = natom(k, s->name);
    c->kind = s->h.op == TKC_TENUM ? C_ENUM : s->h.op == TKC_TPROTOCOL ? C_PROTOCOL : C_CLASS;
    c->native = (uint8_t)f->isdefs;
    c->is_value = s->is_value;
    c->file = f;
    c->pos = s->b.pos;
    c->decl = s;
    pset(k, &k->classes, s, c);
    if (s->info)
        pset(k, &k->classes, s->info, c);
    mark = k->ngscope;
    c->gen = mkgenerics(k, f, (const tkc_Generics *)ann(f, TKC_ANN_GEN, s->h.pos), &c->ngen);
    gpop(k, mark);
    c->self = tnew(k, K_CLASS);
    c->self->u.cls.c = c;
    c->self->u.cls.args = c->ngen ? c->gen : NULL;
    c->self->u.cls.nargs = c->ngen;
    c->typeobj = tnew(k, K_TYPEOBJ);
    c->typeobj->u.cls.c = c;
    d = deftype(k, f, c->name, s->b.pos);
    if (d->cls == NULL && d->alias == NULL) {
        d->cls = c;
        d->ispublic = (s->h.flags & TKC_NF_PUBLIC) != 0;
        d->state = 2;
        d->t = c->self;
    }
    return c;
}

static Mem *addmem(K *k, Class *c, Atom *name, int kind, Ty *t, uint32_t pos)
{
    Mem *m;
    if (c->nmem == c->capmem) {
        uint32_t cap = c->capmem ? c->capmem * 2 : 8;
        Mem *p = (Mem *)karena(k, cap * sizeof(Mem));
        if (c->nmem)
            if (c->nmem) memcpy(p, c->mems, c->nmem * sizeof(Mem));
        c->mems = p;
        c->capmem = cap;
    }
    m = &c->mems[c->nmem++];
    memset(m, 0, sizeof *m);
    m->name = name;
    m->kind = (uint8_t)kind;
    m->t = t;
    m->pos = pos;
    m->file = c->file;
    return m;
}

/* The declared type named by `is T` paths and conformance lists. */
static Class *classnamed(K *k, File *f, const tkc_Node *path)
{
    TypeDef *d = NULL;
    if (path->kind == TKC_ETYPE)
        path = ((const tkc_EType *)(const void *)path)->path;
    if (path->kind == TKC_ENAME) {
        Atom *name = natom(k, ((const tkc_EName *)(const void *)path)->name);
        /* A selected type, as in annotations (docs/language/modules.md#selective-imports). */
        Import *im = findimport(f, name);
        d = im && im->decl->module && !im->sub && !tisany(tresolve(k, im->module)) ? moduletype(k, im->module, name)
                                                                                   : findtype(k, f, name);
    } else if (path->kind == TKC_EFIELD) {
        const tkc_EField *fe = (const tkc_EField *)(const void *)path;
        if (fe->obj && fe->obj->kind == TKC_ENAME) {
            Atom *name = natom(k, ((const tkc_EName *)(const void *)fe->obj)->name);
            Import *im = findimport(f, name);
            if (im)
                d = moduletype(k, im->module, natom(k, fe->name));
            else {
                Field *global = k->globals ? sfield(k->globals, name) : NULL;
                if (global)
                    d = moduletype(k, global->t, natom(k, fe->name));
            }
        }
    }
    if (d && d->cls)
        return d->cls;
    if (d && !d->cls) {
        Ty *t = tdefresolve(k, d);
        if (t->k == K_CLASS)
            return t->u.cls.c;
    }
    return NULL;
}

Class *classpath(K *k, File *f, const tkc_Node *path)
{
    return classnamed(k, f, path);
}

/* A member's type from its declaration. */
static Ty *proptype(K *k, File *f, const tkc_Member *m)
{
    Ty *t = annot(k, f, TKC_ANN_BIND, m->pos);
    if (t)
        return t;
    if (m->value) {
        if (m->value->kind == TKC_ENIL)
            return TY_ANY;
        return twiden(k, extype(k, m->value));
    }
    return TY_ANY;
}

static void fillmember(K *k, Class *c, const tkc_Member *m)
{
    File *f = c->file;
    Atom *name = natom(k, m->name);
    Mem *x;
    switch (m->kind) {
    case TKC_MPROP:
        x = addmem(k, c, name, (m->flags & TKC_MF_STATIC) ? M_STATIC : M_PROP, NULL, m->pos);
        x->let = (m->flags & TKC_MF_LET) != 0;
        x->hasdef = m->value != NULL;
        x->m = m;
        /* Its default may solve call summaries that read this class's
           members: until its own type is known, the property is Any. */
        x->t = TY_ANY;
        x->t = proptype(k, f, m);
        break;
    case TKC_MFUNC: case TKC_MOP: case TKC_MINIT: {
        Fn *s = sigof(k, f, m->f, c);
        int kind = m->kind == TKC_MOP ? M_OP : m->kind == TKC_MINIT ? M_INIT
                 : (m->flags & TKC_MF_STATIC) ? M_STATIC : M_METHOD;
        x = addmem(k, c, name, kind, tfunc(k, s), m->pos);
        x->override = (m->flags & TKC_MF_OVERRIDE) != 0;
        x->m = m;
        break;
    }
    case TKC_MSUBSCRIPT:
        c->hassub = 1;
        break;
    case TKC_MCASE: {
        Ty *t = c->self;
        const tkc_Type *pk = (const tkc_Type *)ann(f, TKC_ANN_TUPLE, m->pos);
        if (m->nassoc) {
            Fn *s = KNEW(k, Fn);
            uint32_t i;
            s->par = pk ? convlist(k, f, pk) : s->par;
            if (!pk) {
                s->par.n = m->nassoc;
                s->par.v = (Ty **)karena(k, m->nassoc * sizeof(Ty *));
                for (i = 0; i < m->nassoc; i++)
                    s->par.v[i] = TY_ANY;
            }
            s->labels = (Atom **)karena(k, m->nassoc * sizeof(Atom *));
            for (i = 0; i < m->nassoc && i < s->par.n; i++)
                s->labels[i] = natom(k, m->labels[i]);
            s->nreq = s->par.n;
            s->ret.n = 1;
            s->ret.v = (Ty **)karena(k, sizeof(Ty *));
            s->ret.v[0] = c->self;
            s->gen = c->gen;
            s->ngen = c->ngen;
            s->name = name;
            t = tfunc(k, s);
        } else if (m->value && c->raw == NULL) {
            c->raw = twiden(k, extype(k, m->value));
        }
        x = addmem(k, c, name, M_CASE, t, m->pos);
        x->m = m;
        break;
    }
    default:
        break;
    }
}

/* The memberwise initializer: stored properties, parents' first, by
   label. */
static Fn *memberwise(K *k, Class *c)
{
    Class *chain[32];
    uint32_t nchain = 0, i, j, n = 0;
    Fn *s;
    Class *x;
    for (x = c; x && nchain < 32; x = x->parent)
        chain[nchain++] = x;
    for (i = 0; i < nchain; i++)
        for (j = 0; j < chain[i]->nmem; j++)
            n += chain[i]->mems[j].kind == M_PROP;
    s = fnew(k, n, 1);
    s->labels = (Atom **)karena(k, (n ? n : 1) * sizeof(Atom *));
    s->skip = (uint8_t *)karena(k, n ? n : 1);
    s->ret.v[0] = c->self;
    s->nreq = 0;
    s->gen = c->gen;
    s->ngen = c->ngen;
    s->name = c->name;
    n = 0;
    for (i = nchain; i-- > 0;)
        for (j = 0; j < chain[i]->nmem; j++)
            if (chain[i]->mems[j].kind == M_PROP) {
                s->labels[n] = chain[i]->mems[j].name;
                s->skip[n] = chain[i]->mems[j].hasdef;
                s->par.v[n++] = toptional(k, chain[i]->mems[j].t);
            }
    return s;
}

const tkc_Func *ksubscript(K *k, Class *cls, int write, File **file, Class **owner)
{
    for (; cls; cls = cls->parent) {
        const tkc_Member *member = NULL;
        const tkc_SType *decl;
        uint32_t i;
        kwork(k, KWORK_DEPENDENCY, 1);
        cfill(k, cls);
        if (cls->native || cls->kind == C_PROTOCOL || !(decl = cls->decl)) return NULL;
        if (decl->info) {
            const tkc_MemberLink *link;
            for (link = decl->info->mems; link; link = link->next) {
                kwork(k, KWORK_AST, 1);
                if (link->m->kind == TKC_MSUBSCRIPT) { member = link->m; break; }
            }
        } else {
            for (i = 0; i < decl->nmem; i++) {
                kwork(k, KWORK_AST, 1);
                if (decl->mems[i].kind == TKC_MSUBSCRIPT) { member = &decl->mems[i]; break; }
            }
        }
        if (member && (!write || member->f2)) {
            *file = cls->file;
            *owner = cls;
            return write ? member->f2 : member->f;
        }
    }
    return NULL;
}

void cfill(K *k, Class *c)
{
    const tkc_SType *s = c->decl;
    File *saved = k->cur;
    uint32_t i, mark;
    if (c->filled || s == NULL)
        return;
    ktouchfile(k, c->file, c);
    c->filled = 1;
    k->cur = c->file;
    mark = k->ngscope;
    for (i = 0; i < c->ngen; i++)
        gpush(k, c->gen[i]);
    /* The parent and protocols. */
    for (i = 0; i < s->ninh; i++) {
        Class *p = classnamed(k, c->file, s->inherits[i]);
        if (p == NULL) {
            if (i == 0 && c->kind == C_CLASS)
                c->openparent = 1;
            continue;
        }
        if (i == 0 && c->kind == C_CLASS && p->kind == C_CLASS && !cdescends(p, c)) {
            c->parent = p;
        } else if ((p->kind == C_PROTOCOL || c->kind == C_PROTOCOL) && !cdescends(p, c)) {
            Class **np = (Class **)karena(k, (c->nproto + 1) * sizeof(Class *));
            if (c->nproto)
                if (c->nproto) memcpy(np, c->protos, c->nproto * sizeof(Class *));
            np[c->nproto++] = p;
            c->protos = np;
        }
    }
    if (s->info) {
        tkc_MemberLink *ml;
        for (ml = s->info->mems; ml; ml = ml->next)
            fillmember(k, c, ml->m);
    } else {
        for (i = 0; i < s->nmem; i++)
            fillmember(k, c, &s->mems[i]);
    }
    /* Extensions in other files (and conformances they add) are not
       seen; those in this file are part of info's members. */
    for (i = 0; i < c->nmem; i++)
        if (c->mems[i].kind == M_INIT) {
            Fn *init = c->mems[i].t->u.fn, *ctor = KNEW(k, Fn);
            *ctor = *init;
            if (init->method && init->par.n > 0) {
                ctor->par.v = init->par.v + 1;
                ctor->par.n = init->par.n - 1;
                ctor->labels = init->labels ? init->labels + 1 : NULL;
                ctor->skip = init->skip ? init->skip + 1 : NULL;
                ctor->nreq = init->nreq ? init->nreq - 1 : 0;
                ctor->method = 0;
                ctor->clauses = NULL;
                ctor->nclause = 0;
                ctor->clausesparsed = 0;
            }
            ctor->gen = c->gen;
            ctor->ngen = c->ngen;
            ctor->name = c->name;
            c->ctor = ctor;
            break;
        }
    if (c->ctor == NULL && c->kind != C_ENUM && c->kind != C_PROTOCOL) {
        Class *p;
        for (p = c->parent; p; p = p->parent) {
            cfill(k, p);
            if (p->ctor && p->decl && p->ctor != NULL) {
                uint32_t j;
                int hasinit = 0;
                for (j = 0; j < p->nmem; j++)
                    hasinit |= p->mems[j].kind == M_INIT;
                if (hasinit) {
                    Fn *ctor = KNEW(k, Fn);
                    *ctor = *p->ctor;
                    ctor->ret.v = (Ty **)karena(k, sizeof(Ty *));
                    ctor->ret.v[0] = c->self;
                    ctor->ret.n = 1;
                    c->ctor = ctor;
                    break;
                }
            }
        }
        if (c->ctor == NULL)
            c->ctor = memberwise(k, c);
    }
    if (c->is_value) {
        uint32_t vi;
        if (c->parent != NULL || c->openparent)
            kerror(k, E1175, c->pos, "'struct %s' cannot inherit from a superclass", c->name->s);
        if (c->hassub)
            kerror(k, E1175, c->pos, "'struct %s' cannot declare a subscript", c->name->s);
        for (vi = 0; vi < s->nmem; vi++) {
            if (s->mems[vi].kind == TKC_MDEINIT)
                kerror(k, E1175, s->mems[vi].pos, "'struct %s' cannot declare deinit", c->name->s);
        }
        for (vi = 0; vi < c->nmem; vi++) {
            Mem *m = &c->mems[vi];
            Ty *ft;
            if (m->kind != M_PROP)
                continue;
            ft = m->t ? tresolve(k, m->t) : NULL;
            if (!ft)
                continue;
            if (ft->k == K_NUMBER || ft->k == K_INT || ft->k == K_BOOL || ft->k == K_VECTOR)
                continue;
            if (ft->k == K_CLASS && ft->u.cls.c && ft->u.cls.c->is_value) {
                /* Check for direct or indirect value-type cycle. */
                Class *cur = ft->u.cls.c;
                Class *stack[32];
                uint32_t sp = 0, step = 0;
                int cyclic = (cur == c);
                if (!cyclic)
                    stack[sp++] = cur;
                while (!cyclic && sp > 0 && step < 256) {
                    Class *top = stack[--sp];
                    uint32_t fi;
                    step++;
                    if (top->filled) {
                        for (fi = 0; fi < top->nmem; fi++) {
                            Ty *nt;
                            if (top->mems[fi].kind != M_PROP || !top->mems[fi].t) continue;
                            nt = tresolve(k, top->mems[fi].t);
                            if (nt && nt->k == K_CLASS && nt->u.cls.c && nt->u.cls.c->is_value) {
                                if (nt->u.cls.c == c) { cyclic = 1; break; }
                                if (sp < 32) stack[sp++] = nt->u.cls.c;
                            }
                        }
                    }
                }
                if (cyclic)
                    kerror(k, E1175, m->pos, "'struct %s' cannot recursively contain itself", c->name->s);
                continue;
            }
            kerror(k, E1175, m->pos,
                   "'struct %s' property '%s' must be Double, Int, Bool, Vector, or another struct",
                   c->name->s, m->name ? m->name->s : "");
        }
    }
    gpop(k, mark);
    k->cur = saved;
}

/* ---- Declarations of a file. ---- */

static void addimport(K *k, File *f, const tkc_SImport *s);

static void declstmts(K *k, File *f, const tkc_Node *body)
{
    const tkc_EList *b = (const tkc_EList *)(const void *)body;
    /* Advance before loading: a cycle can finish the remaining declarations
       while this import waits, without declaring any statement twice. */
    while (f->declarationnext < b->n) {
        const tkc_Node *s = b->items[f->declarationnext++];
        if (s->kind == TKC_STYPE) {
            const tkc_SType *x = (const tkc_SType *)(const void *)s;
            if (x->h.op != TKC_TEXTENSION)
                mkclass(k, f, x);
        } else if (s->kind == TKC_SIMPORT) {
            addimport(k, f, (const tkc_SImport *)(const void *)s);
        }
    }
}

typedef struct Module {
    struct Module *next;
    char *key;
    Ty *t;
    File *f;
    int loading;
} Module;

static Module *findmod(K *k, const char *key);
static Ty *importhost(K *k, const char *name, int *found);
static char *kneed(K *k, size_t n);

/* A loading module's interface (an import cycle), from the annotations of
   its public declarations (docs/language/modules.md). */
static Ty *declaredexports(K *k, File *g)
{
    Ty *t;
    const tkc_EList *b;
    uint32_t i, j;
    File *saved = k->cur;
    if (g == NULL || !g->parsed)
        return TY_ANY;
    k->cur = g;
    /* A back edge may reach a file before its later imports and classes.
       Complete those headers before interpreting their public annotations. */
    declare_file(k, g);
    t = ttable(k, 0);
    b = (const tkc_EList *)(const void *)g->S.main->body;
    for (i = 0; i < b->n; i++) {
        const tkc_Node *s = b->items[i];
        if (!(s->flags & TKC_NF_PUBLIC))
            continue;
        if (s->kind == TKC_SFUNC && ((const tkc_SFunc *)(const void *)s)->npath == 1) {
            const tkc_SFunc *x = (const tkc_SFunc *)(const void *)s;
            saddfield(k, t->u.tab, natom(k, x->b.name), tfunc(k, sigof(k, g, x->f, NULL)));
        } else if (s->kind == TKC_SLOCAL) {
            const tkc_SLocal *x = (const tkc_SLocal *)(const void *)s;
            for (j = 0; j < x->nt; j++) {
                Ty *a = annot(k, g, TKC_ANN_BIND, x->targets[j].pos);
                Field *fl = saddfield(k, t->u.tab, natom(k, x->targets[j].name), a ? a : TY_ANY);
                fl->acc = (x->h.op & TKC_BIND_LET) ? ACC_LET : ACC_VAR;
            }
        }
    }
    k->cur = saved;
    return t;
}

static void addimport(K *k, File *f, const tkc_SImport *s)
{
    if (s->module && !f->isdefs && !f->library) f->sharedwrite = 1;
    Import *im = KNEW(k, Import);
    im->name = natom(k, s->b.name);
    im->decl = s;
    im->next = f->imports;
    f->imports = im;
    {
        Import *r = NULL;
        if (s->module && s->root)
            for (r = f->roots; r && r->decl->root != s->root; r = r->nextroot)
                ;
        if (r == NULL) {
            im->nextroot = f->roots;
            f->roots = im;
            f->nroots++;
        }
    }
    TypeDef *d = NULL;
    if (!s->module) {
        /* The name is also the module's interface (docs/language/modules.md),
           a placeholder while the import runs: a cycle back into this file
           reads it before it is known. */
        d = deftype(k, f, im->name, s->b.pos);
        if (d->state == 2 || d->alias || d->cls || d->tfunc)
            d = NULL;
        else
            d->state = 1;
    }
    if (s->path) {
        im->module = importpath(k, f, s->path->data, &im->chunk, d);
    } else if (s->module && s->submodule) {
        /* A namespace's module, which the front end asked the host about
           (docs/language/modules.md#sub-modules). */
        size_t n = strlen(s->module->data) + strlen(s->b.name->data) + 2;
        char *sub = kneed(k, n);
        int found;
        Ty *st;
        snprintf(sub, n, "%s.%s", s->module->data, s->b.name->data);
        st = importhost(k, sub, &found);
        kfree(k, sub);
        if (found) {
            TypeDef *sd = deftype(k, f, im->name, s->b.pos);
            im->module = st;
            im->sub = 1;
            /* Its name is also the module's interface, as for import Name. */
            if (!(sd->state == 2 || sd->alias || sd->cls || sd->tfunc)) {
                sd->t = tinterface(k, st);
                sd->state = 2;
            }
        } else {
            im->module = importname(k, s->module->data);
        }
    } else if (s->module) {
        im->module = importname(k, s->module->data);
    } else {
        im->module = importname(k, s->b.name->data);
    }
    if (d) {
        Module *m = s->path && im->chunk ? findmod(k, im->chunk) : NULL;
        Ty *exports = m && (m->loading || (m->f && m->f->checking)) ? declaredexports(k, m->f) : im->module;
        d->t = tinterface(k, exports);
        d->state = 2;
    }
}

void declare_file(K *k, File *f)
{
    uint32_t i;
    if (f->declared) return;
    /* Aliases and type functions, from the hook. */
    for (i = 0; !f->declaring && i < f->nann; i++) {
        Ann *a = &f->anns[i];
        if (a->what == TKC_ANN_ALIAS) {
            const tkc_TypeAlias *al = (const tkc_TypeAlias *)a->info;
            TypeDef *d = deftype(k, f, natom(k, al->name), a->pos);
            d->alias = al;
            d->ispublic = al->ispublic || f->isdefs;
        } else if (a->what == TKC_ANN_TYPEFUNC) {
            const tkc_TypeFunc *tf = (const tkc_TypeFunc *)a->info;
            TypeDef *d = deftype(k, f, natom(k, tf->name), a->pos);
            d->tfunc = tf;
            d->state = 2;
            d->t = TY_ANY;
        } else if (a->what == TKC_ANN_EFFECT) {
            const tkc_EffectDecl *ed = (const tkc_EffectDecl *)a->info;
            addeffectdecl(k, f, natom(k, ed->name), ed->pos, ed->ispublic || f->isdefs);
        }
    }
    f->declaring = 1;
    if (f->S.main)
        declstmts(k, f, f->S.main->body);
    f->declared = 1;
}

/* ---- Modules. ---- */

static Module *findmod(K *k, const char *key)
{
    Module *m;
    for (m = k->mods; m; m = m->next)
        if (strcmp(m->key, key) == 0)
            return m;
    return NULL;
}

static Module *newmod(K *k, const char *key)
{
    Module *m = (Module *)kglobalarena(k, sizeof(Module));
    m->key = (char *)kglobalarena(k, strlen(key) + 1);
    strcpy(m->key, key);
    m->next = k->mods;
    k->mods = m;
    return m;
}

Ty *importpath(K *k, File *from, const char *path, char **chunkout, TypeDef *alias)
{
    char *src = NULL, *chunk = NULL;
    size_t len = 0;
    Module *m;
    File *f;
    int loaded;
    kwork(k, KWORK_DEPENDENCY, 1);
    if (k->host.load == NULL) return TY_ANY;
    loaded = k->host.load(k->host.ud, from->chunk, path, NULL, &len, &chunk);
    if (loaded == TKT_LOAD_DYNAMIC) return TY_ANY;
    if (loaded != TKT_LOAD_SOURCE)
        kabort(k, TKT_OP_INPUT);
    khostload(k, NULL, 0, &chunk);
    if (chunkout) {
        *chunkout = (char *)karena(k, strlen(chunk) + 1);
        strcpy(*chunkout, chunk);
    }
    m = findmod(k, chunk);
    if (m) {
        kfree(k, chunk);
        if (m->f && m->f->checking) {
            Module *active;
            if (alias) {
                alias->nextimport = m->f->importalias;
                m->f->importalias = alias;
            }
            for (active = k->mods; active; active = active->next) {
                kwork(k, KWORK_DEPENDENCY, 1);
                if (active->f && active->f->checking)
                    active->f->interfacecycle = 1;
            }
        }
        if (m->f && !m->f->checked && !m->f->checking) {
            m->f->importalias = alias;
            checkfile(k, m->f);
            m->t = m->f->module ? m->f->module : TY_ANY;
            m->loading = 0;
        }
        return m->loading || (m->f && m->f->checking) ? TY_ANY : m->t;
    }
    kfree(k, chunk);
    chunk = NULL;
    if (k->host.load(k->host.ud, from->chunk, path, &src, &len, &chunk) != TKT_LOAD_SOURCE)
        kabort(k, TKT_OP_INPUT);
    khostload(k, &src, len, &chunk);
    m = newmod(k, chunk);
    m->loading = 1;
    m->t = TY_ANY;
    f = kopen(k, chunk, src, len, 0);
    kfree(k, chunk);
    m->f = f;
    /* A syntax-failed file is never checked and cannot retain an importer's
       pending alias after that importer is replaced. */
    f->importalias = f->parsed ? alias : NULL;
    checkfile(k, f);
    m->t = f->module ? f->module : TY_ANY;
    m->loading = 0;
    return m->t;
}

void publishinterface(K *k, File *f)
{
    Module *m;
    File *saved = k->cur;
    if (f->interfacecycle) {
        /* Finish the headers of the active cycle before any of its bodies.
           This also loads imports after the back edge, so their annotations
           are available regardless of entry point or cycle length. */
        for (m = k->mods; m; m = m->next) {
            kwork(k, KWORK_DEPENDENCY, 1);
            if (m->f && m->f->checking && !m->f->declared) {
                k->cur = m->f;
                declare_file(k, m->f);
            }
        }
        for (m = k->mods; m; m = m->next) {
            kwork(k, KWORK_DEPENDENCY, 1);
            if (m->f && m->f->interfacecycle && m->f->importalias) {
                Ty *iface = tinterface(k, declaredexports(k, m->f));
                while (m->f->importalias) {
                    TypeDef *alias = m->f->importalias;
                    m->f->importalias = alias->nextimport;
                    alias->nextimport = NULL;
                    alias->t = iface;
                    alias->state = 2;
                }
            }
        }
    }
    f->importalias = NULL;
    k->cur = saved;
}

/* Loads a definition file into fields (module fields, or the globals):
   its lets, and the values of protocols with init or statics. */
static void loaddefs(K *k, File *f, Shape *fields)
{
    const tkc_EList *b;
    uint32_t i, j;
    File *saved = k->cur;
    if (!f->parsed)
        return;
    k->cur = f;
    declare_file(k, f);
    b = (const tkc_EList *)(const void *)f->S.main->body;
    for (i = 0; i < b->n; i++) {
        const tkc_Node *s = b->items[i];
        if (s->kind == TKC_SLOCAL) {
            const tkc_SLocal *x = (const tkc_SLocal *)(const void *)s;
            for (j = 0; j < x->nt; j++) {
                Ty *t = annot(k, f, TKC_ANN_BIND, x->targets[j].pos);
                Field *fl;
                const tkc_Attr *al = (const tkc_Attr *)ann(f, TKC_ANN_ATTR, x->targets[j].pos);
                int hasdisc = ann(f, TKC_ANN_DISCARD, x->targets[j].pos) != NULL;
                t = applytyattrs(k, f, t, hasdisc, al);
                fl = saddfield(k, fields, natom(k, x->targets[j].name), t ? t : TY_ANY);
                fl->t = t ? t : TY_ANY;
                fl->file = f;
                fl->pos = x->targets[j].pos;
                fl->acc = (x->h.op & TKC_BIND_LET) ? ACC_LET : ACC_VAR;
            }
        } else if (s->kind == TKC_STYPE && ((const tkc_SType *)(const void *)s)->h.op == TKC_TEXTENSION) {
            /* extension String { func m() -> T {} }: methods of a primitive. */
            const tkc_SType *x = (const tkc_SType *)(const void *)s;
            const char *nm = x->name->data;
            int which = strcmp(nm, "String") == 0 ? 0 : strcmp(nm, "Vector") == 0 ? 1 : strcmp(nm, "Buffer") == 0 ? 2 : -1;
            if (which < 0)
                continue;
            if (k->primext[which] == NULL)
                k->primext[which] = ttable(k, 0)->u.tab;
            for (j = 0; j < x->nmem; j++)
                if (x->mems[j].kind == TKC_MFUNC) {
                    Atom *mn = natom(k, x->mems[j].name);
                    Ty *mt = tfunc(k, sigof(k, f, x->mems[j].f, NULL));
                    Field *fl = saddfield(k, k->primext[which], mn, mt), *lib;
                    fl->file = f;
                    fl->pos = x->mems[j].pos;
                    /* and in the library: string.hasPrefix(s, p) */
                    lib = k->globals ? sfield(k->globals, which == 0 ? k->a_string : which == 1 ? k->a_vector
                                                                                         : k->a_buffer) : NULL;
                    if (lib && tresolve(k, lib->t)->k == K_TABLE) {
                        Field *lf = saddfield(k, tresolve(k, lib->t)->u.tab, mn, mt);
                        lf->file = f;
                        lf->pos = x->mems[j].pos;
                    }
                }
        } else if (s->kind == TKC_STYPE) {
            const tkc_SType *x = (const tkc_SType *)(const void *)s;
            Class *c = classfor(k, x);
            int value = 0;
            if (c == NULL)
                continue;
            for (j = 0; j < x->nmem; j++)
                value |= x->mems[j].kind == TKC_MINIT || (x->mems[j].flags & TKC_MF_STATIC);
            if (value && f != k->std && sfield(fields, c->name) == NULL) {
                Field *fl = saddfield(k, fields, c->name, c->typeobj);
                fl->file = f;
                fl->pos = c->pos;
                fl->acc = ACC_LET;
            }
        }
    }
    k->cur = saved;
}

void loadstd(K *k)
{
    tkt_ModuleSrc ms;
    char *src;
    size_t len;
    k->globals = ttable(k, 0)->u.tab;
    memset(&ms, 0, sizeof ms);
    if (k->host.module == NULL || !k->host.module(k->host.ud, NULL, "", &ms) || ms.types == NULL)
        return;
    len = strlen(ms.types);
    src = (char *)kalloc(k, len + 1);
    if (src == NULL) {
        k->oom = 1;
        TKC_LONGJMP(*k->jmp, 1);
    }
    memcpy(src, ms.types, len + 1);
    k->std = kopen(k, "types.tork", src, len, 1);
    {
        File *saved = k->cur;
        k->cur = k->std;
        k->globals = ttable(k, 0)->u.tab;
        k->cur = saved;
    }
    loaddefs(k, k->std, k->globals);
}

/* A host module from Tork source: the interface of its file, found by its
   chunk name as an import of its path is, so a recheck of the file is seen. */
static Ty *importsource(K *k, const char *chunk, const char *text)
{
    Module *m = findmod(k, chunk);
    File *f;
    size_t len = strlen(text);
    char *src;
    kwork(k, KWORK_DEPENDENCY, 1);
    if (m) {
        if (m->f && !m->f->checked && !m->f->checking) {
            checkfile(k, m->f);
            m->t = m->f->module ? m->f->module : TY_ANY;
            m->loading = 0;
        }
        return m->loading || (m->f && m->f->checking) ? TY_ANY : m->t;
    }
    src = (char *)kalloc(k, len + 1);
    if (src == NULL) {
        k->oom = 1;
        TKC_LONGJMP(*k->jmp, 1);
    }
    memcpy(src, text, len + 1);
    m = newmod(k, chunk);
    m->loading = 1;
    m->t = TY_ANY;
    f = kopen(k, chunk, src, len, 0);
    m->f = f;
    checkfile(k, f);
    m->t = f->module ? f->module : TY_ANY;
    m->loading = 0;
    return m->t;
}

/* A copy of s in the current file's arena, or NULL. */
static const char *kcopy(K *k, const char *s)
{
    char *c;
    if (s == NULL)
        return NULL;
    c = (char *)karena(k, strlen(s) + 1);
    strcpy(c, s);
    return c;
}

/* n bytes from the host's accounted allocator, or an out-of-memory abort. */
static char *kneed(K *k, size_t n)
{
    char *p = (char *)kalloc(k, n);
    if (p == NULL) {
        k->oom = 1;
        TKC_LONGJMP(*k->jmp, 1);
    }
    return p;
}

/* The host's module name, asked for from the current file (a definition asks
   from its origin), or Any; *found reports whether the host has it. A module
   is keyed by its origin when the host gives one, so a package sees only the
   modules it reaches (docs/toolchain/check.md#modules-and-globals). */
static Ty *importhost(K *k, const char *name, int *found)
{
    tkt_ModuleSrc ms;
    Module *m;
    char *key;
    size_t keylen;
    Ty *mt;
    int i;
    *found = 0;
    memset(&ms, 0, sizeof ms);
    if (k->host.module == NULL ||
        !k->host.module(k->host.ud, k->cur ? (k->cur->origin ? k->cur->origin : k->cur->chunk) : NULL, name, &ms))
        return TY_ANY;
    *found = 1;
    if (ms.source && ms.sourcechunk)
        return importsource(k, ms.sourcechunk, ms.source);
    if (ms.nmodules > 0) {
        /* A namespace: a table of its modules, built for this import and owned
           by the importing file, so a recheck of a module is seen
           (docs/language/modules.md#sub-modules). */
        mt = ttable(k, 0);
        mt->u.tab->name = atom(k, name, strlen(name));
        for (i = 0; i < ms.nmodules; i++) {
            size_t n = strlen(name) + strlen(ms.modules[i]) + 2;
            char *sub = kneed(k, n);
            int subfound;
            Ty *st;
            snprintf(sub, n, "%s.%s", name, ms.modules[i]);
            st = importhost(k, sub, &subfound);
            kfree(k, sub);
            saddfield(k, mt->u.tab, atom(k, ms.modules[i], strlen(ms.modules[i])), st);
        }
        return mt;
    }
    keylen = strlen(name) + (ms.origin ? strlen(ms.origin) + 1 : 0) + 2;
    key = kneed(k, keylen);
    if (ms.origin)
        snprintf(key, keylen, "@%s@%s", name, ms.origin);
    else
        snprintf(key, keylen, "@%s", name);
    m = findmod(k, key);
    if (m) {
        kfree(k, key);
        return m->loading ? TY_ANY : m->t;
    }
    m = newmod(k, key);
    kfree(k, key);
    m->loading = 1;
    m->t = TY_ANY;
    mt = NULL;
    if (ms.types) {
        size_t len = strlen(ms.types);
        char *src = (char *)kalloc(k, len + 1), chunk[300];
        if (src == NULL) {
            k->oom = 1;
            TKC_LONGJMP(*k->jmp, 1);
        }
        memcpy(src, ms.types, len + 1);
        snprintf(chunk, sizeof chunk, "%s/types.tork", name);
        m->f = kopen(k, chunk, src, len, 1);
        {
            File *saved = k->cur;
            k->cur = m->f;
            m->f->origin = kcopy(k, ms.origin);
            mt = ttable(k, 1);
            mt->u.tab->name = atom(k, name, strlen(name));
            k->cur = saved;
        }
        loaddefs(k, m->f, mt->u.tab);
    }
    for (i = 0; i < ms.nfiles; i++) {
        size_t len = strlen(ms.files[i]);
        char *src = (char *)kalloc(k, len + 1), chunk[300];
        File *f;
        if (src == NULL) {
            k->oom = 1;
            TKC_LONGJMP(*k->jmp, 1);
        }
        memcpy(src, ms.files[i], len + 1);
        snprintf(chunk, sizeof chunk, "%s/%s", name, ms.names[i]);
        f = kopen(k, chunk, src, len, 0);
        f->library = 1;
        /* `...` is the module table and the native table. */
        {
            File *saved = k->cur;
            k->cur = f;
            f->origin = kcopy(k, ms.origin);
            if (mt == NULL) {
                mt = ttable(k, 1);
                mt->u.tab->name = atom(k, name, strlen(name));
                m->f = f;
            }
            f->vararg.n = 1;
            f->vararg.v = (Ty **)karena(k, sizeof(Ty *));
            f->vararg.v[0] = mt;
            f->vararg.tail = TY_ANY;
            k->cur = saved;
        }
        checkfile(k, f);
    }
    if (mt == NULL) {
        mt = ttable(k, 1);
        mt->u.tab->name = atom(k, name, strlen(name));
    }
    mt->u.tab->open = 0;
    m->t = mt;
    m->loading = 0;
    return mt;
}

Ty *importname(K *k, const char *name)
{
    int found;
    return importhost(k, name, &found);
}

void modreplace(K *k, const char *chunk, File *f)
{
    Module *m = findmod(k, chunk);
    if (m == NULL)
        m = newmod(k, chunk);
    if (m) {
        m->loading = !f->checked;
        m->f = f;
        m->t = f->module ? f->module : TY_ANY;
    }
}

void modinvalidate(K *k)
{
    Module **p = &k->mods;
    PMap *maps[] = {&k->ifaces, &k->ifacemodules};
    uint32_t n, i;
    /* Both shapes belong to the module generation. Drop their cache entries
       before reclamation can free and reuse their addresses. */
    for (n = 0; n < sizeof maps / sizeof maps[0]; n++) {
        PMap *map = maps[n];
        for (i = 0; map->n && i <= map->mask; i++) {
            const Shape *shape = (const Shape *)map->k[i];
            kwork(k, KWORK_DEPENDENCY, 1);
            if (shape && shape->owner && shape->owner->dead) {
                pdelete(map, i);
                i = i ? i - 1 : UINT32_MAX;
            }
        }
    }
    while (*p) {
        Module *m = *p;
        if (k->revisionsdirty || (m->f && m->f->dead)) {
            *p = m->next;
            m->next = NULL;
            m->f = NULL;
            m->t = NULL;
        } else p = &m->next;
    }
}

TypeDef *moduletype(K *k, Ty *module, Atom *name)
{
    Module *m;
    module = tresolve(k, module);
    for (m = k->mods; m; m = m->next) {
        TypeDef *d;
        if (m->t != module || m->f == NULL)
            continue;
        d = findtype(k, m->f, name);
        if (d && d->file == m->f && (d->ispublic || m->f->isdefs))
            return d;
    }
    if (module->k == K_TABLE) {
        /* A field naming a declared type: Foundation.Array. */
        Field *f = sfield(module->u.tab, name);
        if (f && tresolve(k, f->t)->k == K_TYPEOBJ) {
            Class *c = tresolve(k, f->t)->u.cls.c;
            TypeDef *d = findtype(k, c->file, c->name);
            if (d && d->cls == c)
                return d;
        }
    }
    return NULL;
}
