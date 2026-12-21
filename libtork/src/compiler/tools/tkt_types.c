/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The checker's types (docs/toolchain/check.md): building, unions, subtyping,
** generic substitution and printing.
*/
#include <stdio.h>
#include <stdlib.h>

#include "tkt_check.h"

/* ---- Memory and names. ---- */

void *karena(K *k, size_t size)
{
    File *f = k->cur;
    char **ap = f ? &f->ap : &k->ap, **end = f ? &f->aend : &k->aend;
    Chunk **current = f ? &f->arena : &k->globalarena;
    char *p;
    size = (size + 7) & ~(size_t)7;
    if (*ap == NULL || (size_t)(*end - *ap) < size) {
        size_t head = (sizeof(Chunk) + 7) & ~(size_t)7;
        size_t target = f ? (*current ? (*current)->size * 2 : 4096) : 65536;
        size_t csize;
        if (target > 65536) target = 65536;
        csize = size + head > target ? size + head : target;
        Chunk *c = (Chunk *)kalloc(k, csize);
        c->next = k->chunks;
        c->size = csize;
        c->owner = f;
        c->used = head;
        kmarkarena(k, c);
        k->chunks = c;
        *current = c;
        *ap = (char *)c + head;
        *end = (char *)c + csize;
    }
    p = *ap;
    ktouchfile(k, f, *current);
    *ap += size;
    (*current)->used = (size_t)(*ap - (char *)*current);
    memset(p, 0, size);
    return p;
}

void *kglobalarena(K *k, size_t size)
{
    File *saved = k->cur;
    void *p;
    k->cur = NULL;
    p = karena(k, size);
    k->cur = saved;
    return p;
}

Atom *atom(K *k, const char *s, size_t len)
{
    uint32_t h = tkc_hash(s, len), i;
    Atom *a;
    if (k->natoms >= k->amask) {
        uint32_t nmask = k->amask ? k->amask * 2 + 1 : 1023;
        Atom **nt = (Atom **)kcalloc(k, nmask + 1, sizeof *nt);
        if (nt == NULL) {
            k->oom = 1;
            TKC_LONGJMP(*k->jmp, 1);
        }
        for (i = 0; k->atoms && i <= k->amask; i++) {
            Atom *x = k->atoms[i], *nx;
            for (; x; x = nx) {
                nx = x->next;
                x->next = nt[x->hash & nmask];
                nt[x->hash & nmask] = x;
            }
        }
        kfree(k, k->atoms);
        kowner(k, nt, NULL, 0);
        k->atoms = nt;
        k->amask = nmask;
    }
    for (a = k->atoms[h & k->amask]; a; a = a->next)
        if (a->hash == h && a->len == len && memcmp(a->s, s, len) == 0)
            return a;
    a = (Atom *)kglobalarena(k, sizeof(Atom) + len);
    memcpy(a->s, s, len);
    a->s[len] = 0;
    a->hash = h;
    a->len = (uint32_t)len;
    a->next = k->atoms[h & k->amask];
    k->atoms[h & k->amask] = a;
    k->natoms++;
    return a;
}

Atom *natom(K *k, const tkc_Name *n)
{
    return n ? atom(k, n->data, n->len) : NULL;
}

/* ---- Building. ---- */

#define PRIM(name, kind) const Ty name = { kind, 0, { { NULL, 0 } } }
PRIM(TY_ANY_, K_ANY);
PRIM(TY_UNKNOWN_, K_UNKNOWN);
PRIM(TY_NEVER_, K_NEVER);
PRIM(TY_NIL_, K_NIL);
PRIM(TY_BOOL_, K_BOOL);
PRIM(TY_NUMBER_, K_NUMBER);
PRIM(TY_INT_, K_INT);
PRIM(TY_STRING_, K_STRING);
PRIM(TY_VECTOR_, K_VECTOR);
PRIM(TY_BUFFER_, K_BUFFER);
PRIM(TY_THREAD_, K_THREAD);
PRIM(TY_USERDATA_, K_USERDATA);
PRIM(TY_TABLEANY_, K_TABLEANY);
PRIM(TY_FUNCANY_, K_FUNCANY);
const Ty TY_ERR_ = { K_ANY, TF_ERROR, { { NULL, 0 } } };

Ty *tnew(K *k, int kind)
{
    Ty *t = KNEW(k, Ty);
    t->k = (uint8_t)kind;
    return t;
}

Ty *tsingle(K *k, Atom *s, int b)
{
    Ty *t = tnew(k, K_SINGLE);
    t->u.lit.s = s;
    t->u.lit.b = b;
    return t;
}

Ty *ttable(K *k, int open)
{
    Ty *t = tnew(k, K_TABLE);
    t->u.tab = KNEW(k, Shape);
    t->u.tab->owner = k->cur;
    t->u.tab->open = (uint8_t)open;
    return t;
}

Ty *tarray(K *k, Ty *elem)
{
    Ty *t = tmap(k, TY_NUMBER, elem);
    t->u.tab->dictionary = 0;
    return t;
}

Ty *tmap(K *k, Ty *key, Ty *val)
{
    Ty *t = ttable(k, 0);
    t->u.tab->dictionary = 1;
    t->u.tab->key = key;
    t->u.tab->val = val;
    return t;
}

Fn *fnew(K *k, uint32_t npar, uint32_t nret)
{
    Fn *f = KNEW(k, Fn);
    f->par.n = npar;
    f->par.v = (Ty **)karena(k, (npar ? npar : 1) * sizeof(Ty *));
    f->ret.n = nret;
    f->ret.v = (Ty **)karena(k, (nret ? nret : 1) * sizeof(Ty *));
    f->nreq = npar;
    return f;
}

Ty *tfunc(K *k, Fn *fn)
{
    Ty *t = tnew(k, K_FUNC);
    t->u.fn = fn;
    return t;
}

Ty *tinstance(K *k, Class *c, Ty **args, uint32_t nargs)
{
    Ty *t;
    if (args == NULL && c->self)
        return c->self;
    t = tnew(k, K_CLASS);
    t->u.cls.c = c;
    t->u.cls.args = args;
    t->u.cls.nargs = args ? nargs : 0;
    return t;
}

Ty *tmeta(K *k, Ty *of)
{
    Ty *t;
    of = tresolve(k, of);
    if (of->k == K_CLASS)
        return of->u.cls.c->typeobj;
    if (of->k == K_TABLE && (t = (Ty *)pget(&k->ifacemodules, of->u.tab)) != NULL)
        return t;
    /* Keep the metatype constraint even when an unbound generic becomes Any:
       Any.Type still requires a type token, not an ordinary value. */
    t = tnew(k, K_META);
    t->u.meta.of = of;
    return t;
}

Ty *tinterface(K *k, Ty *module)
{
    Ty *e = tresolve(k, module), *v;
    File *saved = k->cur;
    uint32_t i;
    if (e->k != K_TABLE)
        return module;
    if ((v = (Ty *)pget(&k->ifaces, e->u.tab)) != NULL)
        return v;
    /* An importer may be replaced while other importers still use this
       interface. Its allocations therefore belong to the module itself. */
    k->cur = e->u.tab->owner;
    v = ttable(k, 0);
    v->u.tab->name = e->u.tab->name;
    pset(k, &k->ifaces, e->u.tab, v);
    pset(k, &k->ifacemodules, v->u.tab, e);
    for (i = 0; i < e->u.tab->n; i++) {
        const Field *x = &e->u.tab->f[i];
        Ty *t = tresolve(k, x->t);
        Field *fl;
        if (t->k == K_FUNC && !t->u.fn->method) {
            /* Called on a value of the interface, which receives it. */
            const Fn *o = t->u.fn;
            Fn *m = KNEW(k, Fn);
            *m = *o;
            m->method = 1;
            m->par.n = o->par.n + 1;
            m->par.v = (Ty **)karena(k, m->par.n * sizeof(Ty *));
            m->par.v[0] = v;
            if (o->par.n) memcpy(m->par.v + 1, o->par.v, o->par.n * sizeof(Ty *));
            if (o->labels) {
                m->labels = (Atom **)karena(k, m->par.n * sizeof(Atom *));
                m->labels[0] = NULL;
                if (o->par.n) memcpy(m->labels + 1, o->labels, o->par.n * sizeof(Atom *));
            }
            if (o->skip) {
                m->skip = (uint8_t *)karena(k, m->par.n);
                m->skip[0] = 0;
                if (o->par.n) memcpy(m->skip + 1, o->skip, o->par.n);
            }
            m->nreq = o->nreq + 1;
            t = tfunc(k, m);
        } else {
            t = x->t;
        }
        fl = saddfield(k, v->u.tab, x->name, t);
        fl->acc = x->acc;
        fl->file = x->file;
        fl->pos = x->pos;
    }
    k->cur = saved;
    return v;
}

int cpack(const Class *c)
{
    return c->ngen && c->gen[c->ngen - 1]->k == K_GPACK;
}

int tclasssubst(K *k, const Ty *t, Subst *s)
{
    Class *c = t->u.cls.c;
    uint32_t fixed = c->ngen, i;
    if (t->u.cls.args == NULL || c->ngen == 0 || t->u.cls.args == c->gen)
        return 0;
    memset(s, 0, sizeof *s);
    s->n = c->ngen;
    s->from = c->gen;
    s->to = (Ty **)karena(k, c->ngen * sizeof(Ty *));
    s->packs = (TList **)karena(k, c->ngen * sizeof(TList *));
    memset(s->to, 0, c->ngen * sizeof(Ty *));
    memset(s->packs, 0, c->ngen * sizeof(TList *));
    if (cpack(c)) {
        TList *l = KNEW(k, TList);
        fixed--;
        l->n = t->u.cls.nargs > fixed ? t->u.cls.nargs - fixed : 0;
        l->v = l->n ? t->u.cls.args + fixed : NULL;
        l->tail = NULL;
        /* Another pack, last: the rest of the list (Signal<each A>). */
        if (l->n && l->v[l->n - 1]->k == K_GPACK) {
            l->tail = l->v[l->n - 1];
            l->n--;
        }
        s->packs[fixed] = l;
    }
    for (i = 0; i < fixed && i < t->u.cls.nargs; i++)
        s->to[i] = t->u.cls.args[i];
    return 1;
}

int tisany(Ty *t)
{
    return t->k == K_ANY;
}

Ty *tresolve(K *k, Ty *t)
{
    while (t->k == K_LAZY) {
        Ty *r = tdefresolve(k, t->u.lazy.def);
        if (r == t || r->k == K_LAZY)
            return TY_ANY;
        t = r;
    }
    return t;
}

/* ---- Unions. ---- */

static int tsame(Ty *a, Ty *b)
{
    if (a == b)
        return 1;
    if (a->k != b->k)
        return 0;
    switch (a->k) {
    case K_SINGLE:
        return a->u.lit.s == b->u.lit.s && (a->u.lit.s || a->u.lit.b == b->u.lit.b);
    case K_CLASS: case K_TYPEOBJ:
        return a->u.cls.c == b->u.cls.c && a->u.cls.args == b->u.cls.args;
    case K_TABLE: case K_FUNC: case K_UNION: case K_INTER: case K_GENERIC: case K_GPACK: case K_LAZY: case K_META:
        /* Structural types use identity here; subtyping compares their contents.
           Keep this hot union-deduplication predicate small enough to inline. */
        return 0;
    default:
        return 1;
    }
}

typedef struct Set {
    Ty *v[64];
    Ty **p;
    uint32_t n, cap;
} Set;

static void setadd(K *k, Set *s, Ty *t)
{
    uint32_t i;
    for (i = 0; i < s->n; i++)
        if (tsame(s->p[i], t))
            return;
    if (s->n == s->cap) {
        Ty **np = (Ty **)karena(k, s->cap * 2 * sizeof(Ty *));
        if (s->n) memcpy(np, s->p, s->n * sizeof(Ty *));
        s->p = np;
        s->cap *= 2;
    }
    s->p[s->n++] = t;
}

static void flatten(K *k, Set *s, Ty *t, int *any, int *unknown)
{
    uint32_t i;
    /* Preserve recursive alias edges. Resolving a placeholder while its enclosing
       union is being built widens the unfinished definition to Any; expanding a
       completed recursive union here could recurse forever. Consumers resolve it. */
    if (t->k == K_UNION) {
        for (i = 0; i < t->u.set.n; i++)
            flatten(k, s, t->u.set.v[i], any, unknown);
    } else if (t->k == K_ANY) {
        *any = 1;
    } else if (t->k == K_UNKNOWN) {
        *unknown = 1;
    } else if (t->k != K_NEVER) {
        setadd(k, s, t);
    }
}

Ty *tunion(K *k, Ty **v, uint32_t n)
{
    Set s;
    uint32_t i, j, m;
    int any = 0, unknown = 0, hasstr = 0, hasbool = 0, hastrue = 0, hasfalse = 0;
    Ty *t;
    s.p = s.v;
    s.n = 0;
    s.cap = 64;
    for (i = 0; i < n; i++)
        flatten(k, &s, v[i], &any, &unknown);
    if (any)
        return TY_ANY;
    if (unknown)
        return TY_UNKNOWN;
    for (i = 0; i < s.n; i++) {
        Ty *x = s.p[i];
        if (x->k == K_STRING)
            hasstr = 1;
        else if (x->k == K_BOOL)
            hasbool = 1;
        else if (x->k == K_SINGLE && !x->u.lit.s)
            *(x->u.lit.b ? &hastrue : &hasfalse) = 1;
    }
    if (hastrue && hasfalse)
        hasbool = 1;
    /* Literal types under their base type go. */
    for (i = j = 0; i < s.n; i++) {
        Ty *x = s.p[i];
        if (x->k == K_SINGLE && (x->u.lit.s ? hasstr : hasbool))
            continue;
        s.p[j++] = x;
    }
    m = j;
    if (hasbool && !hastrue != !hasfalse) {
        /* nothing: Bool is already there */
    } else if (hastrue && hasfalse) {
        int seen = 0;
        for (i = 0; i < m; i++)
            if (s.p[i]->k == K_BOOL)
                seen = 1;
        if (!seen)
            s.p[m++] = TY_BOOL;
    }
    if (m == 0)
        return TY_NEVER;
    if (m == 1)
        return s.p[0];
    t = tnew(k, K_UNION);
    t->u.set.n = m;
    t->u.set.v = (Ty **)karena(k, m * sizeof(Ty *));
    /* Nil last, so T? prints as such. */
    for (i = j = 0; i < m; i++)
        if (s.p[i]->k != K_NIL)
            t->u.set.v[j++] = s.p[i];
    for (i = 0; i < m; i++)
        if (s.p[i]->k == K_NIL)
            t->u.set.v[j++] = s.p[i];
    return t;
}

Ty *tunion2(K *k, Ty *a, Ty *b)
{
    Ty *v[2];
    if (a == NULL)
        return b;
    if (b == NULL || a == b)
        return a;
    v[0] = a;
    v[1] = b;
    return tunion(k, v, 2);
}

Ty *tinter(K *k, Ty **v, uint32_t n)
{
    Ty *t;
    uint32_t i, m = 0;
    Ty **p = (Ty **)karena(k, (n ? n : 1) * sizeof(Ty *));
    for (i = 0; i < n; i++) {
        Ty *x = v[i]; /* Keep recursive edges, as union construction does. */
        if (x->k == K_ANY || x->k == K_UNKNOWN)
            continue;
        if (x->k == K_NEVER)
            return TY_NEVER;
        p[m++] = x;
    }
    if (m == 0)
        return n ? tresolve(k, v[0]) : TY_UNKNOWN;
    if (m == 1)
        return p[0];
    t = tnew(k, K_INTER);
    t->u.set.n = m;
    t->u.set.v = p;
    return t;
}

Ty *toptional(K *k, Ty *t)
{
    return tunion2(k, t, TY_NIL);
}

/* t without the members f rejects. */
static Ty *tfilter(K *k, Ty *t, int (*keep)(Ty *))
{
    Ty **v;
    uint32_t i, n = 0;
    t = tresolve(k, t);
    if (t->k != K_UNION)
        return keep(t) ? t : TY_NEVER;
    v = (Ty **)karena(k, t->u.set.n * sizeof(Ty *));
    for (i = 0; i < t->u.set.n; i++)
        if (keep(t->u.set.v[i]))
            v[n++] = t->u.set.v[i];
    if (n == t->u.set.n)
        return t;
    return tunion(k, v, n);
}

static int notnil(Ty *t) { return t->k != K_NIL; }
static int notfalsy(Ty *t) { return t->k != K_NIL && !(t->k == K_SINGLE && !t->u.lit.s && !t->u.lit.b); }
static int canfalsy(Ty *t) { return t->k == K_NIL || t->k == K_BOOL || (t->k == K_SINGLE && !t->u.lit.s && !t->u.lit.b) || t->k == K_ANY || t->k == K_UNKNOWN; }

Ty *tnonnil(K *k, Ty *t)
{
    return tfilter(k, t, notnil);
}

Ty *ttruthy(K *k, Ty *t)
{
    return tfilter(k, t, notfalsy);
}

Ty *tfalsy(K *k, Ty *t)
{
    Ty *r = tfilter(k, t, canfalsy);
    uint32_t i;
    if (r->k == K_BOOL)
        return tsingle(k, NULL, 0);
    if (r->k == K_UNION) {
        Ty **v = (Ty **)karena(k, r->u.set.n * sizeof(Ty *));
        for (i = 0; i < r->u.set.n; i++)
            v[i] = r->u.set.v[i]->k == K_BOOL ? tsingle(k, NULL, 0) : r->u.set.v[i];
        return tunion(k, v, r->u.set.n);
    }
    return r;
}

int tmaynil(K *k, Ty *t)
{
    uint32_t i;
    t = tresolve(k, t);
    if (t->k == K_NIL)
        return 1;
    if (t->k == K_UNION)
        for (i = 0; i < t->u.set.n; i++)
            if (t->u.set.v[i]->k == K_NIL)
                return 1;
    return 0;
}

Ty *twiden(K *k, Ty *t)
{
    uint32_t i;
    t = tresolve(k, t);
    switch (t->k) {
    case K_SINGLE:
        return t->u.lit.s ? TY_STRING : TY_BOOL;
    case K_UNION: {
        Ty **v = (Ty **)karena(k, t->u.set.n * sizeof(Ty *));
        int changed = 0;
        for (i = 0; i < t->u.set.n; i++) {
            v[i] = twiden(k, t->u.set.v[i]);
            changed |= v[i] != t->u.set.v[i];
        }
        return changed ? tunion(k, v, t->u.set.n) : t;
    }
    case K_FUNC:
        if (t->u.fn->labels) {
            Fn *f = KNEW(k, Fn);
            *f = *t->u.fn;
            f->labels = NULL;
            f->skip = NULL;
            return tfunc(k, f);
        }
        return t;
    default:
        return t;
    }
}

/* ---- Shapes. ---- */

Field *sfield(Shape *s, Atom *name)
{
    uint32_t i;
    for (i = 0; i < s->n; i++)
        if (s->f[i].name == name)
            return &s->f[i];
    return NULL;
}

Field *saddfield(K *k, Shape *s, Atom *name, Ty *t)
{
    Field *f = sfield(s, name);
    ktouchfile(k, s->owner, s);
    if (s->f) ktouchfile(k, s->owner, s->f);
    if (f)
        return f;
    if (s->n == s->cap) {
        uint32_t cap = s->cap ? s->cap * 2 : 4;
        Field *nf = (Field *)karena(k, cap * sizeof(Field));
        if (s->n)
            if (s->n) memcpy(nf, s->f, s->n * sizeof(Field));
        s->f = nf;
        s->cap = cap;
    }
    f = &s->f[s->n++];
    memset(f, 0, sizeof *f);
    f->name = name;
    f->t = t;
    return f;
}

/* ---- Declared types. ---- */

static int cdescends_(const Class *c, const Class *anc, int depth)
{
    uint32_t i;
    for (; c; c = c->parent) {
        if (c == anc)
            return 1;
        if (depth >= 64)
            return 0;
        depth++;
        for (i = 0; i < c->nproto; i++)
            if (cdescends_(c->protos[i], anc, depth))
                return 1;
    }
    return 0;
}

int cdescends(const Class *c, const Class *anc)
{
    return cdescends_(c, anc, 0);
}

static Mem *cmember_(K *k, Class *c, Atom *name, int statics, int depth)
{
    uint32_t i;
    Class *x;
    int d = depth;
    for (x = c; x; x = x->parent) {
        if (d++ >= 64)
            return NULL;
        cfill(k, x);
        for (i = 0; i < x->nmem; i++) {
            Mem *m = &x->mems[i];
            int isstatic = m->kind == M_STATIC || m->kind == M_CASE;
            if (m->name == name && m->kind != M_INIT && m->kind != M_OP && isstatic == statics)
                return m;
        }
    }
    /* A protocol's requirements, for constrained parameters and protocol
       values. */
    d = depth;
    for (x = c; x; x = x->parent) {
        if (d++ >= 64)
            return NULL;
        for (i = 0; i < x->nproto; i++) {
            Mem *m = cmember_(k, x->protos[i], name, statics, d);
            if (m)
                return m;
        }
    }
    return NULL;
}

Mem *cmember(K *k, Class *c, Atom *name, int statics)
{
    return cmember_(k, c, name, statics, 0);
}

/* ---- Subtyping. ---- */

static int sub(K *k, Ty *a, Ty *b);

static int prim(int kind)
{
    return kind >= K_NIL && kind <= K_USERDATA;
}

static int istable(Ty *t)
{
    return t->k == K_TABLE || t->k == K_CLASS || t->k == K_TABLEANY || t->k == K_TYPEOBJ;
}

/* A case singleton of enum c. */
static int iscase(K *k, Class *c, Ty *a)
{
    uint32_t i;
    cfill(k, c);
    for (i = 0; i < c->nmem; i++) {
        Mem *m = &c->mems[i];
        if (m->kind != M_CASE)
            continue;
        if (m->m && m->m->value) {
            const tkc_Node *v = m->m->value;
            if (a->k == K_SINGLE && a->u.lit.s && v->kind == TKC_ESTRING &&
                natom(k, ((const tkc_EString *)(const void *)v)->s) == a->u.lit.s)
                return 1;
        } else if (a->k == K_SINGLE && a->u.lit.s == m->name && (m->m == NULL || m->m->nassoc == 0)) {
            return 1;
        }
    }
    return 0;
}

/* What values of enum c are at runtime, for comparisons with primitives:
   the raw type, String for plain cases. */
static Ty *enumbase(K *k, Class *c)
{
    uint32_t i;
    int plain = 0, assoc = 0;
    cfill(k, c);
    if (c->raw)
        return c->raw;
    for (i = 0; i < c->nmem; i++)
        if (c->mems[i].kind == M_CASE) {
            if (c->mems[i].m && c->mems[i].m->nassoc)
                assoc = 1;
            else
                plain = 1;
        }
    return plain && !assoc ? TY_STRING : NULL;
}

static int fieldsub(K *k, Ty *at, const Field *fb)
{
    if (fb->acc == ACC_SET)
        return sub(k, fb->t, at);
    return sub(k, at, fb->t);
}

static int shapesub(K *k, Ty *a, Shape *bs)
{
    uint32_t i;
    if (a->k == K_TABLE) {
        Shape *as = a->u.tab;
        for (i = 0; i < bs->n; i++) {
            Field *fa = sfield(as, bs->f[i].name);
            if (fa) {
                if (!fieldsub(k, fa->t, &bs->f[i]))
                    return 0;
            } else if (as->key && sub(k, TY_STRING, as->key)) {
                if (!sub(k, tmaynil(k, bs->f[i].t) ? toptional(k, as->val) : as->val, bs->f[i].t))
                    return 0;
            } else if (!tmaynil(k, bs->f[i].t) && !tisany(tresolve(k, bs->f[i].t))) {
                return 0;
            }
        }
        if (bs->key) {
            if (as->key) {
                if (!sub(k, as->key, bs->key) && !sub(k, bs->key, as->key))
                    return 0;
                if (!sub(k, as->val, bs->val))
                    return 0;
            } else if (!as->open || as->n > 0) {
                /* Named fields read through a string indexer. */
                if (!sub(k, TY_STRING, bs->key))
                    return 0;
                for (i = 0; i < as->n; i++)
                    if (!sub(k, as->f[i].t, bs->val))
                        return 0;
            }
        }
        return 1;
    }
    if (a->k == K_CLASS) {
        Class *c = a->u.cls.c;
        for (i = 0; i < bs->n; i++) {
            Mem *m = cmember(k, c, bs->f[i].name, 0);
            if (m == NULL) {
                if (!tmaynil(k, bs->f[i].t) && !c->hassub)
                    return 0;
            } else if (!fieldsub(k, m->t, &bs->f[i])) {
                return 0;
            }
        }
        return bs->key == NULL || c->hassub;
    }
    return 0;
}

static int fnsub(K *k, Fn *a, Fn *b)
{
    uint32_t i;
    if (a->ngen && !b->ngen) {
        /* Instantiate a against b's parameters. */
        Subst s;
        memset(&s, 0, sizeof s);
        Fn *x = KNEW(k, Fn);
        s.n = a->ngen;
        s.from = a->gen;
        s.to = (Ty **)karena(k, a->ngen * sizeof(Ty *));
        s.packs = (TList **)karena(k, a->ngen * sizeof(TList *));
        tlbind(k, &a->par, &b->par, &s);
        tlbind(k, &a->ret, &b->ret, &s);
        *x = *a;
        x->par = tlsubst(k, &a->par, &s);
        x->ret = tlsubst(k, &a->ret, &s);
        x->ngen = 0;
        a = x;
    }
    /* Parameters, contravariant: what b's callers pass, a must accept. A
       parameter b's callers may leave out by label, a must bind by label
       too (docs/language/functions.md#argument-labels). */
    for (i = 0; i < b->par.n; i++) {
        Ty *pa = i < a->par.n ? a->par.v[i] : a->par.tail;
        if (b->skip && b->skip[i] && a->labels && !(a->skip && i < a->par.n && a->skip[i]))
            return 0;
        if (pa == NULL)
            break; /* a ignores the rest */
        if (pa->k == K_GPACK)
            break;
        if (!sub(k, b->par.v[i], pa))
            return 0;
    }
    if (a->nreq > b->par.n && !b->par.tail) {
        for (i = b->par.n; i < a->nreq && i < a->par.n; i++)
            if (!tmaynil(k, a->par.v[i]) && !tisany(tresolve(k, a->par.v[i])))
                return 0;
    }
    if (b->par.tail && b->par.tail->k != K_GPACK) {
        Ty *pa = a->par.tail ? a->par.tail : (b->par.n < a->par.n ? a->par.v[b->par.n] : NULL);
        if (pa && pa->k != K_GPACK && !sub(k, b->par.tail, pa))
            return 0;
    }
    /* Results, covariant. */
    return tlsub(k, &a->ret, &b->ret);
}

int tlsub(K *k, const TList *a, const TList *b)
{
    uint32_t i;
    for (i = 0; i < b->n; i++) {
        Ty *ta = i < a->n ? a->v[i] : a->tail ? a->tail : TY_NIL;
        if (ta->k == K_GPACK || b->v[i]->k == K_GPACK)
            return 1;
        if (!sub(k, ta, b->v[i]))
            return 0;
    }
    if (b->tail && b->tail->k != K_GPACK) {
        for (i = b->n; i < a->n; i++)
            if (a->v[i]->k != K_GPACK && !sub(k, a->v[i], b->tail))
                return 0;
        if (a->tail && a->tail->k != K_GPACK && !sub(k, a->tail, b->tail))
            return 0;
    }
    return 1;
}

/* cdescends, filling each class first: a definition file's class learns its
   parent and protocols only when filled, which a member read does, so an
   unfilled one would not yet be its ancestors' subtype. */
static int filldescends(K *k, Class *c, const Class *anc, int depth)
{
    uint32_t i;
    for (; c; c = c->parent) {
        if (depth++ > TKC_MAXDEPTH)
            return 0;
        cfill(k, c);
        if (c == anc)
            return 1;
        for (i = 0; i < c->nproto; i++)
            if (filldescends(k, c->protos[i], anc, depth))
                return 1;
    }
    return 0;
}

static int classsub(K *k, Ty *a, Ty *b)
{
    Class *ca = a->u.cls.c, *cb = b->u.cls.c;
    uint32_t i;
    if (ca == cb) {
        if (a->u.cls.args && b->u.cls.args) {
            if (a->u.cls.nargs != b->u.cls.nargs)
                return 0;
            for (i = 0; i < a->u.cls.nargs; i++)
                if (!sub(k, a->u.cls.args[i], b->u.cls.args[i]))
                    return 0;
        }
        return 1;
    }
    if (filldescends(k, ca, cb, 0))
        return 1;
    if (cb->kind == C_PROTOCOL && !cb->native) {
        /* By members. */
        cfill(k, cb);
        for (i = 0; i < cb->nmem; i++) {
            Mem *mb = &cb->mems[i], *ma;
            if (mb->kind == M_OP || mb->kind == M_INIT)
                continue;
            ma = cmember(k, ca, mb->name, mb->kind == M_STATIC);
            if (ma == NULL || !sub(k, ma->t, mb->t))
                return 0;
        }
        return 1;
    }
    return 0;
}

/* Recursive alias edges need a guarded proof. Re-entering the same edge after a
   table/function comparison is coinductive; a cycle through only set operators
   makes no structural progress and must stop at the public inference boundary. */
static TKC_NOINLINE int aliassub(K *k, Ty *a, Ty *b)
{
    uint32_t i, j;
    int r;
    for (i = 0; i < k->nassumed; i++) {
        if (k->assumed[i].a != a || k->assumed[i].b != b) continue;
        for (j = i + 1; j < k->nassumed; j++)
            if (k->assumed[j].a->k != K_LAZY && k->assumed[j].b->k != K_LAZY)
                return 1;
        kabort(k, TKT_OP_TYPES);
    }
    if (k->nassumed >= TKC_MAXDEPTH) kabort(k, TKT_OP_TYPES);
    if (k->nassumed == k->capassumed) {
        uint32_t cap = k->capassumed ? k->capassumed * 2 : 64;
        k->assumed = (Assume *)krealloc(k, k->assumed, cap * sizeof *k->assumed);
        kowner(k, k->assumed, NULL, 0);
        k->capassumed = cap;
    }
    k->assumed[k->nassumed].a = a;
    k->assumed[k->nassumed].b = b;
    k->nassumed++;
    r = sub(k, tresolve(k, a), tresolve(k, b));
    k->nassumed--;
    memset(&k->assumed[k->nassumed], 0, sizeof *k->assumed);
    return r;
}

static int sub(K *k, Ty *a, Ty *b)
{
    kwork(k, KWORK_TYPES, 1);
    uint32_t i;
    int r;
    if (a == b)
        return 1;
    if (a->k == K_LAZY || b->k == K_LAZY)
        return aliassub(k, a, b);
    if (tsame(a, b))
        return 1;
    if (a->k == K_ANY || b->k == K_ANY || b->k == K_UNKNOWN || a->k == K_NEVER)
        return 1;
    if (a->k == K_UNKNOWN)
        return 0;
    if (a->k == K_UNION) {
        for (i = 0; i < a->u.set.n; i++)
            if (!sub(k, a->u.set.v[i], b))
                return 0;
        return 1;
    }
    if (b->k == K_INTER) {
        for (i = 0; i < b->u.set.n; i++)
            if (!sub(k, a, b->u.set.v[i]))
                return 0;
        return 1;
    }
    if (b->k == K_UNION) {
        for (i = 0; i < b->u.set.n; i++)
            if (sub(k, a, b->u.set.v[i]))
                return 1;
        if (a->k == K_SINGLE || a->k == K_BOOL) {
            /* true | false */
            int t = 0, f = 0;
            for (i = 0; i < b->u.set.n; i++)
                if (b->u.set.v[i]->k == K_SINGLE && !b->u.set.v[i]->u.lit.s)
                    *(b->u.set.v[i]->u.lit.b ? &t : &f) = 1;
            if (t && f && (a->k == K_BOOL || !a->u.lit.s))
                return 1;
        }
        return 0;
    }
    if (a->k == K_INTER) {
        for (i = 0; i < a->u.set.n; i++)
            if (sub(k, a->u.set.v[i], b))
                return 1;
        return 0;
    }
    if (a->k == K_GENERIC) {
        if (b->k == K_GENERIC)
            return a->u.gen.id == b->u.gen.id;
        if (a->u.gen.bound && k->recdepth < 64) {
            int r2;
            k->recdepth++;
            r2 = sub(k, a->u.gen.bound, b);
            k->recdepth--;
            return r2;
        }
        return 0;
    }
    if (b->k == K_GENERIC || b->k == K_GPACK || a->k == K_GPACK)
        return 0;

    for (i = 0; i < k->nassumed; i++)
        if (k->assumed[i].a == a && k->assumed[i].b == b)
            return 1;
    if (k->nassumed >= TKC_MAXDEPTH)
        kabort(k, TKT_OP_TYPES);
    if (k->nassumed == k->capassumed) {
        uint32_t cap = k->capassumed ? k->capassumed * 2 : 64;
        k->assumed = (Assume *)krealloc(k, k->assumed, cap * sizeof *k->assumed);
        kowner(k, k->assumed, NULL, 0);
        k->capassumed = cap;
    }
    k->assumed[k->nassumed].a = a;
    k->assumed[k->nassumed].b = b;
    k->nassumed++;
    r = 0;
    switch (b->k) {
    case K_SINGLE:
        r = 0;
        break;
    case K_STRING:
        r = (a->k == K_SINGLE && a->u.lit.s) ||
            (a->k == K_CLASS && a->u.cls.c->kind == C_ENUM && enumbase(k, a->u.cls.c) == TY_STRING);
        break;
    case K_BOOL:
        r = a->k == K_SINGLE && !a->u.lit.s;
        break;
    case K_NUMBER: case K_INT:
        r = a->k == K_CLASS && a->u.cls.c->kind == C_ENUM && enumbase(k, a->u.cls.c) &&
            enumbase(k, a->u.cls.c)->k == b->k;
        break;
    case K_TABLEANY:
        r = istable(a);
        break;
    case K_FUNCANY:
        r = a->k == K_FUNC || a->k == K_TYPEOBJ;
        break;
    case K_TABLE:
        if (a->k == K_TABLEANY)
            r = 1;
        else if (a->k == K_TYPEOBJ)
            r = b->u.tab->n == 0 && !b->u.tab->key;
        else
            r = shapesub(k, a, b->u.tab);
        break;
    case K_FUNC:
        if (a->k == K_FUNCANY)
            r = 1;
        else if (a->k == K_FUNC)
            r = fnsub(k, a->u.fn, b->u.fn);
        else if (a->k == K_TYPEOBJ && a->u.cls.c->ctor)
            r = fnsub(k, a->u.cls.c->ctor, b->u.fn);
        break;
    case K_CLASS:
        if (a->k == K_CLASS)
            r = classsub(k, a, b);
        else if (a->k == K_SINGLE && b->u.cls.c->kind == C_ENUM)
            r = iscase(k, b->u.cls.c, a);
        else if (a->k == K_TABLE && b->u.cls.c->kind == C_PROTOCOL && !b->u.cls.c->native) {
            Class *cb = b->u.cls.c;
            r = 1;
            cfill(k, cb);
            for (i = 0; i < cb->nmem && r; i++) {
                Field *fa;
                if (cb->mems[i].kind != M_PROP && cb->mems[i].kind != M_METHOD)
                    continue;
                fa = sfield(a->u.tab, cb->mems[i].name);
                r = fa ? sub(k, fa->t, cb->mems[i].t) : a->u.tab->open && a->u.tab->n == 0;
            }
        } else if (a->k == K_TABLE && a->u.tab->open && a->u.tab->n == 0 && !a->u.tab->key) {
            r = 1; /* an empty literal filled later, as setmetatable([:], T) does */
        }
        break;
    case K_TYPEOBJ:
        r = a->k == K_TYPEOBJ && filldescends(k, a->u.cls.c, b->u.cls.c, 0);
        break;
    case K_META:
        if (a->k == K_META)
            r = sub(k, a->u.meta.of, b->u.meta.of);
        else if (a->k == K_TYPEOBJ)
            r = sub(k, a->u.cls.c->self, b->u.meta.of);
        else if (a->k == K_TABLE) {
            Ty *iface = (Ty *)pget(&k->ifaces, a->u.tab);
            r = iface && sub(k, iface, b->u.meta.of);
        }
        break;
    default:
        r = prim(b->k) && a->k == b->k;
        break;
    }
    k->nassumed--;
    memset(&k->assumed[k->nassumed], 0, sizeof *k->assumed);
    return r;
}

int tsub(K *k, Ty *a, Ty *b)
{
    uint32_t saved = k->nassumed;
    int r = sub(k, a, b);
    k->nassumed = saved;
    return r;
}

static int toverlap_(K *k, Ty *a, Ty *b, int depth)
{
    uint32_t i;
    if (depth >= 64)
        return 1;
    a = tresolve(k, a);
    b = tresolve(k, b);
    if (a->k == K_ANY || b->k == K_ANY || a->k == K_UNKNOWN || b->k == K_UNKNOWN ||
        a->k == K_GENERIC || b->k == K_GENERIC)
        return 1;
    if (a->k == K_UNION) {
        for (i = 0; i < a->u.set.n; i++)
            if (toverlap_(k, a->u.set.v[i], b, depth + 1))
                return 1;
        return 0;
    }
    if (a->k == K_INTER) {
        for (i = 0; i < a->u.set.n; i++)
            if (!toverlap_(k, a->u.set.v[i], b, depth + 1))
                return 0;
        return 1;
    }
    if (b->k == K_UNION || b->k == K_INTER)
        return toverlap_(k, b, a, depth + 1);
    if (tsub(k, a, b) || tsub(k, b, a))
        return 1;
    if (istable(a) && istable(b))
        return 1;
    if ((a->k == K_FUNC || a->k == K_FUNCANY || a->k == K_TYPEOBJ) && (b->k == K_FUNC || b->k == K_FUNCANY))
        return 1;
    if (a->k == K_TYPEOBJ && b->k == K_TABLE)
        return 1;
    return 0;
}

int toverlap(K *k, Ty *a, Ty *b)
{
    return toverlap_(k, a, b, 0);
}

/* ---- Generics. ---- */

static int sindex(const Subst *s, Ty *t)
{
    uint32_t i;
    for (i = 0; i < s->n; i++)
        if (s->from[i] == t || (s->from[i]->k == t->k && s->from[i]->u.gen.id == t->u.gen.id))
            return (int)i;
    return -1;
}

/* Active substitutions keep only the current path. A backedge refers to an
   unpublished result through a resolved alias, so union normalization cannot
   flatten an unfinished recursive set. No pointer to this C stack escapes. */
typedef struct SubstPath {
    struct SubstPath *previous;
    Ty *source, *result, *edge;
} SubstPath;

static Ty *substitute(K *k, Ty *t, const Subst *s, SubstPath *path, unsigned depth);

/* Allocate a result only when a cycle actually needs its identity. Ordinary
   unchanged shapes keep the existing allocation-free return path. */
static Ty *substitute_edge(K *k, SubstPath *path)
{
    TypeDef *d;
    if (!path->result) {
        if (path->source->k == K_TABLE)
            path->result = ttable(k, path->source->u.tab->open);
        else {
            path->result = tnew(k, path->source->k);
            *path->result = *path->source;
        }
    }
    if (!path->edge) {
        d = KNEW(k, TypeDef);
        d->state = 2;
        d->t = path->result;
        d->file = k->cur;
        d->name = path->source->k == K_TABLE && path->source->u.tab->name
                      ? path->source->u.tab->name : atom(k, "<recursive>", sizeof "<recursive>" - 1);
        path->edge = tnew(k, K_LAZY);
        path->edge->u.lazy.def = d;
    }
    return path->edge;
}

/* Expand packs while retaining the enclosing substitution's recursive path. */
static TList substitute_list(K *k, const TList *l, const Subst *s, SubstPath *path, unsigned depth)
{
    TList r;
    uint32_t i, n = l->n, extra = 0;
    TList *pack = NULL;
    if (l->tail && l->tail->k == K_GPACK) {
        int j = sindex(s, l->tail);
        if (j >= 0 && s->packs[j])
            pack = s->packs[j];
    }
    if (pack)
        extra = pack->n;
    r.n = n + extra;
    r.v = (Ty **)karena(k, (r.n ? r.n : 1) * sizeof(Ty *));
    for (i = 0; i < n; i++)
        r.v[i] = substitute(k, l->v[i], s, path, depth);
    if (pack) {
        for (i = 0; i < extra; i++)
            r.v[n + i] = pack->v[i];
        r.tail = pack->tail;
    } else {
        r.tail = l->tail ? substitute(k, l->tail, s, path, depth) : NULL;
    }
    return r;
}

/* Substitute one graph under the ordinary type-work and recursion guards. */
static Ty *substitute(K *k, Ty *t, const Subst *s, SubstPath *path, unsigned depth)
{
    SubstPath node, *seen;
    kwork(k, KWORK_TYPES, 1);
    uint32_t i;
    int changed = 0, productive = 0;
    if (s == NULL || s->n == 0)
        return t;
    t = tresolve(k, t);
    if (t->k == K_GENERIC || t->k == K_GPACK) {
        int j = sindex(s, t);
        if (j >= 0 && s->to[j])
            return s->to[j];
        if (j >= 0 && t->k == K_GENERIC && !s->partial)
            return t->u.gen.bound ? t->u.gen.bound : TY_ANY; /* not inferred */
        return t;
    }
    if (t->k != K_TABLE && t->k != K_FUNC && t->k != K_UNION && t->k != K_INTER &&
        t->k != K_META && t->k != K_CLASS && t->k != K_TYPEOBJ) return t;
    if ((t->k == K_CLASS || t->k == K_TYPEOBJ) && !t->u.cls.nargs) return t;
    for (seen = path; seen; seen = seen->previous) {
        kwork(k, KWORK_TYPES, 1);
        if (seen->source->k != K_UNION && seen->source->k != K_INTER) productive = 1;
        if (seen->source == t) {
            if (!productive) kabort(k, TKT_OP_TYPES);
            return substitute_edge(k, seen);
        }
    }
    if (depth >= TKC_MAXDEPTH) kabort(k, TKT_OP_TYPES);
    node.previous = path; node.source = t; node.result = node.edge = NULL;
    switch (t->k) {
    case K_UNION: case K_INTER: {
        Ty **v = (Ty **)karena(k, t->u.set.n * sizeof(Ty *));
        Ty *result;
        for (i = 0; i < t->u.set.n; i++) {
            v[i] = substitute(k, t->u.set.v[i], s, &node, depth + 1);
            changed |= v[i] != t->u.set.v[i];
        }
        if (!changed && !node.result)
            return t;
        result = t->k == K_UNION ? tunion(k, v, t->u.set.n) : tinter(k, v, t->u.set.n);
        if (node.result) { *node.result = *result; return node.result; }
        return result;
    }
    case K_TABLE: {
        Shape *a = t->u.tab, *b;
        Ty *r, *field = NULL;
        uint32_t first = 0;
        int prefix = 0;
        Ty *key = a->key ? substitute(k, a->key, s, &node, depth + 1) : NULL;
        Ty *val = a->val ? substitute(k, a->val, s, &node, depth + 1) : NULL;
        changed = key != a->key || val != a->val;
        if (!changed && !node.result) {
            for (; first < a->n; first++) {
                field = substitute(k, a->f[first].t, s, &node, depth + 1);
                if (field != a->f[first].t || node.result) break;
            }
            if (first == a->n && !node.result) return t;
            prefix = 1;
        }
        if (!node.result) node.result = ttable(k, a->open);
        r = node.result;
        b = r->u.tab;
        b->dictionary = a->dictionary;
        b->key = key;
        b->val = val;
        b->name = a->name;
        for (i = 0; i < a->n; i++) {
            Ty *value = prefix && i < first ? a->f[i].t : prefix && i == first ? field
                         : substitute(k, a->f[i].t, s, &node, depth + 1);
            Field *f = saddfield(k, b, a->f[i].name, value);
            f->acc = a->f[i].acc;
            f->file = a->f[i].file;
            f->pos = a->f[i].pos;
        }
        return r;
    }
    case K_FUNC: {
        Fn *f = KNEW(k, Fn);
        const Fn *o = t->u.fn;
        *f = *o;
        node.result = tfunc(k, f);
        f->par = substitute_list(k, &o->par, s, &node, depth + 1);
        f->ret = substitute_list(k, &o->ret, s, &node, depth + 1);
        if (f->par.n > o->par.n) {
            /* A pack expanded into parameters: they are required as the
               ones before them are, and have no labels. */
            if (o->labels) {
                f->labels = (Atom **)karena(k, f->par.n * sizeof(Atom *));
                if (o->par.n) memcpy(f->labels, o->labels, o->par.n * sizeof(Atom *));
                memset(f->labels + o->par.n, 0, (f->par.n - o->par.n) * sizeof(Atom *));
            }
            if (o->skip) {
                f->skip = (uint8_t *)karena(k, f->par.n);
                if (o->par.n) memcpy(f->skip, o->skip, o->par.n);
                memset(f->skip + o->par.n, 0, f->par.n - o->par.n);
            }
            if (o->nreq == o->par.n)
                f->nreq = f->par.n;
        }
        return node.result;
    }
    case K_META: {
        Ty *of = substitute(k, t->u.meta.of, s, &node, depth + 1);
        if (node.result) { node.result->u.meta.of = of; return node.result; }
        return of == t->u.meta.of ? t : tmeta(k, of);
    }
    case K_CLASS: case K_TYPEOBJ:
        if (t->u.cls.args) {
            /* A pack among the arguments, bound to a list, is spliced in. */
            uint32_t n = 0, j;
            Ty **args;
            Ty *r;
            for (i = 0; i < t->u.cls.nargs; i++) {
                int p = t->u.cls.args[i]->k == K_GPACK ? sindex(s, t->u.cls.args[i]) : -1;
                n += p >= 0 && s->packs[p] ? s->packs[p]->n + (s->packs[p]->tail != NULL) : 1;
            }
            args = (Ty **)karena(k, (n ? n : 1) * sizeof(Ty *));
            for (i = 0, n = 0; i < t->u.cls.nargs; i++) {
                Ty *a = t->u.cls.args[i];
                int p = a->k == K_GPACK ? sindex(s, a) : -1;
                if (p >= 0 && s->packs[p]) {
                    for (j = 0; j < s->packs[p]->n; j++)
                        args[n++] = s->packs[p]->v[j];
                    if (s->packs[p]->tail)
                        args[n++] = s->packs[p]->tail;
                    changed = 1;
                } else {
                    args[n] = substitute(k, a, s, &node, depth + 1);
                    changed |= args[n] != a;
                    n++;
                }
            }
            if (!changed && !node.result)
                return t;
            r = node.result ? node.result : tnew(k, t->k);
            r->u.cls.c = t->u.cls.c;
            r->u.cls.args = args;
            r->u.cls.nargs = n;
            return r;
        }
        return t;
    default:
        return t;
    }
}

/* Each public entry owns a fresh path; mutable inference bindings cannot leave
   cached substitutions behind for the next call. */
Ty *tsubst(K *k, Ty *t, const Subst *s)
{
    return substitute(k, t, s, NULL, 0);
}

/* Independent list substitution shares paths only within each nested graph. */
TList tlsubst(K *k, const TList *l, const Subst *s)
{
    return substitute_list(k, l, s, NULL, 0);
}

/* Inference visits each active parameter/argument pair once. This is constraint
   collection, not a successful subtype proof; ordinary relations still check
   the resulting instantiation after inference. */
typedef struct BindPath {
    struct BindPath *previous;
    Ty *param, *arg;
} BindPath;

static void bind(K *k, Ty *param, Ty *arg, Subst *s, BindPath *path);

/* Keep inference paths across callable packs and class arguments. */
static void bind_list(K *k, const TList *param, const TList *arg, Subst *s, BindPath *path)
{
    uint32_t i;
    for (i = 0; i < param->n; i++) {
        Ty *a = i < arg->n ? arg->v[i] : arg->tail;
        if (a == NULL)
            break;
        bind(k, param->v[i], a, s, path);
    }
    if (param->tail && param->tail->k == K_GPACK) {
        int j = sindex(s, param->tail);
        if (j >= 0 && s->packs[j] == NULL) {
            TList *p = KNEW(k, TList);
            uint32_t n = arg->n > param->n ? arg->n - param->n : 0;
            p->n = n;
            p->v = (Ty **)karena(k, (n ? n : 1) * sizeof(Ty *));
            for (i = 0; i < n; i++)
                p->v[i] = twiden(k, arg->v[param->n + i]);
            p->tail = arg->tail;
            s->packs[j] = p;
        }
    } else if (param->tail && arg->tail) {
        bind(k, param->tail, arg->tail, s, path);
    }
}

/* Collect generic constraints without expanding recursive records forever. */
static void bind(K *k, Ty *param, Ty *arg, Subst *s, BindPath *path)
{
    BindPath node, *seen;
    kwork(k, KWORK_TYPES, 1);
    uint32_t i;
    param = tresolve(k, param);
    arg = tresolve(k, arg);
    if (param->k != K_GENERIC && param->k != K_UNION && param->k != K_TABLE &&
        param->k != K_FUNC && param->k != K_META && param->k != K_CLASS) return;
    for (seen = path; seen; seen = seen->previous) {
        kwork(k, KWORK_TYPES, 1);
        if (seen->param == param && seen->arg == arg) return;
    }
    if (k->depth >= TKC_MAXDEPTH) kabort(k, TKT_OP_TYPES);
    node.previous = path; node.param = param; node.arg = arg;
    k->depth++;
    switch (param->k) {
    case K_GENERIC: {
        int j = sindex(s, param);
        if (j >= 0) {
            Ty *w = twiden(k, arg);
            if (s->to[j] == NULL)
                s->to[j] = w;
            else if (!tsub(k, w, s->to[j]))
                s->to[j] = tsub(k, s->to[j], w) ? w : tunion2(k, s->to[j], w);
        }
        break;
    }
    case K_UNION:
        /* T? against X?: bind T to X. */
        if (arg->k == K_UNION || tmaynil(k, param)) {
            Ty *pn = tnonnil(k, param), *an = tnonnil(k, arg);
            if (pn != param && pn->k != K_UNION)
                bind(k, pn, an, s, &node);
        }
        break;
    case K_TABLE:
        if (arg->k == K_TABLE) {
            Shape *ps = param->u.tab, *as = arg->u.tab;
            if (ps->key && as->key) {
                bind(k, ps->key, as->key, s, &node);
                bind(k, ps->val, as->val, s, &node);
            }
            for (i = 0; i < ps->n; i++) {
                Field *f = sfield(as, ps->f[i].name);
                if (f)
                    bind(k, ps->f[i].t, f->t, s, &node);
            }
        }
        break;
    case K_FUNC:
        if (arg->k == K_FUNC) {
            bind_list(k, &param->u.fn->par, &arg->u.fn->par, s, &node);
            bind_list(k, &param->u.fn->ret, &arg->u.fn->ret, s, &node);
        }
        break;
    case K_META:
        /* T.Type, given a name: a class's binds its instance, a module's its
           interface (docs/language/type-annotations.md#metatypes). */
        if (arg->k == K_TYPEOBJ)
            bind(k, param->u.meta.of, arg->u.cls.c->self, s, &node);
        else if (arg->k == K_META)
            bind(k, param->u.meta.of, arg->u.meta.of, s, &node);
        else if (arg->k == K_TABLE && pget(&k->ifaces, arg->u.tab))
            bind(k, param->u.meta.of, (Ty *)pget(&k->ifaces, arg->u.tab), s, &node);
        break;
    case K_CLASS:
        if (arg->k == K_CLASS && arg->u.cls.c == param->u.cls.c && param->u.cls.args && arg->u.cls.args) {
            uint32_t n = param->u.cls.nargs;
            for (i = 0; i < n; i++) {
                Ty *p = param->u.cls.args[i];
                if (i == n - 1 && p->k == K_GPACK) {
                    /* The pack, last, takes the rest of the arguments. */
                    TList pl, al;
                    pl.n = 0;
                    pl.v = NULL;
                    pl.tail = p;
                    al.n = arg->u.cls.nargs > i ? arg->u.cls.nargs - i : 0;
                    al.v = al.n ? arg->u.cls.args + i : NULL;
                    al.tail = NULL;
                    bind_list(k, &pl, &al, s, &node);
                } else if (i < arg->u.cls.nargs) {
                    bind(k, p, arg->u.cls.args[i], s, &node);
                }
            }
        }
        break;
    default:
        break;
    }
    k->depth--;
}

/* Each inference entry starts a fresh path while retaining the caller's bindings. */
void tbind(K *k, Ty *param, Ty *arg, Subst *s)
{
    bind(k, param, arg, s, NULL);
}

/* Bind a callable's argument/result pack in the ordinary inference context. */
void tlbind(K *k, const TList *param, const TList *arg, Subst *s)
{
    bind_list(k, param, arg, s, NULL);
}

/* ---- Printing. ---- */

typedef struct Out {
    char *p;
    size_t n, cap;
    int depth;
} Out;

static void put(Out *o, const char *s)
{
    size_t len = strlen(s);
    if (o->n >= o->cap)
        return; /* cut already */
    if (o->n + len + 1 > o->cap) {
        /* Cut with an ellipsis. */
        size_t room = o->cap - o->n - 1;
        if (room >= 3) {
            memcpy(o->p + o->n, s, room - 3);
            memcpy(o->p + o->n + room - 3, "...", 3);
        }
        o->p[o->cap - 1] = 0;
        o->n = o->cap;
        return;
    }
    memcpy(o->p + o->n, s, len);
    o->n += len;
    o->p[o->n] = 0;
}

static void pty(K *k, Out *o, Ty *t, int paren);

static void plist(K *k, Out *o, const TList *l, int results)
{
    uint32_t i;
    int one = results && l->n == 1 && !l->tail;
    if (one) {
        pty(k, o, l->v[0], 1);
        return;
    }
    put(o, "(");
    for (i = 0; i < l->n; i++) {
        if (i)
            put(o, ", ");
        pty(k, o, l->v[i], 0);
    }
    if (l->tail) {
        if (l->n)
            put(o, ", ");
        if (l->tail->k == K_GPACK) {
            put(o, "each ");
            put(o, l->tail->u.gen.name->s);
        } else {
            pty(k, o, l->tail, 1);
            put(o, "...");
        }
    }
    put(o, ")");
}

/* Whether a call of f may leave out a parameter before a labeled one, so
   f binds by label (docs/language/functions.md#argument-labels). */
int bindsbylabel(const Fn *f)
{
    uint32_t i;
    int skip = 0;
    if (!f->labels || !f->skip || f->par.tail)
        return 0;
    for (i = 0; i < f->par.n; i++) {
        if (skip && f->labels[i])
            return 1;
        skip |= f->skip[i];
    }
    return 0;
}

static void pfn(K *k, Out *o, const Fn *f)
{
    uint32_t i;
    if (f->attrs & FN_PURE)
        put(o, "@pure ");
    else if (f->attrs & FN_NOTHROW)
        put(o, "@nothrow ");
    if (f->attrs & FN_BOUNDED)
        put(o, "@bounded ");
    if (f->effects.n) {
        put(o, "@effect(");
        for (i = 0; i < f->effects.n; i++) {
            if (i) put(o, ", ");
            put(o, f->effects.v[i]->s);
        }
        put(o, ") ");
    }
    if (f->forbids.n) {
        put(o, "@forbid(");
        for (i = 0; i < f->forbids.n; i++) {
            if (i) put(o, ", ");
            put(o, f->forbids.v[i]->s);
        }
        put(o, ") ");
    }
    if (f->ngen) {
        put(o, "<");
        for (i = 0; i < f->ngen; i++) {
            if (i)
                put(o, ", ");
            if (f->gen[i]->k == K_GPACK)
                put(o, "each ");
            put(o, f->gen[i]->u.gen.name->s);
        }
        put(o, ">");
    }
    if (bindsbylabel(f)) {
        /* Its labels and = nil, as a definition file writes them. */
        put(o, "(");
        for (i = 0; i < f->par.n; i++) {
            if (i)
                put(o, ", ");
            if (f->labels[i]) {
                put(o, f->labels[i]->s);
                put(o, ": ");
            }
            pty(k, o, f->par.v[i], 0);
            if (f->skip[i])
                put(o, " = nil");
        }
        put(o, ")");
    } else {
        plist(k, o, &f->par, 0);
    }
    if (f->async) put(o, " async");
    if (f->throws) put(o, " throws");
    put(o, " -> ");
    plist(k, o, &f->ret, 1);
}

static void pty(K *k, Out *o, Ty *t, int paren)
{
    static const char *const names[] = {
        "Any", "Unknown", "Never", "Nil", "Bool", "Double", "Int", "String", "Vector", "Buffer",
        "Thread", "Userdata", "Table", "Function"
    };
    uint32_t i;
    if (o->n >= o->cap)
        return;
    if (o->depth > 6) {
        put(o, "...");
        return;
    }
    o->depth++;
    t = tresolve(k, t);
    switch (t->k) {
    case K_SINGLE:
        if (t->u.lit.s) {
            put(o, "\"");
            put(o, t->u.lit.s->s);
            put(o, "\"");
        } else {
            put(o, t->u.lit.b ? "true" : "false");
        }
        break;
    case K_UNION: {
        uint32_t n = t->u.set.n;
        int opt = t->u.set.v[n - 1]->k == K_NIL;
        if (opt && n == 2) {
            pty(k, o, t->u.set.v[0], 2);
            put(o, "?");
            break;
        }
        if (paren)
            put(o, "(");
        for (i = 0; i < n - (uint32_t)opt; i++) {
            if (i)
                put(o, " | ");
            pty(k, o, t->u.set.v[i], 1);
        }
        if (paren)
            put(o, ")");
        if (opt)
            put(o, "?");
        break;
    }
    case K_INTER:
        if (paren)
            put(o, "(");
        for (i = 0; i < t->u.set.n; i++) {
            if (i)
                put(o, " & ");
            pty(k, o, t->u.set.v[i], 1);
        }
        if (paren)
            put(o, ")");
        break;
    case K_TABLE: {
        Shape *s = t->u.tab;
        if (s->name) {
            put(o, s->name->s);
            break;
        }
        if (s->key && s->n == 0) {
            put(o, "[");
            if (s->key->k != K_NUMBER) {
                pty(k, o, s->key, 0);
                put(o, ": ");
            }
            pty(k, o, s->val, 0);
            put(o, "]");
            break;
        }
        if (s->n == 0) {
            put(o, s->open ? "[:]" : "{}");
            break;
        }
        put(o, "{ ");
        for (i = 0; i < s->n; i++) {
            if (i)
                put(o, ", ");
            if (s->f[i].acc == ACC_LET)
                put(o, "let ");
            else if (s->f[i].acc == ACC_SET)
                put(o, "set ");
            put(o, s->f[i].name->s);
            put(o, ": ");
            pty(k, o, s->f[i].t, 0);
        }
        put(o, " }");
        break;
    }
    case K_FUNC:
        if (paren)
            put(o, "(");
        pfn(k, o, t->u.fn);
        if (paren)
            put(o, ")");
        break;
    case K_CLASS: case K_TYPEOBJ:
        if (t->k == K_TYPEOBJ)
            put(o, "typeof(");
        put(o, t->u.cls.c->name->s);
        if (t->u.cls.args && t->u.cls.nargs) {
            put(o, "<");
            for (i = 0; i < t->u.cls.nargs; i++) {
                if (i)
                    put(o, ", ");
                pty(k, o, t->u.cls.args[i], 0);
            }
            put(o, ">");
        }
        if (t->k == K_TYPEOBJ)
            put(o, ")");
        break;
    case K_GENERIC:
        put(o, t->u.gen.name->s);
        break;
    case K_GPACK:
        put(o, "each ");
        put(o, t->u.gen.name->s);
        break;
    case K_META:
        pty(k, o, t->u.meta.of, 0);
        put(o, ".Type");
        break;
    default:
        put(o, t->k < sizeof names / sizeof names[0] ? names[t->k] : "?");
        break;
    }
    o->depth--;
}

char *tstr(K *k, Ty *t, char *buf, size_t cap)
{
    Out o;
    o.p = buf;
    o.n = 0;
    o.cap = cap;
    o.depth = 0;
    buf[0] = 0;
    pty(k, &o, t, 0);
    return buf;
}

char *tlstr(K *k, const TList *l, char *buf, size_t cap)
{
    Out o;
    o.p = buf;
    o.n = 0;
    o.cap = cap;
    o.depth = 0;
    buf[0] = 0;
    plist(k, &o, l, 1);
    return buf;
}
