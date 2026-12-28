/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** The type checker (docs/toolchain/check.md, docs/toolchain/lsp.md): walks
** each file's resolved AST with the gradual rules, narrowing locals along
** the way, and records names for the language server.
*/
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "tkt_check.h"

#define AS(T, n) ((T *)(void *)(n))
#define CAS(T, n) ((const T *)(const void *)(n))

static int probing(K *k);
static uint32_t tokenof(const tkt_Src *S, uint32_t pos);
static int tokenholds(const tkt_Src *S, uint32_t token, uint32_t pos);

/* Occurrence facts belong to the file analysis, never to shared types. */
void kfact(K *k, const tkc_Node *node, Ty *type, uint32_t pos, int kind, int provenance, int termination)
{
    File *f = k->cur;
    Fact *fact;
    if ((!k->record && kind != FACT_COVERAGE && kind != FACT_UNINIT) || k->quiet || f == NULL)
        return;
    if (f->nfact == f->capfact) {
        uint32_t cap = f->capfact ? f->capfact * 2 : 256;
        Fact *p = (Fact *)krealloc(k, f->facts, cap * sizeof *p);
        if (p == NULL) {
            k->oom = 1;
            return;
        }
        f->facts = p;
        f->capfact = cap;
    }
    fact = &f->facts[f->nfact++];
    fact->node = node;
    fact->type = type;
    fact->pos = pos;
    fact->end = tkt_spanend(&f->S, pos);
    fact->cause = k->causefile ? k->cause : pos;
    fact->causefile = k->causefile ? k->causefile : f;
    fact->kind = (uint8_t)kind;
    fact->provenance = (uint8_t)provenance;
    fact->termination = (uint8_t)termination;
}

/* ---- Errors. ---- */

static void probeerror(K *k, File *f, unsigned code, uint32_t pos, uint32_t end, const char *msg);

/* A binary operator evaluates both operands before reporting a nil one;
   explain's subject is the nil operand, not the last value evaluated. */
static void probeoperand(K *k, const ProbeValue *left, int haveleft, Ty *a)
{
    if (haveleft && tmaynil(k, a)) k->probe->last = *left;
}

static void adderr(K *k, File *f, unsigned code, uint32_t pos, const char *msg)
{
    uint32_t i;
    Err *e;
    if (f == NULL)
        return;
    for (i = f->nerr > 8 ? f->nerr - 8 : 0; i < f->nerr; i++)
        if (f->errs[i].code == code && f->errs[i].pos == pos && strcmp(f->errs[i].msg, msg) == 0)
            return;
    for (i = 0; i < f->nerr; i++)
        if (f->errs[i].code == code && f->errs[i].pos == pos && strcmp(f->errs[i].msg, msg) == 0)
            return;
    if (f->nerr == f->caperr) {
        uint32_t cap = f->caperr ? f->caperr * 2 : 16;
        Err *p = (Err *)krealloc(k, f->errs, cap * sizeof *p);
        if (p == NULL) {
            k->oom = 1;
            return;
        }
        f->errs = p;
        f->caperr = cap;
    }
    e = &f->errs[f->nerr];
    e->msg = (char *)kalloc(k, strlen(msg) + 1);
    if (e->msg == NULL) {
        k->oom = 1;
        return;
    }
    strcpy(e->msg, msg);
    e->pos = pos;
    e->end = tkt_spanend(&f->S, pos);
    e->code = (uint16_t)code;
    e->severity = tkt_diagnosticrule(code)->severity;
    if (e->severity == TKT_ERROR) f->nerrors++;
    e->completeness = f->nserr ? TKT_RECOVERED : TKT_COMPLETE;
    e->related = NULL;
    e->nrelated = 0;
    e->fixtitle = NULL;
    e->edits = NULL;
    e->nedits = 0;
    if (k->probe) probeerror(k, f, code, pos, e->end, e->msg);
    if (k->errorwrite && (code == E1001 || code == E1002)) {
        const SummaryWrite *w = k->errorwrite->write;
        e->related = KNEW(k, tkt_Evidence);
        e->related->chunk = w->file->chunk;
        e->related->generation = w->file->generation;
        e->related->start = w->origin->pos;
        e->related->end = w->origin->end;
        e->related->kind = TKT_RELATED_CHANGED;
        e->nrelated = 1;
    }
    for (i = f->nref; !e->nrelated && i-- > 0;) {
        const Ref *r = &f->refs[i];
        if (r->pos == pos && r->deffile && (r->defpos != pos || r->deffile != f)) {
            e->related = KNEW(k, tkt_Evidence);
            e->related->chunk = r->deffile->chunk;
            e->related->generation = r->deffile->generation;
            e->related->start = r->defpos;
            e->related->end = tkt_spanend(&r->deffile->S, r->defpos);
            e->related->kind = TKT_RELATED_DECLARED;
            e->nrelated = 1;
            break;
        }
    }
    for (i = f->nfact; !e->nrelated && i-- > 0;) {
        const Fact *fact = &f->facts[i];
        if (fact->pos == pos && fact->causefile && (fact->cause != pos || fact->causefile != f)) {
            e->related = KNEW(k, tkt_Evidence);
            e->related->chunk = fact->causefile->chunk;
            e->related->generation = fact->causefile->generation;
            e->related->start = fact->cause;
            e->related->end = tkt_spanend(&fact->causefile->S, fact->cause);
            e->related->kind = TKT_RELATED_CAUSE;
            e->nrelated = 1;
            break;
        }
    }
    f->nerr++;
}

static void verr(K *k, File *f, unsigned code, uint32_t pos, const char *fmt, va_list ap)
{
    char msg[600];
    if (k->quiet) {
        if (tkt_diagnosticrule(code)->severity == TKT_ERROR) k->failed = 1;
        return;
    }
    vsnprintf(msg, sizeof msg, fmt, ap);
    adderr(k, f, code, pos, msg);
}

void kerror(K *k, unsigned code, uint32_t pos, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    verr(k, k->cur, code, pos, fmt, ap);
    va_end(ap);
}

void kerrorin(K *k, unsigned code, File *f, uint32_t pos, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    verr(k, f, code, pos, fmt, ap);
    va_end(ap);
}

/* A type's name for a message; a message names at most two. */
static char *ts_str(K *k, Ty *t)
{
    return tstr(k, t, k->tsbuf[k->tsnext++ & 3], sizeof k->tsbuf[0]);
}
static char *tl_str(K *k, const TList *l)
{
    return tlstr(k, l, k->tsbuf[k->tsnext++ & 3], sizeof k->tsbuf[0]);
}
#define TS(t) ts_str(k, (t))
#define TL(l) tl_str(k, (l))

static void probemismatch(K *k, uint32_t pos, Ty *got, Ty *want);

static void mismatch(K *k, uint32_t pos, Ty *got, Ty *want)
{
    if (k->probe) probemismatch(k, pos, got, want);
    if (tmaynil(k, got) && !tmaynil(k, want) && tsub(k, tnonnil(k, got), want))
        kerror(k, E1001, pos, "'%s' may be nil here, where '%s' is expected", TS(got), TS(want));
    else
        kerror(k, E1002, pos, "'%s' is not '%s'", TS(got), TS(want));
}

static void kerrorrel(K *k, unsigned code, uint32_t pos, File *rfile, uint32_t rpos, int rkind,
                      const char *fmt, ...) TKC_PRINTF(7, 8);
static void kerrorrel(K *k, unsigned code, uint32_t pos, File *rfile, uint32_t rpos, int rkind,
                      const char *fmt, ...)
{
    va_list ap;
    uint32_t before = k->cur ? k->cur->nerr : 0;
    va_start(ap, fmt);
    verr(k, k->cur, code, pos, fmt, ap);
    va_end(ap);
    if (k->cur && k->cur->nerr > before && rfile && (rfile != k->cur || rpos != pos)) {
        Err *e = &k->cur->errs[k->cur->nerr - 1];
        e->related = KNEW(k, tkt_Evidence);
        e->related->chunk = rfile->chunk;
        e->related->generation = rfile->generation;
        e->related->start = rpos;
        e->related->end = tkt_spanend(&rfile->S, rpos);
        e->related->kind = (uint8_t)rkind;
        e->nrelated = 1;
    }
}

static void checkfncompat(K *k, uint32_t pos, Ty *got, Ty *want)
{
    Ty *g = tresolve(k, got), *w = tresolve(k, want);
    if (g->k == K_FUNC && w->k == K_FUNC) {
        const Fn *gf = g->u.fn, *wf = w->u.fn;
        uint32_t i;
        if (gf->async && !wf->async)
            kerror(k, E1161, pos, "'%s' is async, but '%s' is not; declare the expected function type async",
                   TS(got), TS(want));
        else if (gf->throws && !wf->throws)
            kerror(k, E1162, pos, "'%s' throws, but '%s' is not declared throws", TS(got), TS(want));
        if ((wf->attrs & FN_PURE) && !(gf->attrs & FN_PURE))
            kerror(k, E1177, pos, "'%s' is not '@pure', where '%s' is expected", TS(got), TS(want));
        if ((wf->attrs & FN_BOUNDED) && !(gf->attrs & FN_BOUNDED))
            kerror(k, E1178, pos, "'%s' is not '@bounded', where '%s' is expected", TS(got), TS(want));
        for (i = 0; i < wf->forbids.n; i++) {
            Atom *ef = wf->forbids.v[i];
            if (efhas(&gf->effects, ef)) {
                kerror(k, E1179, pos, "'%s' performs '@effect(%s)', which is forbidden by '%s'",
                       TS(got), ef->s, TS(want));
            } else if (gf->declfunc && !((gf->declfunc->flags & TKC_FF_CLOSURE) && efhas(&gf->forbids, ef))) {
                Summary *gs = (Summary *)pget(&k->summaries, gf->declfunc);
                if (gs) {
                    uint32_t hi;
                    for (hi = 0; hi < gs->hosteffects.n; hi++)
                        if (gs->hosteffects.v[hi] == ef) {
                            File *evf = gs->hosteffectfile ? gs->hosteffectfile[hi] : gs->file;
                            uint32_t evp = gs->hosteffectpos ? gs->hosteffectpos[hi] : gf->declfunc->pos;
                            kerrorrel(k, E1179, pos, evf, evp, TKT_RELATED_CAUSE,
                                      "'%s' performs effect '%s', which is forbidden by '%s'",
                                      TS(got), ef->s, TS(want));
                            break;
                        }
                }
            }
        }
    }
}

/* got <: want, else an error at pos. */
static int expect(K *k, uint32_t pos, Ty *got, Ty *want)
{
    if (want == NULL)
        return 1;
    if (tsub(k, got, want)) {
        /* Effects and safety attributes of a function value (docs/toolchain/check.md#effects). */
        checkfncompat(k, pos, got, want);
        return 1;
    }
    mismatch(k, pos, got, want);
    return 0;
}

static int expectwrite(K *k, uint32_t pos, Ty *got, Ty *want, const Mutation *cause)
{
    const Mutation *saved = k->errorwrite;
    int result;
    k->errorwrite = cause;
    result = expect(k, pos, got, want);
    k->errorwrite = saved;
    return result;
}


/* ---- Recording, for the language server. ---- */

static Ref *addref(K *k, uint32_t pos, uint32_t len, Ty *t, File *deffile, uint32_t defpos, int kind)
{
    File *f = k->cur;
    Ref *r;
    if (!k->record || k->quiet || f == NULL)
        return NULL;
    if (f->nref == f->capref) {
        uint32_t cap = f->capref ? f->capref * 2 : 256;
        Ref *p = (Ref *)krealloc(k, f->refs, cap * sizeof *p);
        if (p == NULL)
            return NULL;
        f->refs = p;
        f->capref = cap;
    }
    r = &f->refs[f->nref++];
    r->pos = pos;
    r->end = pos + len;
    r->t = t;
    r->deffile = deffile;
    r->defpos = defpos;
    r->kind = (uint8_t)kind;
    r->flags = 0;
    r->provenance = (uint8_t)(tisany(t) || t->k == K_UNKNOWN ? FACT_UNRESOLVED : FACT_CONTRACT);
    if (kind == RK_LOCAL && deffile == f && pos == defpos &&
        k->lastbindinggeneration == f->generation && k->lastbindingpos == pos)
        r->provenance = k->lastbindingprovenance;
    return r;
}

/* addref for a declaration, with RF_* flags. */
static void adddecl(K *k, uint32_t pos, uint32_t len, Ty *t, uint32_t defpos, int kind, int flags)
{
    Ref *r = addref(k, pos, len, t, k->cur, defpos, kind);
    if (r)
        r->flags = (uint8_t)(RF_DECL | flags);
}

/* The name token at or after pos (a field's pos is its dot). */
static uint32_t namepos(K *k, uint32_t pos, uint32_t *len)
{
    File *f = k->cur;
    uint32_t i = tkt_find(&f->S, pos);
    for (; i < f->S.n && i < tkt_find(&f->S, pos) + 3; i++)
        if (f->S.items[i].t == TKC_NAME || (f->S.items[i].t >= TKC_FIRSTKW && f->S.items[i].t <= TKC_LASTKW &&
                                             f->S.items[i].pos > pos)) {
            *len = f->S.items[i].end - f->S.items[i].pos;
            return f->S.items[i].pos;
        }
    *len = 0;
    return pos;
}

/* The end of the block whose `{` is at or after pos. */
static uint32_t blockend(K *k, uint32_t pos)
{
    File *f = k->cur;
    uint32_t i = tkt_find(&f->S, pos);
    for (; i < f->S.n; i++)
        if (f->S.items[i].t == TKC_LBRACE)
            return f->close && f->close[i] ? f->S.items[f->close[i] - 1].pos : (uint32_t)f->len;
    return (uint32_t)f->len;
}



static void addscope(K *k, const tkc_Local *l)
{
    File *f = k->cur;
    Scope *s;
    if (!k->record || l == NULL || f == NULL)
        return;
    if (f->nscope == f->capscope) {
        uint32_t cap = f->capscope ? f->capscope * 2 : 128;
        Scope *p = (Scope *)krealloc(k, f->scopes, cap * sizeof *p);
        if (p == NULL)
            return;
        f->scopes = p;
        f->capscope = cap;
    }
    s = &f->scopes[f->nscope++];
    s->l = l;
    s->from = l->pos;
    s->to = k->scopeto;
}

/* ---- Locals and narrowing. ---- */

static Var *setvar(K *k, const tkc_Local *l, Ty *t, Ty *decl)
{
    Var *v;
    if (l == NULL)
        return NULL;
    v = (Var *)pget(&k->vars, l);
    if (v == NULL) {
        v = KNEW(k, Var);
        v->dynmeta = 0;
        pset(k, &k->vars, l, v);
    }
    v->t = t;
    v->decl = decl;
    v->defpos = l->pos;
    v->file = k->cur;
    v->corr = NULL;
    v->contained = 0;
    v->fresh = 0;
    v->nestedbind = 0;
    v->provenance = (uint8_t)(decl ? FACT_CONTRACT : tisany(t) || t->k == K_UNKNOWN ? FACT_UNRESOLVED :
                            (l->flags & (TKC_LF_CONST | TKC_LF_TYPE)) ? FACT_PROVEN : FACT_CONTRACT);
    addscope(k, l);
    k->lastbindinggeneration = k->cur ? k->cur->generation : 0;
    k->lastbindingpos = l->pos;
    k->lastbindingprovenance = v->provenance;
    return v;
}

/* Preserve the initializer's trust boundary on an inferred binding. */
static void varorigin(K *k, const tkc_Local *l, const tkc_Node *initializer)
{
    File *f = k->cur;
    Var *v;
    if (!k->record || k->quiet || !l || !initializer || !f) return;
    v = (Var *)pget(&k->vars, l);
    if (!v || v->decl || tisany(v->t) || v->t->k == K_UNKNOWN) return;
    if (k->lastvaluegeneration == f->generation && k->lastvalue == initializer)
        v->provenance = k->lastvalueprovenance;
    else {
        /* Earlier tuple values need no retained expression graph. */
        switch (initializer->kind) {
        case TKC_ENIL: case TKC_ETRUE: case TKC_EFALSE: case TKC_ENUMBER: case TKC_EINTEGER: case TKC_ESTRING:
            v->provenance = FACT_PROVEN;
            break;
        default:
            v->provenance = FACT_CONTRACT;
            break;
        }
    }
    k->lastbindingprovenance = v->provenance;
}

static const void *aliasobject(K *k, Alias *state, const tkc_Local *local)
{
    for (; state; state = state->next) {
        kwork(k, KWORK_AST, 1);
        if (state->local == local) return state->object;
    }
    return local;
}

static void aliasbind(K *k, const tkc_Local *local, const void *object)
{
    Alias *a;
    if (!local) return;
    a = KNEW(k, Alias);
    a->local = local;
    /* A new opaque value is distinct from previous binding identities. This
       records no disjointness claim about unknown runtime objects. */
    a->object = object ? object : a;
    a->next = k->aliases;
    k->aliases = a;
}

static Alias *aliasjoin(K *k, Alias *left, Alias *right, Alias *base)
{
    Alias *saved = k->aliases, *a, *result;
    int side;
    if (left == right) return left;
    k->aliases = base;
    for (side = 0; side < 2; side++) {
        for (a = side ? right : left; a && a != base; a = a->next) {
            Alias *seen;
            const void *x, *y;
            kwork(k, KWORK_AST, 1);
            for (seen = k->aliases; seen && seen != base; seen = seen->next) {
                kwork(k, KWORK_AST, 1);
                if (seen->local == a->local) break;
            }
            if (seen && seen != base) continue;
            x = aliasobject(k, left, a->local);
            y = aliasobject(k, right, a->local);
            aliasbind(k, a->local, x == y ? x : NULL);
        }
    }
    result = k->aliases;
    k->aliases = saved;
    return result;
}

/* Copy a branch's immutable history onto a join without executing it again. */
static void mutationjoin(K *k, Mutation *head, Mutation *base)
{
    for (; head && head != base; head = head->next) {
        Mutation *m = KNEW(k, Mutation);
        kwork(k, KWORK_AST, 1);
        *m = *head;
        m->next = k->mutations;
        k->mutations = m;
    }
}

static Summary *currentsummary(K *k)
{
    return k->fn ? (Summary *)pget(&k->summaries, k->fn->f) : NULL;
}

/* A loop/handler may enter after a write on an earlier iteration/exit. Do not
   carry an entry alias for a binding written in the relevant source body. */
static void aliasforgetwrites(K *k, const tkc_Node *body)
{
    Summary *summary = currentsummary(k);
    Effect *effect;
    uint32_t end;
    if (!summary || !body) return;
    end = blockend(k, body->pos);
    for (effect = summary->first; effect; effect = effect->next) {
        kwork(k, KWORK_AST, 1);
        if (effect->kind == EFFECT_BIND && effect->path && effect->pos >= body->pos && effect->pos < end)
            aliasbind(k, effect->path->root, NULL);
    }
}

static int samekey(const EffectPath *a, const EffectPath *b)
{
    if (a->kind != b->kind || a->key != b->key) return 0;
    return a->kind == KEY_INTEGER ? a->keyvalue.integer == b->keyvalue.integer :
                                   a->keyvalue.number == b->keyvalue.number;
}

/* Replacing an ancestor invalidates descendants, not the other way around. */
static int pathoverlap(K *k, const EffectPath *write, const EffectPath *fact, int objectsame)
{
    if (!write || !fact || (!objectsame && write->root != fact->root) || write->depth > fact->depth) return 0;
    while (fact->depth > write->depth) { kwork(k, KWORK_AST, 1); fact = fact->parent; }
    while (write->depth) {
        kwork(k, KWORK_AST, 1);
        if (write->kind != KEY_WILD && write->kind != KEY_TAIL && !samekey(write, fact)) return 0;
        write = write->parent;
        fact = fact->parent;
    }
    return 1;
}

static int samepath(K *k, const EffectPath *a, const EffectPath *b, int objectsame)
{
    if (!a || !b || (!objectsame && a->root != b->root) || a->depth != b->depth) return 0;
    for (; a->depth; a = a->parent, b = b->parent) {
        kwork(k, KWORK_AST, 1);
        if (!samekey(a, b)) return 0;
    }
    return 1;
}

static void objectpath(K *k, EffectPath **path, const void **object, uint64_t serial, unsigned depth);

static const void *viewobject(K *k, const void *parent, EffectPath *path)
{
    ObjectView *view;
    const EffectPath *part;
    if (!parent || !path || !path->depth) return NULL;
    for (part = path; part->depth; part = part->parent) {
        kwork(k, KWORK_AST, 1);
        if (part->kind == KEY_WILD || part->kind == KEY_TAIL) return NULL;
    }
    for (view = k->objectviews; view; view = view->next) {
        kwork(k, KWORK_AST, 1);
        if (view->parent == parent && samepath(k, view->path, path, 1)) {
            const Mutation *mutation;
            /* Reuse only along this continuing history, and only while the
               stored object has not been replaced. Descendant/disjoint writes
               change its contents, not the identity of the reference read. */
            for (mutation = k->mutations; mutation && mutation != view->history; mutation = mutation->next) {
                EffectPath *base = view->path;
                const void *owner = view->parent;
                kwork(k, KWORK_AST, 1);
                if (!mutation->path->depth) continue;
                objectpath(k, &base, &owner, mutation->serial, 0);
                if (owner == mutation->object && pathoverlap(k, mutation->path, base, 1)) break;
            }
            if (mutation == view->history) return view;
        }
    }
    view = KNEW(k, ObjectView);
    view->parent = parent;
    view->path = path;
    view->history = k->mutations;
    view->serial = k->mutationserial;
    view->next = k->objectviews;
    k->objectviews = view;
    return view;
}

/* Views are immutable references into storage, not a claim that a parent
   field still contains that object. Normalize only while that relation holds. */
static void objectpath(K *k, EffectPath **path, const void **object, uint64_t serial, unsigned depth)
{
    ObjectView *view;
    const Mutation *mutation;
    EffectPath *base;
    const void *parent;
    Summary *summary = currentsummary(k);
    if (!*path || !(*path)->depth || !*object || !summary) return;
    if (depth >= TKC_MAXDEPTH) kabort(k, TKT_OP_WORK);
    for (view = k->objectviews; view; view = view->next) {
        kwork(k, KWORK_AST, 1);
        if (view == *object) break;
    }
    if (!view) return;
    for (mutation = k->mutations; mutation; mutation = mutation->next) {
        kwork(k, KWORK_AST, 1);
        if (mutation->serial <= (view->serial < serial ? view->serial : serial) ||
            mutation->serial > (view->serial > serial ? view->serial : serial) || !mutation->path->depth) continue;
        base = view->path;
        parent = view->parent;
        objectpath(k, &base, &parent, mutation->serial, depth + 1);
        if (parent == mutation->object && pathoverlap(k, mutation->path, base, 1)) return;
    }
    base = view->path;
    parent = view->parent;
    objectpath(k, &base, &parent, serial, depth + 1);
    *path = keffectappend(k, summary, base, *path);
    *object = parent;
}

static int outerfact(K *k, const tkc_Local *l);

/* Whether a write may change the discriminant field below a narrowed path. */
static int tagwrite(K *k, const Mutation *m, const EffectPath *fact, Atom *tag)
{
    const EffectPath *w = m->path;
    const void *object;
    if (!w || w->depth <= fact->depth) return 0;
    while (w->depth > fact->depth + 1) { kwork(k, KWORK_AST, 1); w = w->parent; }
    if (w->kind != KEY_WILD && w->kind != KEY_TAIL && !(w->kind == KEY_STRING && w->key == tag)) return 0;
    object = aliasobject(k, k->aliases, fact->root);
    if (fact->depth == 0 && object && m->object) return m->object == object;
    return w->parent && samepath(k, w->parent, fact, 0);
}

static Ty *npathlookup(K *k, EffectPath *path)
{
    uint32_t i;
    const void *object;
    const Mutation *rebound = NULL;
    if (!path) return NULL;
    object = path->depth ? aliasobject(k, k->aliases, path->root) : NULL;
    for (i = k->nnar; i-- > 0;) {
        Narrow *n = &k->nar[i];
        const Mutation *m;
        EffectPath *readpath = path, *factpath = n->path;
        const void *readobject = object, *factobject = n->object;
        if (n->numop) continue;
        objectpath(k, &readpath, &readobject, k->mutationserial, 0);
        objectpath(k, &factpath, &factobject, k->mutationserial, 0);
        if ((path->depth && readobject != factobject) ||
            !samepath(k, factpath, readpath, path->depth != 0)) {
            /* An alias can retain a fact established through its old parent
               before detachment. Mutations below are checked at their own time. */
            readpath = path; factpath = n->path;
            readobject = object; factobject = n->object;
            objectpath(k, &readpath, &readobject, n->mutation, 0);
            objectpath(k, &factpath, &factobject, n->mutation, 0);
        }
        if ((path->depth && readobject != factobject) ||
            !samepath(k, factpath, readpath, path->depth != 0)) {
            if (samepath(k, n->path, path, 0)) {
                for (m = k->mutations; m; m = m->next) {
                    kwork(k, KWORK_AST, 1);
                    if (!m->path->depth && m->path->root == path->root && m->serial > n->mutation) {
                        rebound = m;
                        break;
                    }
                }
            }
            continue;
        }
        if (!outerfact(k, path->root)) return NULL;
        for (m = k->mutations; m; m = m->next) {
            kwork(k, KWORK_AST, 1);
            if (m->serial > n->mutation && n->tag && tagwrite(k, m, path, n->tag)) {
                k->readmutation = m;
                return NULL;
            }
            if (m->serial > n->mutation) {
                EffectPath *atwrite = path;
                const void *writeobject = object;
                objectpath(k, &atwrite, &writeobject, m->serial, 0);
                if ((path->depth ? m->path->depth && m->object == writeobject : !m->path->depth) &&
                    pathoverlap(k, m->path, atwrite, path->depth != 0)) {
                    k->readmutation = m;
                    return NULL;
                }
            }
        }
        if (n->write) k->readmutation = n->write;
        k->readnarrowed = 1;
        k->readpresence = n->presence;
        k->readprovenance = n->provenance;
        k->readnarrowfile = n->causefile;
        k->readnarrowpos = n->cause;
        return n->t;
    }
    if (rebound) k->readmutation = rebound;
    return NULL;
}

static void npush(K *k, const tkc_Local *l, Atom *field, Ty *t)
{
    Narrow *n;
    if (l == NULL)
        return;
    if (k->nnar == k->capnar) {
        uint32_t cap = k->capnar ? k->capnar * 2 : 64;
        Narrow *p = (Narrow *)krealloc(k, k->nar, cap * sizeof *p);
        kowner(k, p, NULL, 0);
        k->nar = p;
        k->capnar = cap;
    }
    n = &k->nar[k->nnar++];
    n->path = currentsummary(k) ? keffectlocal(k, currentsummary(k), l, field) : NULL;
    n->l = l;
    n->field = field;
    n->object = field ? aliasobject(k, k->aliases, l) : NULL;
    n->t = t;
    n->mutation = k->mutationserial;
    n->write = NULL;
    n->tag = NULL;
    n->presence = 0;
    n->numop = 0;
    n->numrhs = 0;
    n->provenance = k->narrowprov ? k->narrowprov : FACT_PROVEN;
    n->numval = 0;
    n->rhs = NULL;
    n->causefile = k->narrowfile;
    n->cause = k->narrowpos;
    kfact(k, NULL, t, l->pos, FACT_NARROW, n->provenance, 0);
}

/* A narrowing applies in the function that made it, and in closures only
   to bindings never assigned after their declaration. */
static Ty *nlookup(K *k, const tkc_Local *l, Atom *field)
{
    uint32_t i;
    Summary *summary = currentsummary(k);
    if (summary) return npathlookup(k, keffectlocal(k, summary, l, field));
    for (i = k->nnar; i-- > 0;)
        if (!k->nar[i].numop && k->nar[i].l == l && k->nar[i].field == field) return k->nar[i].t;
    return NULL;
}

static Ty *localdecl(K *k, const tkc_Local *l)
{
    Var *v = (Var *)pget(&k->vars, l);
    if (v)
        return v->t;
    if ((l->flags & TKC_LF_FUNC) && l->decl)
        return tfunc(k, sigof(k, k->cur, l->decl, NULL));
    if ((l->flags & TKC_LF_TYPE) && l->type) {
        Class *c = classfor(k, l->type);
        if (c)
            return c->typeobj;
    }
    return TY_ANY;
}

static Ty *localty(K *k, const tkc_Local *l)
{
    Ty *t = nlookup(k, l, NULL);
    return t ? t : localdecl(k, l);
}

static void npathpush(K *k, EffectPath *path, Ty *t)
{
    if (!path) return;
    npush(k, path->root, path->depth == 1 && path->kind == KEY_STRING ? path->key : NULL, t);
    k->nar[k->nnar - 1].path = path;
    k->nar[k->nnar - 1].object = path->depth ? aliasobject(k, k->aliases, path->root) : NULL;
}

static int storedpath(K *k, Ty *root, const EffectPath *path);
static void unknowneffect(K *k, uint32_t pos);
static int livefacts(K *k);
static int dynmeta(K *k, const tkc_Local *l);
static int unresolvedcallee(K *k, const tkc_ECall *c);

/* Only syntactically stable reads can establish reusable narrowing. */
static EffectPath *narrowpath(K *k, const tkc_Node *e)
{
    Summary *summary = currentsummary(k);
    const tkc_Node *part = e;
    EffectPath *p, *q;
    if (!summary) return NULL;
    while (part) {
        kwork(k, KWORK_AST, 1);
        if (part->flags & TKC_NF_OPT) return NULL;
        if (part->kind == TKC_EPAREN) {
            if (part->flags & TKC_NF_CAST) return NULL;
            part = CAS(tkc_EUnary, part)->e;
        } else if (part->kind == TKC_EFIELD) part = CAS(tkc_EField, part)->obj;
        else if (part->kind == TKC_EINDEX) part = CAS(tkc_EIndex, part)->obj;
        else break;
    }
    p = keffectpath(k, summary, e);
    for (q = p; q; q = q->parent)
        if (q->kind == KEY_WILD || q->kind == KEY_TAIL) return NULL;
    if (p && p->depth > 1 && !storedpath(k, localty(k, p->root), p)) return NULL;
    return p;
}

/* A local, or one field of a local: what narrowing applies to. */
static int keyof(const tkc_Node *e, const tkc_Local **l, const tkc_Name **field)
{
    while (e->kind == TKC_EPAREN && !(e->flags & TKC_NF_CAST))
        e = CAS(tkc_EUnary, e)->e;
    if (e->kind == TKC_ENAME && e->res != TKC_RGLOBAL && CAS(tkc_EName, e)->local) {
        *l = CAS(tkc_EName, e)->local;
        *field = NULL;
        return 1;
    }
    if (e->kind == TKC_EFIELD && !(e->flags & TKC_NF_OPT)) {
        const tkc_EField *f = CAS(tkc_EField, e);
        if (f->obj && f->obj->kind == TKC_ENAME && f->obj->res != TKC_RGLOBAL &&
            CAS(tkc_EName, f->obj)->local) {
            *l = CAS(tkc_EName, f->obj)->local;
            *field = f->name;
            return 1;
        }
    }
    return 0;
}

/* Kills the narrowings of a local's fields (and of the local, when all). */
static void unnarrow(K *k, const tkc_Local *l, Atom *field, int all)
{
    uint32_t i;
    for (i = 0; i < k->nnar; i++)
        if (k->nar[i].l == l && (all || k->nar[i].field == field)) {
            /* Shadow it with the declared type. */
            (void)i;
        }
    if (all) {
        for (i = k->nnar; i-- > 0;)
            if (k->nar[i].l == l && k->nar[i].field)
                npush(k, l, k->nar[i].field, NULL);
    }
}

/* ---- Expressions. ---- */

static Ty *ex(K *k, const tkc_Node *e, Ty *want);
static void callwrites(K *k, const tkc_Node *call, Ty **args, const void **objects, uint32_t n);
static TList exl(K *k, const tkc_Node *e, Ty *want);
static TList excall(K *k, const tkc_ECall *c, Ty *want);
static Ty *exfunc(K *k, const tkc_Func *f, Ty *want);
static void narrow(K *k, const tkc_Node *e, int sense);
static void correlated(K *k, const tkc_Local *l);
static int contained(K *k, const tkc_Local *l);
static void presence(K *k, const tkc_Local *l, Atom *key, Ty *t, uint32_t pos);
static Ty *member(K *k, Ty *t, Atom *name, uint32_t pos, int write, Mem **mem, Field **fld);

static TList one(K *k, Ty *t)
{
    TList l;
    l.n = 1;
    l.v = (Ty **)karena(k, sizeof(Ty *));
    l.v[0] = t;
    l.tail = NULL;
    return l;
}

static Ty *first(const TList *l)
{
    return l->n ? l->v[0] : l->tail && l->tail->k != K_GPACK ? l->tail : l->tail ? TY_ANY : TY_NIL;
}

Ty *extype(K *k, const tkc_Node *e)
{
    int quiet = k->quiet;
    Ty *t;
    if (e == NULL)
        return TY_ANY;
    k->quiet = 0;
    t = ex(k, e, NULL);
    k->quiet = quiet;
    return t;
}

static Ty *globalty(K *k, const tkc_EName *n)
{
    Atom *a = natom(k, n->name);
    Field *f;
    if (k->cur->env && (f = sfield(k->cur->env, a)) != NULL) {
        addref(k, n->h.pos, n->name->len, f->t, f->file, f->pos, RK_GLOBAL);
        return f->t;
    }
    if (k->replglobals && (f = sfield(k->replglobals, a)) != NULL)
        return f->t;
    if (k->globals && (f = sfield(k->globals, a)) != NULL) {
        addref(k, n->h.pos, n->name->len, f->t, f->file, f->pos, RK_GLOBAL);
        return f->t;
    }
    addref(k, n->h.pos, n->name->len, TY_ANY, NULL, 0, RK_GLOBAL);
    return TY_ANY;
}

static Ty *exname(K *k, const tkc_EName *n)
{
    const tkc_Local *l = n->local;
    const tkc_Local *binding = l;
    Ty *t, *narrowed;
    if (n->h.res == TKC_RGLOBAL || l == NULL)
        return globalty(k, n);
    narrowed = nlookup(k, l, NULL);
    t = narrowed ? narrowed : localdecl(k, l);
    /* A signature's typeof is checked before body parameters are installed.
       Restrict the annotation lookup to erased references, whose locals belong
       to this file; ordinary imported-effect analysis must not use caller spans. */
    if (t == TY_ANY && !narrowed && n->h.res == TKC_RQUERY &&
        (l->flags & TKC_LF_PARAM) && !pget(&k->vars, l)) {
        Ty *decl = annot(k, k->cur, TKC_ANN_BIND, l->pos);
        if (decl) t = decl;
    }
    if (n->h.flags & TKC_NF_SELECT)
        l = CAS(tkc_ESelectedName, n)->alias;
    {
        Var *v = (Var *)pget(&k->vars, l);
        addref(k, n->h.pos, n->name->len, t, v ? v->file : k->cur, l->pos,
               (l->flags & TKC_LF_IMPORT) ? RK_MODULE : (l->flags & TKC_LF_TYPE) ? RK_TYPE : RK_LOCAL);
        if (k->record && !k->quiet && k->cur) {
            Ref *r = &k->cur->refs[k->cur->nref - 1];
            Var *origin = l == binding ? v : (Var *)pget(&k->vars, binding);
            r->provenance = (uint8_t)(tisany(t) || t->k == K_UNKNOWN ? FACT_UNRESOLVED :
                                     narrowed ? (k->readprovenance ? k->readprovenance : FACT_PROVEN) :
                                     origin ? origin->provenance : FACT_CONTRACT);
        }
    }
    return t;
}

/* The library whose functions are a primitive's methods. */
static Ty *methodlib(K *k, Ty *t)
{
    Atom *lib = t->k == K_STRING || (t->k == K_SINGLE && t->u.lit.s) ? k->a_string
              : t->k == K_VECTOR ? k->a_vector : t->k == K_BUFFER ? k->a_buffer : NULL;
    Field *f;
    if (lib == NULL || k->globals == NULL)
        return NULL;
    f = sfield(k->globals, lib);
    return f ? tresolve(k, f->t) : NULL;
}

/* The table method name, which a method call on a table falls back to
   (docs/language/values.md#table-methods), or NULL. */
static Ty *tablemethod(K *k, Atom *name)
{
    Field *f = k->globals ? sfield(k->globals, k->a_tablemethods) : NULL;
    Ty *lib = f ? tresolve(k, f->t) : NULL;
    if (lib == NULL || lib->k != K_TABLE)
        return NULL;
    f = sfield(lib->u.tab, name);
    return f ? f->t : NULL;
}

/* A static added by assignment (T["name"] = f), which may stand for a
   case when the type is reached through a value. */
static Mem *cstatic(K *k, Class *c, Atom *name)
{
    uint32_t i;
    cfill(k, c);
    for (i = 0; i < c->nmem; i++)
        if (c->mems[i].kind == M_STATIC && c->mems[i].name == name && c->mems[i].m == NULL)
            return &c->mems[i];
    return NULL;
}

/* The type of reading (or, with write, assigning) t.name. Errors when t
   is sealed and has no such member, or may be nil. */
/* A private member used outside the file (module) that declares it
   (docs/language/types.md#private-members): reports E1167. */
static void privatecheck(K *k, Class *c, Mem *m, uint32_t pos)
{
    Class *owner = NULL, *x;
    File *file;
    if (m == NULL || m->m == NULL || !(m->m->flags & TKC_MF_PRIVATE))
        return;
    for (x = c; x && owner == NULL; x = x->parent) {
        uint32_t i;
        for (i = 0; i < x->nmem; i++)
            if (&x->mems[i] == m || x->mems[i].m == m->m)
                owner = x;
    }
    if (owner == NULL)
        owner = c;
    file = m->file ? m->file : owner->file;
    if (file == NULL || file == k->cur)
        return;
    kerror(k, E1167, pos, "'%s' is private to '%s'", m->name->s, owner->name->s);
}

static Ty *member(K *k, Ty *t, Atom *name, uint32_t pos, int write, Mem **mem, Field **fld)
{
    uint32_t i;
    Ty *mt;
    if (mem)
        *mem = NULL;
    if (fld)
        *fld = NULL;
    t = tresolve(k, t);
    switch (t->k) {
    case K_ANY:
        return TY_ANY;
    case K_NEVER:
        return TY_NEVER;
    case K_UNKNOWN:
        kerror(k, E1007, pos, "a value of type 'Unknown' must be narrowed before '.%s'", name->s);
        return TY_ERR;
    case K_NIL:
        kerror(k, E1008, pos, "'.%s' on a value that is nil", name->s);
        return TY_ERR;
    case K_UNION: {
        Ty **v;
        uint32_t n = 0;
        if (k->recdepth >= 64)
            return TY_ANY;
        if (tmaynil(k, t)) {
            kerror(k, E1001, pos, "'%s' may be nil: unwrap it before '.%s' (with ?., if let or !)", TS(t), name->s);
            t = tnonnil(k, t);
            if (t->k != K_UNION)
                return member(k, t, name, pos, write, mem, fld);
        }
        v = (Ty **)karena(k, t->u.set.n * sizeof(Ty *));
        k->recdepth++;
        for (i = 0; i < t->u.set.n; i++)
            v[n++] = member(k, t->u.set.v[i], name, pos, write, NULL, NULL);
        k->recdepth--;
        return tunion(k, v, n);
    }
    case K_INTER:
        if (k->recdepth >= 64)
            return TY_ANY;
        k->recdepth++;
        for (i = 0; i < t->u.set.n; i++) {
            Ty *x = tresolve(k, t->u.set.v[i]);
            int quiet = k->quiet, failed = k->failed;
            Ty *r;
            if (x->k == K_FUNC || x->k == K_FUNCANY)
                continue;
            k->quiet = 1;
            k->failed = 0;
            r = member(k, x, name, pos, write, mem, fld);
            k->quiet = quiet;
            if (!k->failed) {
                k->failed = failed;
                k->recdepth--;
                return r;
            }
            k->failed = failed;
        }
        k->recdepth--;
        kerror(k, E1009, pos, "'%s' has no member '%s'", TS(t), name->s);
        return TY_ERR;
    case K_TABLE: {
        Shape *s = t->u.tab;
        Field *f = sfield(s, name);
        if (f) {
            if (fld)
                *fld = f;
            if (write && f->acc == ACC_LET)
                kerror(k, E1010, pos, "'%s' is a let field of '%s'", name->s, TS(t));
            return f->t;
        }
        if ((mt = tablemethod(k, name)) != NULL)
            return mt;
        if (s->key && tsub(k, TY_STRING, s->key))
            return s->dictionary && !write ? toptional(k, s->val) : s->val;
        if (s->open)
            return TY_ANY;
        kerror(k, E1011, pos, "'%s' has no field '%s'", TS(t), name->s);
        return TY_ERR;
    }
    case K_CLASS: {
        Class *c = t->u.cls.c;
        Mem *m = cmember(k, c, name, 0);
        if (m == NULL)
            m = cmember(k, c, name, 1); /* the type table is the instances' __index */
        if (m) {
            privatecheck(k, c, m, pos);
            mt = m->t;
            if (mem)
                *mem = m;
            {
                Subst s;
                if (tclasssubst(k, t, &s))
                    mt = tsubst(k, mt, &s);
            }
            return mt;
        }
        if (c->hassub || c->openparent || (name->s[0] == '_' && name->s[1] == '_'))
            return TY_ANY;
        if (c->kind == C_PROTOCOL && c->native == 0 && c->nmem == 0)
            return TY_ANY;
        if (c->kind != C_PROTOCOL && (mt = tablemethod(k, name)) != NULL)
            return mt;
        kerror(k, E1009, pos, "'%s' has no member '%s'", c->name->s, name->s);
        return TY_ERR;
    }
    case K_TYPEOBJ: {
        Class *c = t->u.cls.c;
        Mem *m = cmember(k, c, name, 1);
        if (m) {
            privatecheck(k, c, m, pos);
            if (mem)
                *mem = m;
            return m->t;
        }
        if ((name->s[0] == '_' && name->s[1] == '_') || c->openparent)
            return TY_ANY; /* metatable fields, or a parent known at runtime */
        kerror(k, E1012, pos, "type '%s' has no static member '%s'", c->name->s, name->s);
        return TY_ERR;
    }
    case K_STRING: case K_SINGLE: case K_VECTOR: case K_BUFFER: {
        Ty *lib = methodlib(k, t);
        Shape *ext = k->primext[t->k == K_VECTOR ? 1 : t->k == K_BUFFER ? 2 : 0];
        if (ext && !(t->k == K_SINGLE && !t->u.lit.s)) {
            Field *f = sfield(ext, name);
            if (f) {
                if (fld)
                    *fld = f;
                return f->t;
            }
        }
        if (lib) {
            if (lib->k == K_TABLE) {
                Field *f = sfield(lib->u.tab, name);
                if (f)
                    return f->t;
            } else {
                return TY_ANY;
            }
            if (t->k == K_VECTOR) {
                /* x, y, z, and Math's methods (docs/batteries/math.md). */
                if ((name->s[0] == 'x' || name->s[0] == 'y' || name->s[0] == 'z') && name->s[1] == 0)
                    return TY_NUMBER;
                return TY_ANY;
            }
            kerror(k, E1009, pos, "'%s' has no member '%s'", TS(t), name->s);
            return TY_ERR;
        }
        if (t->k == K_VECTOR)
            return TY_ANY;
        if (t->k == K_SINGLE && !t->u.lit.s) {
            kerror(k, E1009, pos, "'%s' has no member '%s'", TS(t), name->s);
            return TY_ERR;
        }
        return TY_ANY;
    }
    case K_GENERIC:
        if (t->u.gen.bound && k->recdepth < 64) {
            Ty *r;
            k->recdepth++;
            r = member(k, t->u.gen.bound, name, pos, write, mem, fld);
            k->recdepth--;
            return r;
        }
        return TY_ANY;
    case K_TABLEANY: case K_USERDATA:
        return TY_ANY;
    case K_FUNC: case K_FUNCANY: case K_NUMBER: case K_INT: case K_BOOL: case K_THREAD:
        kerror(k, E1009, pos, "'%s' has no member '%s'", TS(t), name->s);
        return TY_ERR;
    default:
        return TY_ANY;
    }
}

/* Where a field's name is (postfix nodes are at their expression's
   start). */
static uint32_t fpos(K *k, const tkc_EField *f)
{
    uintptr_t p = (uintptr_t)pget(&k->fieldpos, f);
    return p ? (uint32_t)(p - 1) : f->h.pos;
}

static void recmember(K *k, const tkc_EField *fe, Ty *t, Mem *m, Field *f)
{
    uint32_t len, np;
    if (!k->record)
        return;
    if (fe->h.flags & TKC_NF_SELECT) {
        const tkc_Local *a = CAS(tkc_ESelected, fe)->alias;
        if (a) {
            addref(k, fe->h.pos, fe->name->len, t, k->cur, a->pos, RK_LOCAL);
            return;
        }
    }
    np = namepos(k, fpos(k, fe), &len);
    {
        Ref *r = addref(k, np, len, t, m ? m->file : f ? f->file : NULL, m ? m->pos : f ? f->pos : 0, RK_FIELD);
        if (r && m && m->kind == M_CASE)
            r->flags = RF_CASE;
    }
}

/* An enum case named at pos: `.red`, `red` in its enum, `Color.red` or
   `Mod.Color.red` (docs/toolchain/lsp.md). The resolver folds a case without
   associated values into its value, so the case is the first name of the
   dotted names from pos that is its name, after the type's name when there
   is one; that type name is recorded too. */
static int nametok(const tkt_Src *S, uint32_t i)
{
    return i < S->n && (S->items[i].t == TKC_NAME || (S->items[i].t >= TKC_FIRSTKW && S->items[i].t <= TKC_LASTKW));
}

static int tokis(const File *f, uint32_t i, const Atom *a)
{
    uint32_t len = f->S.items[i].end - f->S.items[i].pos;
    return len == a->len && memcmp(f->src + f->S.items[i].pos, a->s, len) == 0;
}

static void reccase(K *k, uint32_t pos, Class *c, Atom *name)
{
    File *f = k->cur;
    Mem *m;
    uint32_t i, j;
    Ref *r;
    if (!k->record || k->quiet || f == NULL || c == NULL || !f->parsed)
        return;
    m = cmember(k, c, name, 1);
    if (m == NULL || m->kind != M_CASE)
        return;
    i = tkt_find(&f->S, pos);
    if (i < f->S.n && f->S.items[i].t == TKC_DOT)
        i++;
    for (j = i; nametok(&f->S, j); j += 2) {
        if (tokis(f, j, name) && !(j == i && j + 2 < f->S.n && f->S.items[j + 1].t == TKC_DOT &&
                                   nametok(&f->S, j + 2) && tokis(f, j + 2, name)))
            break;
        if (j + 2 >= f->S.n || f->S.items[j + 1].t != TKC_DOT)
            return;
    }
    if (!nametok(&f->S, j))
        return;
    if (j >= i + 2 && c->file && tokis(f, j - 2, c->name))
        addref(k, f->S.items[j - 2].pos, f->S.items[j - 2].end - f->S.items[j - 2].pos, c->self, c->file, c->pos,
               RK_TYPE);
    r = addref(k, f->S.items[j].pos, f->S.items[j].end - f->S.items[j].pos, m->t, m->file, m->pos, RK_FIELD);
    if (r)
        r->flags = RF_CASE;
}

/* Part of an optional chain: the type of the link, not yet optional. */
static Ty *chainty(K *k, const tkc_Node *e);

static Ty *objty(K *k, const tkc_Node *obj)
{
    if (obj->flags & TKC_NF_OPT)
        return chainty(k, obj);
    return ex(k, obj, NULL);
}

/* An expanded import's root has no source token at this use. */
static Ty *fieldobj(K *k, const tkc_EField *f)
{
    if ((f->h.flags & TKC_NF_SELECT) && f->obj->kind == TKC_ENAME && CAS(tkc_EName, f->obj)->local)
        return localty(k, CAS(tkc_EName, f->obj)->local);
    return objty(k, f->obj);
}

/* The type of a name or a path of properties, NULL where it is not plain. */
static Ty *pathtype(K *k, const tkc_Node *e, Mem **m)
{
    *m = NULL;
    while (e->kind == TKC_EPAREN)
        e = CAS(tkc_EUnary, e)->e;
    if (e->kind == TKC_ENAME && CAS(tkc_EName, e)->local)
        return tresolve(k, tnonnil(k, localty(k, CAS(tkc_EName, e)->local)));
    if (e->kind == TKC_EFIELD) {
        Ty *t = pathtype(k, CAS(tkc_EField, e)->obj, m);
        *m = NULL;
        if (t && (t->k == K_CLASS || t->k == K_TYPEOBJ))
            *m = cmember(k, t->u.cls.c, natom(k, CAS(tkc_EField, e)->name), t->k == K_TYPEOBJ);
        return *m ? tresolve(k, tnonnil(k, (*m)->t)) : NULL;
    }
    return NULL;
}

/* obj is about to change: an error if it is a constant struct, or part of
   one (docs/language/types.md#constants-and-mutating). A mutating call may
   reach it through a protocol. */
static void checkconstant(K *k, const tkc_Node *obj, uint32_t pos, int call)
{
    for (;; call = 0) {
        const tkc_Name *name = NULL;
        Mem *m;
        Ty *t = pathtype(k, obj, &m);
        if (t == NULL || t->k != K_CLASS || !(t->u.cls.c->is_value || (call && t->u.cls.c->kind == C_PROTOCOL)))
            return;
        while (obj->kind == TKC_EPAREN)
            obj = CAS(tkc_EUnary, obj)->e;
        if (obj->kind == TKC_ENAME) {
            const tkc_Local *l = CAS(tkc_EName, obj)->local;
            if ((l->flags & (TKC_LF_LET | TKC_LF_PARAM)) && !(l->flags & TKC_LF_SELF))
                name = l->name;
        } else if (m && m->let && !(k->fn && k->fn->init)) {
            name = CAS(tkc_EField, obj)->name;
        }
        if (name) {
            kerror(k, E1183, pos, "cannot change '%s': it is a constant struct (copy it with var)", name->data);
            return;
        }
        if (obj->kind != TKC_EFIELD)
            return;
        obj = CAS(tkc_EField, obj)->obj;
    }
}

static int mutates(const Mem *m)
{
    return m && m->kind == M_METHOD && m->m && m->m->kind == TKC_MFUNC && (m->m->flags & TKC_MF_MUTATING);
}

static Ty *exfield(K *k, const tkc_EField *f, int write)
{
    Ty *ot, *t;
    Mem *m;
    Field *fl;
    Atom *name = natom(k, f->name);
    EffectPath *path = !write ? narrowpath(k, &f->h) : NULL;
    Ty *n = npathlookup(k, path);
    const tkc_Local *l;
    const tkc_Name *field;
    const Mutation *own, *savederror = k->errorwrite;
    if (!path && !write && keyof(&f->h, &l, &field)) n = nlookup(k, l, name);
    if (!write && keyof(&f->h, &l, &field) && field && dynmeta(k, l) && livefacts(k))
        unknowneffect(k, f->h.pos);
    own = k->readmutation;
    ot = fieldobj(k, f);
    if (!write && (!n || tmaynil(k, n))) {
        Ty *types[2] = {ot, TY_STRING};
        const void *objects[2] = {k->lastobject, NULL};
        callwrites(k, &f->h, types, objects, 2);
    }
    if (f->h.flags & TKC_NF_QDOT)
        ot = tnonnil(k, ot);
    k->errorwrite = k->readmutation;
    t = member(k, ot, name, fpos(k, f), write, &m, &fl);
    k->errorwrite = savederror;
    k->readmutation = own;
    if (n) t = n;
    recmember(k, f, t, m, fl);
    return t;
}

/* Element type of indexing t with key. */
static Ty *exindex(K *k, const tkc_EIndex *x, int write)
{
    EffectPath *path = !write ? narrowpath(k, &x->h) : NULL;
    Ty *n = npathlookup(k, path);
    const Mutation *own = k->readmutation, *savederror = k->errorwrite, *receiver;
    Ty *ot = objty(k, x->obj), *kt, *r;
    const void *object = k->lastobject;
    receiver = k->readmutation;
    if (x->h.flags & TKC_NF_QDOT)
        ot = tnonnil(k, ot);
    kt = ex(k, x->key, NULL);
    if (!write && (!n || tmaynil(k, n))) {
        Ty *types[2] = {ot, kt};
        const void *objects[2] = {object, k->lastobject};
        callwrites(k, &x->h, types, objects, 2);
    }
    k->errorwrite = receiver;
    ot = tresolve(k, ot);
    if (tmaynil(k, ot)) {
        kerror(k, E1001, x->h.pos, "'%s' may be nil: unwrap it before indexing", TS(ot));
        ot = tnonnil(k, ot);
    }
    k->errorwrite = savederror;
    k->readmutation = own;
    if (n) return n;
    switch (ot->k) {
    case K_TABLE: {
        Shape *s = ot->u.tab;
        Ty *ktr = tresolve(k, kt);
        if (ktr->k == K_SINGLE && ktr->u.lit.s && sfield(s, ktr->u.lit.s))
            return member(k, ot, ktr->u.lit.s, x->key->pos, write, NULL, NULL); /* as t.name */
        if (s->key) {
            if (!tsub(k, kt, s->key) && !tsub(k, s->key, kt) && !tisany(kt))
                mismatch(k, x->key->pos, kt, s->key);
            r = s->dictionary && !write ? toptional(k, s->val) : s->val;
            if (k->probe && s->dictionary && !write && probing(k)) pset(k, &k->probe->dictreads, x, (void *)x);
            return r;
        }
        return TY_ANY;
    }
    case K_CLASS: case K_TYPEOBJ: {
        Ty *ktr = tresolve(k, kt);
        Class *cl = ot->u.cls.c;
        cfill(k, cl);
        if (ktr->k == K_SINGLE && ktr->u.lit.s &&
            (cmember(k, cl, ktr->u.lit.s, 0) || cmember(k, cl, ktr->u.lit.s, 1)))
            return member(k, ot, ktr->u.lit.s, x->key->pos, write, NULL, NULL); /* as t.name */
        return TY_ANY;
    }
    case K_NUMBER: case K_INT: case K_BOOL: case K_FUNC:
        kerror(k, E1013, x->h.pos, "a value of type '%s' cannot be indexed", TS(ot));
        return TY_ERR;
    case K_SINGLE:
        if (!ot->u.lit.s) {
            kerror(k, E1013, x->h.pos, "a value of type '%s' cannot be indexed", TS(ot));
            return TY_ERR;
        }
        return TY_ANY;
    default:
        return TY_ANY;
    }
}

static Ty *chainty(K *k, const tkc_Node *e)
{
    switch (e->kind) {
    case TKC_EFIELD:
        return exfield(k, CAS(tkc_EField, e), 0);
    case TKC_EINDEX:
        return exindex(k, CAS(tkc_EIndex, e), 0);
    case TKC_ECALL: {
        TList l = excall(k, CAS(tkc_ECall, e), NULL);
        return first(&l);
    }
    default:
        return ex(k, e, NULL);
    }
}

/* ---- Operators. ---- */

/* The operator function of t for a and b: the first declared one whose
   parameters take them, else the first. */
Mem *kopmember(K *k, Ty *t, const char *field, Ty *a, Ty *b)
{
    Mem *firstm = NULL;
    uint32_t i;
    Class *c;
    Atom *name;
    t = tresolve(k, t);
    if (t->k != K_CLASS)
        return NULL;
    name = atom(k, field, strlen(field));
    for (c = t->u.cls.c; c; c = c->parent) {
        cfill(k, c);
        for (i = 0; i < c->nmem; i++) {
            Ty *f;
            if (c->mems[i].kind != M_OP || c->mems[i].name != name)
                continue;
            f = tresolve(k, c->mems[i].t);
            if (firstm == NULL)
                firstm = &c->mems[i];
            if (f->k == K_FUNC && f->u.fn->par.n >= 2 && tsub(k, a, f->u.fn->par.v[0]) &&
                tsub(k, b, f->u.fn->par.v[1]))
                return &c->mems[i];
        }
    }
    return firstm;
}

static Ty *opfor(K *k, Ty *t, const char *field, Ty *a, Ty *b)
{
    Mem *member = kopmember(k, t, field, a, b);
    return member ? tresolve(k, member->t) : NULL;
}

Mem *kmetamember(K *k, Ty *t, const char *field)
{
    Mem *m;
    t = tresolve(k, t);
    if (t->k != K_CLASS)
        return NULL;
    {
        uint32_t i;
        Class *c;
        Atom *a = atom(k, field, strlen(field));
        for (c = t->u.cls.c; c; c = c->parent) {
            cfill(k, c);
            for (i = 0; i < c->nmem; i++)
                if (c->mems[i].kind == M_OP && c->mems[i].name == a)
                    return &c->mems[i];
        }
        m = cmember(k, t->u.cls.c, a, 1);
        if (m)
            return m;
        if (strcmp(field, "__tostring") == 0)
            return NULL;
    }
    return NULL;
}

static Ty *opfn(K *k, Ty *type, const char *field)
{
    Mem *member = kmetamember(k, type, field);
    return member ? member->t : NULL;
}

static int numeric(Ty *t)
{
    return t->k == K_NUMBER || t->k == K_INT;
}

/* Whether a value of t may be an operand of arithmetic. */
static int arithok(K *k, Ty *t)
{
    uint32_t i;
    t = tresolve(k, t);
    switch (t->k) {
    case K_ANY: case K_NUMBER: case K_INT: case K_VECTOR: case K_USERDATA: case K_GENERIC: case K_NEVER:
    case K_TABLEANY:
        return 1;
    case K_UNION:
        if (k->recdepth >= 64)
            return 1;
        k->recdepth++;
        for (i = 0; i < t->u.set.n; i++)
            if (!arithok(k, t->u.set.v[i])) {
                k->recdepth--;
                return 0;
            }
        k->recdepth--;
        return 1;
    case K_CLASS:
        return t->u.cls.c->kind != C_ENUM || (t->u.cls.c->raw && numeric(t->u.cls.c->raw)) || 1;
    case K_TABLE:
        return t->u.tab->open;
    case K_INTER:
        return 1;
    default:
        return 0;
    }
}

static const char *const arithmeta[] = {
    NULL, "__add", "__sub", "__mul", "__div", "__idiv", "__mod", "__pow", "__concat"
};
static const char *const opname[] = {
    "", "+", "-", "*", "/", "~/", "%", "^", "..", "==", "!=", "<", "<=", ">", ">=", "&&", "||", "??"
};

static Ty *arith(K *k, int op, Ty *a, Ty *b, uint32_t pos)
{
    Ty *f;
    a = tresolve(k, a);
    b = tresolve(k, b);
    if (tisany(a) || tisany(b))
        return TY_ANY;
    if ((f = opfor(k, a, arithmeta[op], a, b)) != NULL || (f = opfor(k, b, arithmeta[op], a, b)) != NULL) {
        f = tresolve(k, f);
        if (f->k == K_FUNC)
            return first(&f->u.fn->ret);
        return TY_ANY;
    }
    if (tmaynil(k, a) || tmaynil(k, b)) {
        kerror(k, E1001, pos, "'%s' may be nil: unwrap it before '%s'", TS(tmaynil(k, a) ? a : b), opname[op]);
        return TY_ERR;
    }
    if (!arithok(k, a) || !arithok(k, b)) {
        kerror(k, E1014, pos, "'%s' cannot be applied to '%s' and '%s'", opname[op], TS(a), TS(b));
        return TY_ERR;
    }
    /* Integers combine only with integers, and have no ^
       (docs/language/values.md). */
    if ((a->k == K_INT) != (b->k == K_INT) && a->k != K_GENERIC && b->k != K_GENERIC) {
        kerror(k, E1014, pos, "'%s' cannot be applied to '%s' and '%s': convert with Double(x) or Int(x)",
               opname[op], TS(a), TS(b));
        return TY_ERR;
    }
    if (a->k == K_INT && op == TKC_BPOW) {
        kerror(k, E1014, pos, "'^' cannot be applied to '%s' and '%s'", TS(a), TS(b));
        return TY_ERR;
    }
    if (a->k == K_VECTOR || b->k == K_VECTOR)
        return TY_VECTOR;
    if (a->k == K_INT)
        return TY_INT;
    if (numeric(a) && numeric(b))
        return TY_NUMBER;
    if ((a->k == K_CLASS || a->k == K_USERDATA) && b->k != K_CLASS)
        return TY_ANY;
    return numeric(a) ? b : a->k == K_UNION ? TY_NUMBER : a;
}

static int concatok(K *k, Ty *t)
{
    uint32_t i;
    t = tresolve(k, t);
    switch (t->k) {
    case K_ANY: case K_NUMBER: case K_STRING: case K_NEVER: case K_GENERIC: case K_USERDATA:
    case K_TABLEANY:
        return 1;
    case K_SINGLE:
        return t->u.lit.s != NULL;
    case K_UNION:
        if (k->recdepth >= 64)
            return 1;
        k->recdepth++;
        for (i = 0; i < t->u.set.n; i++)
            if (!concatok(k, t->u.set.v[i])) {
                k->recdepth--;
                return 0;
            }
        k->recdepth--;
        return 1;
    case K_CLASS:
        return 1;
    case K_TABLE:
        return t->u.tab->open;
    default:
        return 0;
    }
}

static int comparable(K *k, Ty *a, Ty *b)
{
    a = tnonnil(k, tresolve(k, a));
    b = tnonnil(k, tresolve(k, b));
    if (tisany(a) || tisany(b) || a->k == K_GENERIC || b->k == K_GENERIC)
        return 1;
    /* Integers order only against integers (docs/language/values.md). */
    if (a->k == K_INT || b->k == K_INT)
        return a->k == b->k;
    if (a->k == K_NUMBER && b->k == K_NUMBER)
        return 1;
    if (concatok(k, a) && concatok(k, b) && !numeric(a) && !numeric(b))
        return 1;
    if (a->k == K_CLASS || b->k == K_CLASS || a->k == K_TABLE || b->k == K_TABLE || a->k == K_USERDATA ||
        b->k == K_USERDATA || a->k == K_VECTOR)
        return 1;
    if (a->k == K_UNION || b->k == K_UNION)
        return 1;
    return 0;
}

static Ty *exbinary(K *k, const tkc_EBinary *x, Ty *want)
{
    Ty *a, *b;
    uint32_t mark;
    switch (x->h.op) {
    case TKC_BAND:
        a = ex(k, x->l, NULL);
        mark = k->nnar;
        narrow(k, x->l, 1);
        b = ex(k, x->r, want);
        k->nnar = mark;
        return tunion2(k, tfalsy(k, a), b);
    case TKC_BOR:
        a = ex(k, x->l, want);
        mark = k->nnar;
        narrow(k, x->l, 0);
        b = ex(k, x->r, want);
        k->nnar = mark;
        return tunion2(k, ttruthy(k, a), b);
    case TKC_BCOALESCE:
        a = ex(k, x->l, want ? toptional(k, want) : NULL);
        b = ex(k, x->r, want);
        if (tisany(tresolve(k, a)))
            return TY_ANY;
        return tunion2(k, tnonnil(k, a), b);
    case TKC_BEQ: case TKC_BNE: {
        Ty *types[2];
        const void *objects[2];
        a = ex(k, x->l, NULL);
        objects[0] = k->lastobject;
        b = ex(k, x->r, NULL);
        objects[1] = k->lastobject;
        types[0] = a; types[1] = b;
        if (!objects[0] || objects[0] != objects[1]) callwrites(k, &x->h, types, objects, 2);
        return TY_BOOL;
    }
    case TKC_BLT: case TKC_BLE: case TKC_BGT: case TKC_BGE: {
        Ty *types[2];
        const void *objects[2];
        ProbeValue left;
        int haveleft;
        a = ex(k, x->l, NULL);
        objects[0] = k->lastobject;
        if ((haveleft = probing(k)) != 0) left = k->probe->last;
        b = ex(k, x->r, NULL);
        objects[1] = k->lastobject;
        types[0] = a; types[1] = b;
        callwrites(k, &x->h, types, objects, 2);
        if (haveleft) probeoperand(k, &left, haveleft, a);
        if (tmaynil(k, a) || tmaynil(k, b))
            kerror(k, E1001, x->h.pos, "'%s' may be nil: unwrap it before '%s'", TS(tmaynil(k, a) ? a : b),
                   opname[x->h.op]);
        else if (!comparable(k, a, b))
            kerror(k, E1015, x->h.pos, "'%s' cannot compare '%s' and '%s'", opname[x->h.op], TS(a), TS(b));
        return TY_BOOL;
    }
    case TKC_BCONCAT: {
        Ty *types[2];
        const void *objects[2];
        ProbeValue left;
        int haveleft;
        a = ex(k, x->l, NULL);
        objects[0] = k->lastobject;
        if ((haveleft = probing(k)) != 0) left = k->probe->last;
        b = ex(k, x->r, NULL);
        objects[1] = k->lastobject;
        types[0] = a; types[1] = b;
        callwrites(k, &x->h, types, objects, 2);
        if (opfn(k, a, "__concat") || opfn(k, b, "__concat"))
            return TY_ANY;
        if (haveleft) probeoperand(k, &left, haveleft, a);
        if (tmaynil(k, a) || tmaynil(k, b))
            kerror(k, E1001, x->h.pos, "'%s' may be nil: unwrap it before '..'", TS(tmaynil(k, a) ? a : b));
        else if (!concatok(k, a) || !concatok(k, b))
            kerror(k, E1016, x->h.pos, "'..' cannot be applied to '%s' and '%s'", TS(a), TS(b));
        return TY_STRING;
    }
    default: {
        Ty *types[2];
        const void *objects[2];
        ProbeValue left;
        int haveleft;
        a = ex(k, x->l, NULL);
        objects[0] = k->lastobject;
        if ((haveleft = probing(k)) != 0) left = k->probe->last;
        b = ex(k, x->r, NULL);
        objects[1] = k->lastobject;
        types[0] = a; types[1] = b;
        callwrites(k, &x->h, types, objects, 2);
        if (haveleft) probeoperand(k, &left, haveleft, a);
        return arith(k, x->h.op, a, b, x->h.pos);
    }
    }
}

static Ty *exunary(K *k, const tkc_EUnary *u, Ty *want)
{
    Ty *t;
    switch (u->h.op) {
    case TKC_UNOT:
        ex(k, u->e, NULL);
        return TY_BOOL;
    case TKC_UNEG:
        t = tresolve(k, ex(k, u->e, NULL));
        {
            const void *object = k->lastobject;
            callwrites(k, &u->h, &t, &object, 1);
        }
        {
            Ty *f = opfn(k, t, "__unm");
            if (f) {
                f = tresolve(k, f);
                return f->k == K_FUNC ? first(&f->u.fn->ret) : TY_ANY;
            }
        }
        if (tmaynil(k, t)) {
            kerror(k, E1001, u->h.pos, "'%s' may be nil: unwrap it before '-'", TS(t));
            return TY_ERR;
        }
        if (!arithok(k, t)) {
            kerror(k, E1017, u->h.pos, "'-' cannot be applied to '%s'", TS(t));
            return TY_ERR;
        }
        return t->k == K_INT || t->k == K_VECTOR ? t : tisany(t) ? TY_ANY : TY_NUMBER;
    case TKC_ULEN:
        t = tresolve(k, ex(k, u->e, NULL));
        {
            const void *object = k->lastobject;
            callwrites(k, &u->h, &t, &object, 1);
        }
        if (tmaynil(k, t)) {
            kerror(k, E1001, u->h.pos, "'%s' may be nil: unwrap it before '#'", TS(t));
        } else if (t->k == K_NUMBER || t->k == K_INT || t->k == K_BOOL || t->k == K_FUNC ||
                   (t->k == K_SINGLE && !t->u.lit.s)) {
            kerror(k, E1018, u->h.pos, "'#' cannot be applied to '%s'", TS(t));
        } else if (t->k == K_CLASS && opfn(k, t, "__len")) {
            Ty *f = tresolve(k, opfn(k, t, "__len"));
            return f->k == K_FUNC ? first(&f->u.fn->ret) : TY_NUMBER;
        }
        return TY_NUMBER;
    case TKC_UTRY:
        k->trydepth++;
        t = ex(k, u->e, want);
        k->trydepth--;
        return t;
    case TKC_UTRYQ:
        k->trydepth++;
        if (k->fn) k->fn->handled++;
        t = ex(k, u->e, want);
        if (k->fn) k->fn->handled--;
        k->trydepth--;
        return toptional(k, t);
    case TKC_UAWAIT:
        return ex(k, u->e, want);
    case TKC_UFORCE:
        t = ex(k, u->e, want ? toptional(k, want) : NULL);
        return tnonnil(k, t);
    default:
        return ex(k, u->e, NULL);
    }
}

/* ---- Table literals. ---- */

/* The intersections being searched, to stop at an alias cycle. */
typedef struct WantPath {
    const Ty *t;
    const struct WantPath *previous;
} WantPath;

/* The expected type of field name in want, or NULL. Through an intersection,
   the first component that declares it (docs/toolchain/check.md); an alias
   cycle declares nothing here and is reported where the value is checked. */
static Ty *wantmember(K *k, Ty *want, Atom *name, const WantPath *path, int any)
{
    int quiet = k->quiet, failed = k->failed, missing;
    const WantPath *seen;
    WantPath node;
    uint32_t i, depth = 0;
    Ty *t;
    want = tnonnil(k, tresolve(k, want));
    if (want->k == K_INTER) {
        for (seen = path; seen; seen = seen->previous, depth++)
            if (seen->t == want || depth >= TKC_MAXDEPTH)
                return NULL;
        node.t = want;
        node.previous = path;
        for (i = 0; i < want->u.set.n; i++) {
            kwork(k, KWORK_TYPES, 1);
            if ((t = wantmember(k, want->u.set.v[i], name, &node, 0)) != NULL)
                return t;
        }
        return NULL;
    }
    if (want->k != K_TABLE && want->k != K_CLASS)
        return NULL;
    k->quiet = 1;
    k->failed = 0;
    missing = 0;
    if (!any) { /* a read finds it; a let field fails only the write */
        member(k, want, name, 0, 0, NULL, NULL);
        missing = k->failed;
    }
    t = missing ? NULL : member(k, want, name, 0, 1, NULL, NULL);
    k->quiet = quiet;
    k->failed = failed;
    return t;
}

static Ty *wantfield(K *k, Ty *want, Atom *name)
{
    return want ? wantmember(k, want, name, NULL, 1) : NULL;
}

static Ty *wantelem(K *k, Ty *want)
{
    if (want == NULL)
        return NULL;
    want = tnonnil(k, tresolve(k, want));
    if (want->k == K_TABLE && want->u.tab->key)
        return want->u.tab->val;
    return NULL;
}

static Ty *exarray(K *k, const tkc_EList *l, Ty *want)
{
    Ty *we = wantelem(k, want), *elem = NULL;
    uint32_t i;
    if (l->n == 0)
        return ttable(k, 1);
    for (i = 0; i < l->n; i++) {
        Ty *t;
        if (i + 1 == l->n && (l->items[i]->kind == TKC_ECALL || l->items[i]->kind == TKC_EVARARG)) {
            TList r = exl(k, l->items[i], we);
            uint32_t j;
            for (j = 0; j < r.n; j++)
                elem = tunion2(k, elem, twiden(k, r.v[j]));
            if (r.tail)
                elem = tunion2(k, elem, r.tail->k == K_GPACK ? TY_ANY : twiden(k, r.tail));
            continue;
        }
        t = ex(k, l->items[i], we);
        if (we)
            expect(k, l->items[i]->pos, t, we);
        if (l->items[i]->kind == TKC_ENIL)
            continue; /* a hole */
        elem = tunion2(k, elem, we ? we : twiden(k, t));
    }
    {
        /* Open, as every table literal (docs/toolchain/check.md). */
        Ty *r = tarray(k, elem ? elem : TY_ANY);
        r->u.tab->open = 1;
        return r;
    }
}

static Ty *extable(K *k, const tkc_ETable *t, Ty *want)
{
    Ty *r = ttable(k, 1), *key = NULL, *val = NULL;
    uint32_t i;
    for (i = 0; i < t->n; i++) {
        const tkc_Node *kn = t->keys[i];
        if (kn->kind == TKC_ESTRING && !(kn->flags & TKC_NF_CASEVAL)) {
            Atom *name = natom(k, CAS(tkc_EString, kn)->s);
            Ty *wf = wantfield(k, want, name);
            Ty *v = ex(k, t->vals[i], wf);
            Field *f;
            if (wf)
                expect(k, t->vals[i]->pos, v, wf);
            f = saddfield(k, r->u.tab, name, wf && !tisany(wf) && tsub(k, v, wf) ? wf : twiden(k, v));
            f->file = k->cur;
            f->pos = kn->pos;
        } else {
            Ty *kt = ex(k, kn, NULL), *v = ex(k, t->vals[i], wantelem(k, want));
            key = tunion2(k, key, twiden(k, kt));
            val = tunion2(k, val, twiden(k, v));
        }
    }
    if (key) {
        r->u.tab->dictionary = 1;
        r->u.tab->key = key;
        r->u.tab->val = val;
    }
    if (want && !key) {
        /* Against a shape: each field was checked; the missing ones now. */
        Ty *w = tnonnil(k, tresolve(k, want));
        if (w->k == K_TABLE && !w->u.tab->open && w->u.tab->key == NULL && w->u.tab->n) {
            Shape *ws = w->u.tab;
            int ok = 1;
            for (i = 0; i < ws->n; i++) {
                Field *f = sfield(r->u.tab, ws->f[i].name);
                if (f == NULL && !tmaynil(k, ws->f[i].t) && !tisany(tresolve(k, ws->f[i].t))) {
                    kerror(k, E1019, t->h.pos, "the table has no field '%s' of '%s'", ws->f[i].name->s, TS(w));
                    ok = 0;
                } else if (f && !tsub(k, f->t, ws->f[i].t)) {
                    ok = 0;
                }
            }
            (void)ok;
            return w;
        }
    }
    return r;
}

/* ---- Calls. ---- */

/* Whether e is directly the operand of await (possibly after try). */

/* The next body's results come from its context (exfunc). */


/* Generic parameters of the function being called that a closure argument
   cannot see: they become Any. */
static Ty *opaque(K *k, Ty *t, const Fn *f)
{
    Subst s;
    uint32_t i;
    Ty **to;
    if (f == NULL || f->ngen == 0)
        return t;
    to = (Ty **)karena(k, f->ngen * sizeof(Ty *));
    for (i = 0; i < f->ngen; i++)
        to[i] = TY_ANY;
    memset(&s, 0, sizeof s);
    s.n = f->ngen;
    s.from = f->gen;
    s.to = to;
    s.packs = (TList **)karena(k, f->ngen * sizeof(TList *));
    return tsubst(k, t, &s);
}

/* The argument nodes of a call, with self first when it is passed. */
typedef struct Args {
    uint32_t n;
    const tkc_Node *const *v;
    const tkc_Name *const *labels;
    Ty *self;
    uint32_t pos;
    const void *selfobject;
} Args;

static int expands(const tkc_Node *e)
{
    return e->kind == TKC_ECALL || e->kind == TKC_EVARARG;
}

/* The first unresolved-effect boundary of a file: one informational
   unknown-effects limitation, never a diagnostic (docs/toolchain/check.md). */
static void unknowneffect(K *k, uint32_t pos)
{
    File *f = k->cur;
    if (k->probe && probing(k)) {
        k->probe->effect = pos;
        k->probe->haseffect = 1;
    }
    if (k->quiet || !f || f->unknowneffects) return;
    f->unknowneffects = 1;
    f->effectstart = pos;
    f->effectend = tkt_spanend(&f->S, pos);
}

/* Whether a narrowed field-path fact could survive an unresolved effect. */
static int livefacts(K *k)
{
    uint32_t i;
    for (i = k->nnar; i-- > 0;) {
        kwork(k, KWORK_AST, 1);
        if (k->nar[i].path && k->nar[i].path->depth && k->nar[i].t) return 1;
    }
    return 0;
}

/* A local given a metatable that is not a source type: its stores and reads
   are unresolved dispatch, not ordinary storage. */
static int dynmeta(K *k, const tkc_Local *l)
{
    Var *v = l ? (Var *)pget(&k->vars, l) : NULL;
    return v && v->dynmeta;
}

/* Every traversed segment must denote ordinary storage. A signature or an
   unresolved metamethod does not establish a mutation contract. */
static Ty *storedvalue(K *k, Ty *root, const EffectPath *path)
{
    const EffectPath *single = path, **parts, *p;
    uint32_t i, depth = path->depth;
    int known = 1, quiet = k->quiet, failed = k->failed;
    Ty *t = root;
    if (!depth) return root;
    parts = depth == 1 ? &single : (const EffectPath **)kalloc(k, depth * sizeof *parts);
    for (p = path, i = depth; i; p = p->parent) parts[--i] = p;
    k->quiet = 1;
    for (i = 0; i < depth; i++) {
        kwork(k, KWORK_AST, 1);
        p = parts[i];
        t = tresolve(k, tnonnil(k, t));
        if (t->k == K_TABLE) {
            Field *field = p->kind == KEY_STRING ? sfield(t->u.tab, p->key) : NULL;
            if (field) t = field->t;
            else if ((p->kind == KEY_WILD || p->kind == KEY_TAIL) && i + 1 == depth) t = TY_ANY;
            else if (t->u.tab->key) t = t->u.tab->val;
            else { known = 0; break; }
        } else if (t->k == K_CLASS && !t->u.cls.c->native && p->kind == KEY_STRING) {
            Mem *m = cmember(k, t->u.cls.c, p->key, 0);
            if (!m || m->kind != M_PROP || !m->m || m->m->f || m->m->f2) { known = 0; break; }
            t = member(k, t, p->key, 0, 0, NULL, NULL);
        } else { known = 0; break; }
    }
    k->quiet = quiet;
    k->failed = failed;
    if (depth != 1) kfree(k, parts);
    return known ? t : NULL;
}

static int storedpath(K *k, Ty *root, const EffectPath *path)
{
    return storedvalue(k, root, path) != NULL;
}

static void recordmutation(K *k, EffectPath *path, const SummaryWrite *write, const void *object)
{
    Mutation *m = KNEW(k, Mutation);
    objectpath(k, &path, &object, k->mutationserial, 0);
    m->path = path;
    m->object = object;
    m->write = write;
    m->serial = ++k->mutationserial;
    m->next = k->mutations;
    m->allnext = k->allmutations;
    k->mutations = k->allmutations = m;
}

/* Direct replacement also kills facts about descendants across block exits. */
static const Mutation *directmutation(K *k, const tkc_Node *target)
{
    Summary *summary = currentsummary(k);
    EffectPath *path;
    SummaryWrite *write;
    Effect *origin;
    if (k->quiet || !summary) return NULL;
    path = keffectpath(k, summary, target);
    if (path && path->depth && dynmeta(k, path->root)) {
        if (livefacts(k)) unknowneffect(k, target->pos);
        return NULL;
    }
    if (!path || !storedpath(k, localty(k, path->root), path)) return NULL;
    write = KNEW(k, SummaryWrite);
    origin = KNEW(k, Effect);
    origin->node = target;
    origin->kind = path->depth ? EFFECT_WRITE : EFFECT_BIND;
    origin->pos = target->pos;
    origin->end = tkt_spanend(&k->cur->S, target->pos);
    write->path = path;
    write->file = k->cur;
    write->origin = origin;
    recordmutation(k, path, write, path->depth ? aliasobject(k, k->aliases, path->root) : NULL);
    return k->mutations;
}

/* Apply only proven ordinary storage writes. Dispatch effects remain unresolved. */
static const void *writesnapshot(K *k, Summary *caller, SummaryEdge *actual,
                                 const SummaryWrite *write, Ty **args, const void **objects, uint32_t n)
{
    EffectPath *path = write->snapshot, *full = write->path;
    Ty *type;
    const void *object;
    if (path->rootkind == ROOT_PARAM || path->rootkind == ROOT_RECEIVER) {
        if (path->parameter >= n) return NULL;
        type = args[path->parameter];
        object = objects[path->parameter];
    } else {
        path = kcallpath(k, caller, actual, path);
        full = kcallpath(k, caller, actual, full);
        if (!path || !kvisiblecapture(k, caller->decl, path->root)) return NULL;
        type = localty(k, path->root);
        object = aliasobject(k, k->aliases, path->root);
    }
    return object && full && storedpath(k, type, full) && storedpath(k, type, path) ? viewobject(k, object, path) : NULL;
}

static void applywrites(K *k, Summary *caller, SummaryEdge *actual, Ty **args,
                        const void **objects, uint32_t n, int bindings, Summary *host,
                        uint32_t begin, uint32_t end, const void ***saved)
{
    SummaryEvent *events = ksummaryevents(k, actual->callee);
    SummaryWrite *w;
    uint32_t wi;
    const void **snapshots = *saved;
    (void)host;
    /* Each event applies reference effects and then any binding write. */
    if (!bindings) for (wi = begin; wi < end; wi++) {
        SummaryEvent *event = &events[wi];
        w = event->write;
        EffectPath *p = w->path, *mapped;
        Ty *type;
        const void *object;
        int parameter = p->rootkind == ROOT_PARAM || p->rootkind == ROOT_RECEIVER;
        kwork(k, KWORK_AST, 1);
        if (event->snapshot) {
            if (actual->prefixonly && !w->prefix) continue;
            if (!snapshots) snapshots = (const void **)kcalloc(k, actual->callee->nwrite, sizeof *snapshots);
            if (w->snapshotparent) {
                EffectPath *suffix = keffectsuffix(k, caller, w->snapshot, w->snapshotparent->snapshot->depth);
                snapshots[event->index] = viewobject(k, snapshots[event->index], suffix);
            } else snapshots[event->index] = writesnapshot(k, caller, actual, w, args, objects, n);
            continue;
        }
        if (w->origin->kind != EFFECT_WRITE || !p->depth || (actual->prefixonly && !w->prefix)) continue;
        if (w->snapshot) {
            if (snapshots && snapshots[event->index]) {
                EffectPath *suffix = keffectsuffix(k, caller, p, w->snapshot->depth);
                recordmutation(k, suffix, w, snapshots[event->index]);
            }
            continue;
        }
        if (parameter) {
            if (p->parameter >= n) continue;
            type = args[p->parameter];
            object = objects[p->parameter];
        } else if ((p->rootkind == ROOT_CAPTURE || p->rootkind == ROOT_MODULE) &&
                   kvisiblecapture(k, caller->decl, p->root)) {
            type = localty(k, p->root);
            object = aliasobject(k, k->aliases, p->root);
        } else {
            /* A returned closure's immutable factory input can be mapped even
               when the original captured local is outside this lexical scope. */
            mapped = kcallpath(k, caller, actual, p);
            if (!mapped || !kvisiblecapture(k, caller->decl, mapped->root) ||
                (mapped->root->flags & TKC_LF_ASSIGNED)) continue;
            type = localty(k, mapped->root);
            object = aliasobject(k, k->aliases, mapped->root);
            if (object && storedpath(k, type, mapped)) recordmutation(k, mapped, w, object);
            continue;
        }
        if (!storedpath(k, type, p)) continue;
        mapped = kcallpath(k, caller, actual, p);
        if (object) {
            /* An evaluated argument identity already includes a returned
               subobject view; do not prepend its return path a second time. */
            recordmutation(k, parameter ? p : mapped ? mapped : p, w, object);
        }
    }
    if (bindings) for (wi = begin; wi < end; wi++) {
        if (events[wi].snapshot) continue;
        w = events[wi].write;
        EffectPath *p = w->path, *binding;
        kwork(k, KWORK_AST, 1);
        if ((actual->prefixonly && !w->prefix) || w->origin->kind != EFFECT_BIND || p->depth ||
            (p->rootkind != ROOT_CAPTURE && p->rootkind != ROOT_MODULE) ||
            !kvisiblecapture(k, caller->decl, p->root)) continue;
        {
            const void *value = NULL;
            EffectPath *source = w->valuepath;
            if (source && (source->rootkind == ROOT_PARAM || source->rootkind == ROOT_RECEIVER)) {
                if (source->parameter < n && (!source->depth || storedpath(k, args[source->parameter], source)))
                    value = source->depth ? viewobject(k, objects[source->parameter], source) : objects[source->parameter];
            } else if (source) {
                source = kcallpath(k, caller, actual, source);
                if (source && kvisiblecapture(k, caller->decl, source->root) &&
                    (!source->depth || storedpath(k, localty(k, source->root), source)))
                    value = source->depth ? viewobject(k, aliasobject(k, k->aliases, source->root), source) :
                            aliasobject(k, k->aliases, source->root);
            }
            if ((w->context & EFFECT_CONDITIONAL) && value != aliasobject(k, k->aliases, p->root)) value = NULL;
            binding = keffectlocal(k, caller, p->root, NULL);
            recordmutation(k, binding, w, NULL);
            aliasbind(k, p->root, value);
        }
    }
    *saved = snapshots;
}

typedef struct CallbackApplication {
    struct CallbackApplication *next;
    SummaryEdge edge;
    Ty **types;
    const void **objects, **snapshots;
    SummaryInvocation *invocation;
    SummaryEvent *events, head;
    SummaryWrite timing;
    uint32_t cursor, readindex;
    uint32_t *readinputs;
    uint8_t activated, hashead;
} CallbackApplication;

static void applicationhead(K *k, Summary *caller, CallbackApplication *application)
{
    SummaryInvocation *invocation = application->invocation;
    SummaryEvent *event;
    SummaryWrite *write;
    uint32_t order, i;
    SummaryOrder *suborder;
    application->hashead = 0;
    application->readindex = UINT32_MAX;
    if (application->cursor < application->edge.callee->nevent) {
        event = &application->events[application->cursor];
        application->head = *event;
        application->hashead = 1;
        if (invocation) {
            write = event->write;
            order = event->snapshot ? write->snapshotorder : write->order;
            suborder = event->snapshot ? write->snapshotsuborder : write->suborder;
            application->timing = *write;
            application->timing.order = application->timing.snapshotorder = invocation->order;
            application->timing.suborder = application->timing.snapshotsuborder =
                korderconcat(k, caller, invocation->suborder, korderpart(k, caller, order, suborder));
            application->head.write = &application->timing;
        }
    }
    if (!invocation || !invocation->inputs) return;
    for (i = 0; i < invocation->nargument; i++) {
        SummaryInput *input = &invocation->inputs[i];
        SummaryWrite timing;
        const SummaryWrite *parent;
        SummaryEvent read;
        uint32_t count = 0, offset;
        kwork(k, KWORK_AST, 1);
        if (!input->snapshot) continue;
        for (parent = input->snapshotparent; parent; parent = parent->snapshotparent) {
            kwork(k, KWORK_AST, 1);
            count++;
        }
        if (application->readinputs[i] > count) continue;
        memset(&timing, 0, sizeof timing);
        timing.order = timing.snapshotorder = input->order;
        timing.suborder = timing.snapshotsuborder = input->suborder;
        timing.snapshot = input->snapshot;
        timing.snapshotparent = input->snapshotparent;
        if (application->readinputs[i] < count) {
            offset = count - application->readinputs[i] - 1;
            parent = input->snapshotparent;
            while (offset--) { kwork(k, KWORK_AST, 1); parent = parent->snapshotparent; }
            timing = *parent;
        }
        read.write = &timing; read.index = i; read.snapshot = 1;
        if (!application->hashead || kcompareevents(k, &read, &application->head) < 0) {
            application->timing = timing;
            application->head = read;
            application->head.write = &application->timing;
            application->readindex = i;
            application->hashead = 1;
        }
    }
}


static const tkc_Func *callbackfunction(K *k, SummaryEdge *edge, const EffectPath *path)
{
    uint32_t i;
    if (!path || path->depth) return NULL;
    if (path->rootkind == ROOT_PARAM || path->rootkind == ROOT_RECEIVER)
        return path->parameter < edge->nargument && edge->argumentfunctions ? edge->argumentfunctions[path->parameter] : NULL;
    if (path->rootkind == ROOT_CAPTURE && edge->capturefunctions) {
        for (i = 0; i < edge->ncapture; i++) {
            kwork(k, KWORK_AST, 1);
            if (edge->callee->decl->upvals[i] == path->root) return edge->capturefunctions[i];
        }
    }
    return NULL;
}

static void edgeeffects(K *k, SummaryEdge *edge, Ty **args, const void **objects, uint32_t n)
{
    Summary *caller;
    SummaryEdge actual;
    SummaryInvocation *invocation;
    CallbackApplication *callbacks = NULL, *application, primary;
    uint32_t i;
    Ty *reorderedtypes[2];
    const void *reorderedobjects[2];
    if (k->quiet || !k->fn) return;
    caller = (Summary *)pget(&k->summaries, k->fn->f);
    if (!caller || !edge || edge->dependencyonly || (!edge->callee->writes && !edge->callee->invocations)) return;
    if (edge->reversed && n == 2) {
        reorderedtypes[0] = args[1]; reorderedtypes[1] = args[0];
        reorderedobjects[0] = objects[1]; reorderedobjects[1] = objects[0];
        args = reorderedtypes; objects = reorderedobjects;
    }
    actual = *edge;
    actual.arguments = (EffectPath **)karena(k, n * sizeof *actual.arguments);
    actual.nargument = n;
    actual.captures = (EffectPath **)karena(k, edge->ncapture * sizeof *actual.captures);
    for (i = 0; i < n; i++) {
        actual.arguments[i] = i < edge->nargument ? keffectpath(k, caller, edge->actuals[i]) : NULL;
    }
    for (i = 0; i < edge->ncapture; i++) {
        const tkc_Local *local = edge->callee->decl->upvals[i];
        actual.captures[i] = kvisiblecapture(k, caller->decl, local) ?
            keffectlocal(k, caller, local, NULL) : edge->captures[i];
    }
    for (invocation = edge->prefixonly ? NULL : edge->callee->invocations; invocation; invocation = invocation->next) {
        const tkc_Func *function;
        Summary *body;
        if (!(invocation->usage & CALLBACK_IMMEDIATE) || (invocation->context & EFFECT_DEFERRED)) continue;
        function = callbackfunction(k, edge, invocation->callback);
        body = function ? (Summary *)pget(&k->summaries, function) : NULL;
        if (!body || !body->solved || !body->writes) continue;
        application = KNEW(k, CallbackApplication);
        application->invocation = invocation;
        if (invocation->inputs) application->readinputs = (uint32_t *)karena(k, invocation->nargument * sizeof *application->readinputs);
        application->edge.callee = body;
        application->edge.nargument = invocation->nargument;
        application->edge.arguments = (EffectPath **)karena(k, invocation->nargument * sizeof *application->edge.arguments);
        application->types = (Ty **)karena(k, invocation->nargument * sizeof *application->types);
        application->objects = (const void **)karena(k, invocation->nargument * sizeof *application->objects);
        for (i = 0; i < invocation->nargument; i++) {
            EffectPath *path = invocation->arguments[i];
            Ty *root = NULL;
            const void *object = NULL;
            kwork(k, KWORK_AST, 1);
            if (path) {
                if ((path->rootkind == ROOT_PARAM || path->rootkind == ROOT_RECEIVER) && path->parameter < n) {
                    root = args[path->parameter];
                    object = objects[path->parameter];
                } else if ((path->rootkind == ROOT_CAPTURE || path->rootkind == ROOT_MODULE) &&
                           kvisiblecapture(k, caller->decl, path->root)) {
                    root = localty(k, path->root);
                    object = aliasobject(k, k->aliases, path->root);
                }
                application->edge.arguments[i] = kcallpath(k, caller, &actual, path);
            }
            application->types[i] = root ? storedvalue(k, root, path) : NULL;
            if (!application->types[i]) application->types[i] = TY_ANY;
            application->objects[i] = object;
        }
        application->edge.ncapture = function->nupvals;
        application->edge.captures = (EffectPath **)karena(k, function->nupvals * sizeof *application->edge.captures);
        for (i = 0; i < function->nupvals; i++)
            application->edge.captures[i] = keffectlocal(k, caller, function->upvals[i], NULL);
        application->next = callbacks;
        callbacks = application;
    }
    memset(&primary, 0, sizeof primary);
    primary.edge = actual;
    primary.types = args;
    primary.objects = objects;
    primary.next = callbacks;
    /* Merge sorted event streams instead of postponing every callback until
       after the host writes. Callback arguments are read at activation. */
    {
        for (application = &primary; application; application = application->next) {
            application->events = ksummaryevents(k, application->edge.callee);
            application->cursor = 0;
            applicationhead(k, caller, application);
        }
        for (;;) {
            CallbackApplication *next = NULL;
            for (application = &primary; application; application = application->next) {
                kwork(k, KWORK_AST, 1);
                if (!application->hashead) continue;
                if (!next || kcompareevents(k, &application->head, &next->head) < 0) next = application;
            }
            if (!next) break;
            if (next->readindex != UINT32_MAX) {
                i = next->readindex;
                {
                    const SummaryWrite *read = next->head.write;
                    EffectPath *path = read->snapshot;
                    if (read->snapshotparent)
                        path = keffectsuffix(k, caller, path, read->snapshotparent->snapshot->depth);
                    next->objects[i] = viewobject(k, next->objects[i], path);
                }
                next->readinputs[i]++;
                applicationhead(k, caller, next);
                continue;
            }
            if (next->invocation && !next->activated) {
                for (i = 0; i < next->invocation->nargument; i++) {
                    EffectPath *path = next->invocation->arguments[i];
                    kwork(k, KWORK_AST, 1);
                    if (path && path->depth && (!next->readinputs || !next->readinputs[i]))
                        next->objects[i] = viewobject(k, next->objects[i], path);
                }
                next->activated = 1;
            }
            applywrites(k, caller, &next->edge, next->types, next->objects,
                        next->edge.nargument, 0, next->invocation ? edge->callee : NULL,
                        next->cursor, next->cursor + 1, &next->snapshots);
            applywrites(k, caller, &next->edge, next->types, next->objects,
                        next->edge.nargument, 1, next->invocation ? edge->callee : NULL,
                        next->cursor, next->cursor + 1, &next->snapshots);
            next->cursor++;
            applicationhead(k, caller, next);
        }
    }
    for (application = &primary; application; application = application->next) kfree(k, application->snapshots);

}

static void calleffects(K *k, const tkc_Node *call, Ty **args, const void **objects, uint32_t n, int write)
{
    SummaryEdge *edge;
    if (k->quiet || !call || !k->fn) return;
    ksolvesummaries(k, k->cur);
    edge = (SummaryEdge *)pget(&k->summarycalls, call);
    if (edge && write && !edge->issetter) edge = edge->setter;
    if (edge && edge->issetter != write) edge = NULL;
    for (; edge; edge = edge->completion) {
        kwork(k, KWORK_DEPENDENCY, 1);
        if (edge->defaults) continue;
        if (edge->constructor) {
            Ty **shifted = (Ty **)karena(k, (n + 1) * sizeof *shifted);
            const void **identities = (const void **)karena(k, (n + 1) * sizeof *identities);
            shifted[0] = TY_ANY;
            if (n) {
                if (n) {
                    memcpy(shifted + 1, args, n * sizeof *shifted);
                    memcpy(identities + 1, objects, n * sizeof *identities);
                }
            }
            args = shifted; objects = identities; n++;
        }
        if (edge->prefixonly) {
            /* spawn's evaluated argument zero is its callback; subsequent
               values are the callback arguments, already snapshotted. */
            if (n) { args++; objects++; n--; }
        } else if (edge->taskusage && !edge->dependencyonly) {
            Summary *caller = (Summary *)pget(&k->summaries, k->fn->f);
            uint32_t i;
            n = edge->nargument;
            args = (Ty **)karena(k, n * sizeof *args);
            objects = (const void **)karena(k, n * sizeof *objects);
            for (i = 0; i < n; i++) {
                EffectPath *path = keffectpath(k, caller, edge->actuals[i]);
                kwork(k, KWORK_AST, 1);
                args[i] = TY_ANY;
                if (!path || path->depth || (path->root->flags & TKC_LF_ASSIGNED)) continue;
                args[i] = localty(k, path->root);
                objects[i] = aliasobject(k, k->aliases, path->root);
            }
        }
        edgeeffects(k, edge, args, objects, n);
    }
}

static void callwrites(K *k, const tkc_Node *call, Ty **args, const void **objects, uint32_t n)
{
    calleffects(k, call, args, objects, n, 0);
}

static const void *summaryobject(K *k, const tkc_Node *node, const void **objects, uint32_t n)
{
    SummaryEdge *edge = node ? (SummaryEdge *)pget(&k->summarycalls, node) : NULL;
    EffectPath *path;
    const void *parent = NULL;
    if (!edge || edge->dependencyonly || edge->taskusage || edge->constructor || edge->callee->result.kind != RESULT_ALIAS || edge->callee->result.unresolved) return NULL;
    path = edge->callee->result.path;
    if (!path) return NULL;
    if ((path->rootkind == ROOT_PARAM || path->rootkind == ROOT_RECEIVER) && path->parameter < n)
        parent = objects[path->parameter];
    if (path->rootkind == ROOT_CAPTURE || path->rootkind == ROOT_MODULE)
        parent = aliasobject(k, k->aliases, path->root);
    return path->depth ? viewobject(k, parent, path) : parent;
}

/* Applies a function type. */
static void parsecontracts(K *k, Fn *fn);
static void checkcallcontracts(K *k, Fn *f, const Args *a, Ty **argt, const uint32_t *argat, int off,
                               uint32_t np, const tkc_ECall *c, TList *ret);
static void seedrequires(K *k, const tkc_Func *f, Fn *sig);
static void checkensures(K *k, const tkc_Func *f, Fn *sig, const tkc_EList *l, Ty *retty);
static void narrownumcmp(K *k, const tkc_EBinary *b, int sense);
static void narrowcallensures(K *k, const tkc_ECall *c, int sense);
static void bindnumexpr(K *k, const tkc_Local *l, const tkc_Node *rhs, const Fn *callfn, const tkc_ECall *call);
static void seedforbounds(K *k, const tkc_SFor *s);
static void checkoverridecontracts(K *k, const Mem *impl, const Mem *base, const char *ownername);

static TList applyfn1(K *k, Fn *f, const Args *a, int labels, const tkc_ECall *c, Ty *want);

/* An error here leaves a named func that is not declared throws: closures
   and top-level code may let errors out to their caller or host. */
static int unhandled(K *k)
{
    const FnCtx *fc = k->fn;
    Fn *sig;
    if (!fc || fc->handled != 0 || !fc->f || (fc->f->flags & TKC_FF_THROWS))
        return 0;
    sig = (Fn *)pget(&k->fns, fc->f);
    if (sig && (sig->attrs & (FN_PURE | FN_NOTHROW)))
        return 1;
    return fc->f->name && !(fc->f->flags & TKC_FF_CLOSURE);
}

/* Remembers the completed call's signature for UnusedResult; nested calls
   among its arguments complete first. */
static TList applyfn(K *k, Fn *f, const Args *a, int labels, const tkc_ECall *c, Ty *want)
{
    TList r = applyfn1(k, f, a, labels, c, want);
    k->appliedcall = c;
    k->appliedfn = f;
    return r;
}

/* A call with labels (docs/language/functions.md#argument-labels): the
   parameter each argument binds to, labeled ones by their label and the
   others in order to the parameters without one. Reports a label out of
   order or matching no parameter, and a parameter left out before a later
   argument without a default. *top is one past the last parameter bound. */
static uint32_t *bindargs(K *k, const Fn *f, const Args *a, uint32_t off, uint32_t *top)
{
    uint32_t *map = (uint32_t *)karena(k, (a->n ? a->n : 1) * sizeof(uint32_t));
    uint8_t *bound = (uint8_t *)karena(k, f->par.n + 1);
    uint32_t i, j, u = off, prev = off, end = off;
    int lastlab = -1, anyorder = bindsbylabel(f);   /* its labels in any order */
    memset(bound, 0, f->par.n + 1);
    for (i = 0; i < a->n; i++) {
        Atom *l = a->labels[i] ? natom(k, a->labels[i]) : NULL;
        uint32_t to = 0xFFFFFFFF;
        if (l) {
            for (j = off; j < f->par.n && to == 0xFFFFFFFF; j++)
                if (f->labels[j] == l)
                    to = j;
            if (to != 0xFFFFFFFF && (anyorder ? bound[to] != 0 : (int)to <= lastlab))
                kerror(k, E1171, a->v[i]->pos, "'%s:' comes after '%s:' in the parameters", l->s,
                       anyorder ? l->s : f->labels[lastlab]->s);
            else if (to == 0xFFFFFFFF && prev < f->par.n && f->labels[prev])
                kerror(k, E1025, a->v[i]->pos, "argument %u has the label '%s:', not '%s:'", (unsigned)(i + 1),
                       f->labels[prev]->s, l->s);
            else if (to == 0xFFFFFFFF)
                kerror(k, E1023, a->v[i]->pos, "argument %u has no label", (unsigned)(i + 1));
            if (to != 0xFFFFFFFF && (int)to > lastlab)
                lastlab = (int)to;
        } else {
            for (j = u; j < f->par.n && f->labels[j]; j++)
                ;
            if (j < f->par.n)
                to = j, u = j + 1;
            else if (prev < f->par.n && f->labels[prev])
                kerror(k, E1024, a->v[i]->pos, "argument %u needs the label '%s:'", (unsigned)(i + 1),
                       f->labels[prev]->s);
        }
        if (to == 0xFFFFFFFF)
            to = prev;
        map[i] = to;
        if (to < f->par.n)
            bound[to] = 1;
        prev = to + 1;
        if (prev > end)
            end = prev;
    }
    for (j = off; j < end && j < f->par.n; j++)
        if (!bound[j] && !(f->skip && f->skip[j])) {
            kerror(k, E1172, a->pos, "the call leaves out '%s%s', which has no default value",
                   f->labels[j] ? f->labels[j]->s : "_", f->labels[j] ? ":" : "");
            break;
        }
    *top = end;
    return map;
}

static void parsecontracts(K *k, Fn *fn);
static void checkcallcontracts(K *k, Fn *f, const Args *a, Ty **argt, const uint32_t *argat, int off,
                               uint32_t np, const tkc_ECall *c, TList *ret);
static void seedrequires(K *k, const tkc_Func *f, Fn *sig);
static void checkensures(K *k, const tkc_Func *f, Fn *sig, const tkc_EList *l, Ty *retty);
static void narrownumcmp(K *k, const tkc_EBinary *b, int sense);
static void narrowcallensures(K *k, const tkc_ECall *c, int sense);
static void bindnumexpr(K *k, const tkc_Local *l, const tkc_Node *rhs, const Fn *callfn, const tkc_ECall *call);
static void seedforbounds(K *k, const tkc_SFor *s);
static void checkoverridecontracts(K *k, const Mem *impl, const Mem *base, const char *ownername);

static TList applyfn1(K *k, Fn *f, const Args *a, int labels, const tkc_ECall *c, Ty *want)
{
    Subst s;
    uint32_t i, np = 0, given, effectn = 0, *map = NULL, *argat = NULL, top = 0;
    int off = a->self ? 1 : 0, expanded = 0;
    Ty **argt;
    const void **argobjects;
    const Mutation **argcause, *savederror = k->errorwrite;
    TList r;
    memset(&s, 0, sizeof s);
    if (f->ngen) {
        s.n = f->ngen;
        s.from = f->gen;
        s.to = (Ty **)karena(k, f->ngen * sizeof(Ty *));
        s.packs = (TList **)karena(k, f->ngen * sizeof(TList *));
        s.partial = 1;
        if (want && f->ret.n)
            tbind(k, f->ret.v[0], want, &s), memset(s.to, 0, f->ngen * sizeof(Ty *));
    }
    /* With labels, also through a value: they bind at run time. */
    if (f->labels && a->labels)
        for (i = 0; i < a->n && !map; i++)
            if (a->labels[i])
                map = bindargs(k, f, a, (uint32_t)off, &top);
    np = map && top > a->n + off ? top : a->n + off;
    argt = (Ty **)karena(k, (np + 1) * sizeof(Ty *));
    argobjects = (const void **)karena(k, (np + 1) * sizeof *argobjects);
    argcause = (const Mutation **)karena(k, (np + 1) * sizeof *argcause);
    memset(argt, 0, (np + 1) * sizeof(Ty *));
    memset((void *)argobjects, 0, (np + 1) * sizeof *argobjects);
    memset((void *)argcause, 0, (np + 1) * sizeof *argcause);
    if (map) {
        /* The argument at each parameter, for messages. */
        argat = (uint32_t *)karena(k, (np + 1) * sizeof(uint32_t));
        for (i = 0; i <= np; i++)
            argat[i] = i >= (uint32_t)off ? i - (uint32_t)off : 0;
        for (i = 0; i < a->n; i++)
            if (map[i] <= np)
                argat[map[i]] = i;
    }
    np = 0;
    if (a->self) {
        Ty *p0 = f->par.n ? f->par.v[0] : f->par.tail;
        argt[0] = a->self;
        argobjects[0] = a->selfobject;
        argcause[0] = NULL;
        if (p0 && f->ngen)
            tbind(k, p0, a->self, &s);
        np = 1;
    }
    given = map ? top : a->n + (uint32_t)off;
    for (i = 0; i < a->n; i++) {
        uint32_t pi = map ? map[i] : i + (uint32_t)off;
        Ty *p = pi < f->par.n ? f->par.v[pi] : f->par.tail;
        Ty *pw;
        /* Where a label goes is unknown without the callee's: it may bind
           by name, so its argument is not checked against a place. */
        int unplaced = !map && a->labels && a->labels[i] && !f->labels;
        if (unplaced)
            p = NULL;
        pw = p ? tsubst(k, p, &s) : NULL;
        if (p && p->k == K_GPACK)
            pw = NULL;
        /* A labeled argument is one value. */
        if (i + 1 == a->n && expands(a->v[i]) && !(map && a->labels[i])) {
            TList l = exl(k, a->v[i], pw ? opaque(k, pw, f) : NULL);
            uint32_t j;
            expanded = 1;
            given = pi + l.n;
            if (l.n == 1 && !l.tail) {
                argt[pi] = l.v[0];
                argobjects[pi] = k->lastobject;
                argcause[pi] = k->readmutation;
                effectn = pi + 1;
            }
            for (j = 0; j < l.n; j++) {
                Ty *pj = pi + j < f->par.n ? f->par.v[pi + j] : f->par.tail;
                if (pj && f->ngen)
                    tbind(k, pj, l.v[j], &s);
                if (pj && pj->k != K_GPACK && !(f->ngen && 0)) {
                    Ty *want2 = tsubst(k, pj, &s);
                    if (!tsub(k, l.v[j], want2))
                        mismatch(k, a->v[i]->pos, l.v[j], want2);
                }
            }
            if (l.tail)
                given = 0xFFFFFFFF;
            if (f->par.tail && f->par.tail->k == K_GPACK) {
                TList rest;
                rest.n = l.n;
                rest.v = l.v;
                rest.tail = l.tail;
                {
                    TList ptl;
                    ptl.n = 0;
                    ptl.v = NULL;
                    ptl.tail = f->par.tail;
                    if (pi >= f->par.n)
                        tlbind(k, &ptl, &rest, &s);
                }
            }
            break;
        }
        argt[pi] = ex(k, a->v[i], pw ? opaque(k, pw, f) : NULL);
        if (unplaced)
            argt[pi] = NULL;
        argcause[pi] = k->readmutation;
        argobjects[pi] = k->lastobject;
        if (p && f->ngen)
            tbind(k, p, argt[pi], &s);
        if (pi + 1 > np)
            np = pi + 1;
    }
    /* Packs: each T takes the rest. */
    if (f->par.tail && f->par.tail->k == K_GPACK && !expanded) {
        TList rest, ptl;
        uint32_t from = f->par.n;
        rest.n = np > from ? np - from : 0;
        rest.v = argt + from;
        rest.tail = NULL;
        ptl.n = 0;
        ptl.v = NULL;
        ptl.tail = f->par.tail;
        tlbind(k, &ptl, &rest, &s);
    }
    s.partial = 0;
    /* Types of the arguments. */
    for (i = 0; i < np; i++) {
        Ty *p = i < f->par.n ? f->par.v[i] : f->par.tail;
        if (p == NULL || p->k == K_GPACK || argt[i] == NULL)
            continue;
        p = tsubst(k, p, &s);
        k->errorwrite = argcause[i];
        if (!tsub(k, argt[i], p)) {
            uint32_t ai = argat ? argat[i] : i - (uint32_t)off;
            uint32_t pos = i < (uint32_t)off ? a->pos : a->v[ai]->pos;
            if (i < (uint32_t)off)
                kerror(k, E1020, pos, "the value '%s' is not the 'self' '%s' of the method", TS(argt[i]), TS(p));
            else if (tmaynil(k, argt[i]) && tsub(k, tnonnil(k, argt[i]), p))
                kerror(k, E1001, pos, "argument %u may be nil, where '%s' is expected", (unsigned)(ai + 1), TS(p));
            else
                kerror(k, E1002, pos, "argument %u is '%s', where '%s' is expected", (unsigned)(ai + 1),
                       TS(argt[i]), TS(p));
        } else if (!k->quiet) {
            uint32_t ai = argat ? argat[i] : i - (uint32_t)off;
            uint32_t pos = i < (uint32_t)off ? a->pos : a->v[ai]->pos;
            checkfncompat(k, pos, argt[i], p);
        }
    }
    k->errorwrite = savederror;
    /* Counts. */
    if (given != 0xFFFFFFFF) {
        if (given < f->nreq && !expanded)
            kerror(k, E1021, a->pos, "%s%s%stakes %u argument%s, but %u %s given", f->name ? "'" : "",
                   f->name ? f->name->s : "", f->name ? "' " : "", (unsigned)(f->nreq - off),
                   f->nreq - off == 1 ? "" : "s", (unsigned)(given - off), given - off == 1 ? "is" : "are");
        else if (!f->par.tail && given > f->par.n && !expanded)
            kerror(k, E1022, a->pos, "%s%s%stakes %s%u argument%s, but %u %s given", f->name ? "'" : "",
                   f->name ? f->name->s : "", f->name ? "' " : "", f->nreq < f->par.n ? "at most " : "",
                   (unsigned)(f->par.n - off), f->par.n - off == 1 ? "" : "s", (unsigned)(given - off),
                   given - off == 1 ? "is" : "are");
    }
    /* Labels (docs/language/functions.md), when the callee is its declaration
       and the call has none (with labels, bindargs checked them). */
    if (labels && f->labels && !map && f->declfunc != NULL) {
        for (i = 0; i < a->n && i + off < f->par.n; i++) {
            Atom *want_l = f->labels[i + off];
            Atom *got = a->labels && a->labels[i] ? natom(k, a->labels[i]) : NULL;
            if (want_l == got)
                continue;
            if (want_l == NULL)
                kerror(k, E1023, a->v[i]->pos, "argument %u has no label", (unsigned)(i + 1));
            else if (got == NULL)
                kerror(k, E1024, a->v[i]->pos, "argument %u needs the label '%s:'", (unsigned)(i + 1), want_l->s);
            else
                kerror(k, E1025, a->v[i]->pos, "argument %u has the label '%s:', not '%s:'", (unsigned)(i + 1),
                       want_l->s, got->s);
        }
    }
    /* await (docs/language/concurrency.md). */
    if (f->async && c && k->awaited != &c->h && k->fn && k->fn->async && !k->quiet)
        kerror(k, E1005, c->h.pos, "%s%s%sis async: call it with await", f->name ? "'" : "", f->name ? f->name->s : "",
               f->name ? "' " : "this function ");
    else if (f->async && c && !k->quiet && (k->fn ? !k->fn->async && !(k->fn->f->flags & TKC_FF_CLOSURE) : !k->cur->library))
        kerror(k, E1160, c->h.pos, "%s%s%sis async: call it from an async function or a Task", f->name ? "'" : "",
               f->name ? f->name->s : "", f->name ? "' " : "this function ");
    /* throws and try (docs/toolchain/check.md#effects). */
    if (f->throws && c && !k->quiet) {
        if (k->trydepth == 0)
            kerror(k, E1006, c->h.pos, "%s%s%sthrows: call it with try", f->name ? "'" : "", f->name ? f->name->s : "",
                   f->name ? "' " : "this function ");
        else if (unhandled(k))
            kerror(k, E1163, c->h.pos, "%s%s%sthrows, and '%s' is not declared throws: catch the error or declare it throws",
                   f->name ? "'" : "", f->name ? f->name->s : "", f->name ? "' " : "this function ",
                   k->fn->f->name ? k->fn->f->name->data : "this closure");
    }
    /* Record callee safety attributes & host effects on caller's Summary. */
    if (c && !k->quiet && k->fn && k->fn->f) {
        Summary *cs = (Summary *)pget(&k->summaries, k->fn->f);
        int synthesized_ctor = (c->h.res == TKC_CCASE) || (c->h.res == TKC_CCTOR && f->declfunc == NULL);
        if (cs) {
            for (i = 0; i < f->effects.n; i++)
                kaddsummaryeffect(k, cs, f->effects.v[i], k->cur, c->h.pos, c->h.pos);
            if (!synthesized_ctor && !(f->attrs & FN_PURE)) {
                cs->effects |= SUMMARY_CALLS_IMPURE;
                if (!cs->impurepos) {
                    cs->impurepos = c->h.pos;
                    cs->impurename = f->name;
                }
            }
            if (!synthesized_ctor && !(f->attrs & FN_BOUNDED)) {
                cs->effects |= SUMMARY_CALLS_UNBOUNDED;
                if (!cs->unboundedcallpos) {
                    cs->unboundedcallpos = c->h.pos;
                    cs->unboundedname = f->name;
                }
            }
        }
    }
    if (!effectn) effectn = np;
    callwrites(k, c ? &c->h : NULL, argt, argobjects, effectn);
    if (c && k->fn && unresolvedcallee(k, c) && livefacts(k)) unknowneffect(k, c->fn->pos);
    k->lastobject = summaryobject(k, c ? &c->h : NULL, argobjects, effectn);
    /* A pack neither the arguments nor the expected type bind is empty
       (docs/language/type-annotations.md). */
    for (i = 0; i < f->ngen; i++)
        if (f->gen[i]->k == K_GPACK && s.packs[i] == NULL)
            s.packs[i] = KNEW(k, TList), memset(s.packs[i], 0, sizeof(TList));
    r = tlsubst(k, &f->ret, &s);
    if (f->contracts && c && !k->quiet)
        checkcallcontracts(k, f, a, argt, argat, off, np, c, &r);
    k->readmutation = NULL;
    return r;
}

static TList anyresults(K *k)
{
    k->lastobject = NULL;
    TList l;
    l.n = 0;
    l.v = (Ty **)karena(k, sizeof(Ty *));
    l.tail = TY_ANY;
    return l;
}

static void evalargs(K *k, const Args *a)
{
    uint32_t i;
    for (i = 0; i < a->n; i++)
        if (i + 1 == a->n && expands(a->v[i]))
            exl(k, a->v[i], NULL);
        else
            ex(k, a->v[i], NULL);
    k->lastobject = NULL;
}

/* A source-resolved callable can have an ordinary gradual type (for example
   an unannotated var). Evaluate exactly once, applying effects without adding
   argument compatibility checks that the gradual type did not request. */
static TList gradualcall(K *k, const Args *a, const tkc_ECall *call)
{
    SummaryEdge *edge;
    Fn *signature;
    Ty **types;
    const void **objects;
    const void *receiver = a->self ? a->selfobject : k->lastobject;
    uint32_t i, count = 1;
    if (!call || k->quiet) { evalargs(k, a); return anyresults(k); }
    ksolvesummaries(k, k->cur);
    edge = (SummaryEdge *)pget(&k->summarycalls, call);
    signature = edge ? (Fn *)pget(&k->fns, edge->callee->decl) : NULL;
    if (!edge || !edge->receiver || !signature || !signature->par.n) {
        evalargs(k, a);
        return anyresults(k);
    }
    types = (Ty **)karena(k, (a->n + 1) * sizeof *types);
    objects = (const void **)karena(k, (a->n + 1) * sizeof *objects);
    types[0] = signature->par.v[0];
    objects[0] = receiver;
    for (i = 0; i < a->n; i++) {
        if (i + 1 == a->n && expands(a->v[i])) {
            TList result = exl(k, a->v[i], NULL);
            if (result.n == 1 && !result.tail) {
                types[count] = result.v[0];
                objects[count++] = k->lastobject;
            }
        } else {
            types[count] = ex(k, a->v[i], NULL);
            objects[count++] = k->lastobject;
        }
    }
    callwrites(k, call ? &call->h : NULL, types, objects, count);
    return anyresults(k);
}

/* The arguments' types, self first, evaluated without context or errors. */
static TList argtypes(K *k, const Args *a)
{
    TList l;
    uint32_t i;
    int quiet = k->quiet, failed = k->failed;
    memset(&l, 0, sizeof l);
    l.v = (Ty **)karena(k, (a->n + 2) * sizeof(Ty *));
    if (a->self)
        l.v[l.n++] = a->self;
    k->quiet = 1;
    for (i = 0; i < a->n; i++) {
        if (i + 1 == a->n && expands(a->v[i])) {
            TList r = exl(k, a->v[i], NULL);
            Ty **nv = (Ty **)karena(k, (l.n + r.n + 1) * sizeof(Ty *));
            if (l.n) memcpy(nv, l.v, l.n * sizeof(Ty *));
            if (r.n) memcpy(nv + l.n, r.v, r.n * sizeof(Ty *));
            l.v = nv;
            l.n += r.n;
            l.tail = r.tail;
            break;
        }
        l.v[l.n++] = a->v[i]->kind == TKC_EFUNC ? TY_FUNCANY : ex(k, a->v[i], NULL);
    }
    k->quiet = quiet;
    k->failed = failed;
    return l;
}

/* Whether f takes arguments of these types (an overload's choice). */
static int fits(K *k, Fn *f, const TList *at)
{
    uint32_t i;
    Subst s;
    memset(&s, 0, sizeof s);
    if (f->ngen) {
        s.n = f->ngen;
        s.from = f->gen;
        s.to = (Ty **)karena(k, f->ngen * sizeof(Ty *));
        s.packs = (TList **)karena(k, f->ngen * sizeof(TList *));
        tlbind(k, &f->par, at, &s);
    }
    if (at->n < f->nreq && !at->tail)
        return 0;
    if (at->n > f->par.n && !f->par.tail)
        return 0;
    for (i = 0; i < at->n; i++) {
        Ty *p = i < f->par.n ? f->par.v[i] : f->par.tail;
        if (p == NULL || p->k == K_GPACK)
            break;
        if (at->v[i]->k == K_FUNCANY && tresolve(k, p)->k == K_FUNC)
            continue;
        if (!tsub(k, at->v[i], tsubst(k, p, &s)))
            return 0;
    }
    return 1;
}

/* --effects=strict: a call whose effects are unknown, in a func that promises
   no suspension (not async), no thrown error (not throws), or a safety/effect contract. */
static void strictcall(K *k, const tkc_ECall *c)
{
    const FnCtx *fc = k->fn;
    Fn *cfn;
    if (!k->strict || k->quiet || !c || !fc || !fc->f) return;
    cfn = (Fn *)pget(&k->fns, fc->f);
    if (cfn && ((cfn->attrs & (FN_PURE | FN_NOTHROW | FN_BOUNDED)) || cfn->forbids.n > 0)) {
        kerror(k, E1164, c->fn->pos,
               "this call's effects are unknown, so '%s' cannot be proved to satisfy its effect contract; give the callee a typed signature",
               fc->f->name ? fc->f->name->data : "this closure");
        return;
    }
    if (!fc->f->name || (fc->f->flags & TKC_FF_CLOSURE)) return;
    if (fc->async && (fc->f->flags & TKC_FF_THROWS)) return;
    kerror(k, E1164, c->fn->pos, "this call's effects are unknown, so '%s' cannot be proved not to %s; give the callee a typed signature",
           fc->f->name->data, fc->async ? "throw" : (fc->f->flags & TKC_FF_THROWS) ? "suspend" : "suspend or throw");
}

static void unknowncall(K *k, const tkc_ECall *c)
{
    if (c) unknowneffect(k, c->fn->pos);
    if (c && !k->quiet && k->fn && k->fn->f) {
        Summary *cs = (Summary *)pget(&k->summaries, k->fn->f);
        if (cs) {
            cs->effects |= SUMMARY_UNKNOWN_CALL | SUMMARY_CALLS_IMPURE | SUMMARY_CALLS_UNBOUNDED;
            if (!cs->impurepos) cs->impurepos = c->h.pos;
            if (!cs->unboundedcallpos) cs->unboundedcallpos = c->h.pos;
        }
    }
    strictcall(k, c);
}

/* A typed call through a local function value (a parameter, capture or
   variable) whose source body the summaries could not resolve. Globals and
   module members keep their signature contracts. */
static int unresolvedcallee(K *k, const tkc_ECall *c)
{
    const tkc_Node *fn = c->fn;
    while (fn->kind == TKC_EPAREN && !(fn->flags & TKC_NF_CAST)) fn = CAS(tkc_EUnary, fn)->e;
    if (fn->kind != TKC_ENAME || fn->res == TKC_RGLOBAL || !CAS(tkc_EName, fn)->local) return 0;
    if (CAS(tkc_EName, fn)->local->flags & TKC_LF_TYPE) return 0;
    return pget(&k->summarycalls, &c->h) == NULL;
}

/* The expected instance specializes a constructor; an otherwise unbound lone
   pack is empty. Ordinary unspecialized generics keep their inference path. */
static Ty *constructorinstance(K *k, Class *cl, Ty *want)
{
    Ty *w = want ? tresolve(k, tnonnil(k, want)) : NULL;
    if (w && w->k == K_CLASS && w->u.cls.c == cl && w->u.cls.args)
        return w;
    if (cl->ngen == 1 && cpack(cl))
        return tinstance(k, cl, (Ty **)karena(k, sizeof(Ty *)), 0);
    return cl->self;
}

/* Specialize the parameter and result types together, before arguments are
   checked, without mutating the class's shared constructor signature. */
static Fn *constructorsig(K *k, Class *cl, Ty *instance)
{
    Subst s;
    if (tclasssubst(k, instance, &s)) {
        Fn *f = tsubst(k, tfunc(k, cl->ctor), &s)->u.fn;
        f->ngen = 0;
        f->gen = NULL;
        return f;
    }
    return cl->ctor;
}

static TList apply(K *k, Ty *ft, const Args *a, int labels, const tkc_ECall *c, Ty *want)
{
    uint32_t i;
    ft = tresolve(k, ft);
    switch (ft->k) {
    case K_ANY: case K_FUNCANY: case K_TABLEANY: case K_USERDATA: case K_GENERIC:
        unknowncall(k, c);
        return gradualcall(k, a, c);
    case K_NEVER:
        evalargs(k, a);
        return anyresults(k);
    case K_FUNC:
        return applyfn(k, ft->u.fn, a, labels, c, want);
    case K_TYPEOBJ: {
        Class *cl = ft->u.cls.c;
        Ty *instance;
        cfill(k, cl);
        instance = constructorinstance(k, cl, want);
        if (cl->ctor) {
            return applyfn(k, constructorsig(k, cl, instance), a, labels, c, want);
        } else {
            evalargs(k, a);
            return one(k, instance);
        }
    }
    case K_CLASS: {
        Ty *f = opfn(k, ft, "__call");
        Mem *m = cmember(k, ft->u.cls.c, ATOM(k, "callAsFunction"), 0);
        Args a2 = *a;
        a2.self = ft;
        a2.selfobject = k->lastobject;
        if ((m || f) && k->recdepth < 64) {
            TList r;
            k->recdepth++;
            r = apply(k, m ? m->t : f, &a2, labels, c, want);
            k->recdepth--;
            return r;
        }
        if (m || f) {
            evalargs(k, a);
            return anyresults(k);
        }
        kerror(k, E1026, a->pos, "a value of type '%s' cannot be called", ft->u.cls.c->name->s);
        evalargs(k, a);
        return anyresults(k);
    }
    case K_INTER: {
        /* Overloads: the first whose parameters take the arguments' types. */
        TList at = argtypes(k, a);
        for (i = 0; i < ft->u.set.n; i++) {
            Ty *x = tresolve(k, ft->u.set.v[i]);
            if (x->k == K_FUNC && fits(k, x->u.fn, &at))
                return applyfn(k, x->u.fn, a, labels, c, want);
        }
        for (i = 0; i < ft->u.set.n; i++)
            if (tresolve(k, ft->u.set.v[i])->k == K_FUNC) {
                if (!k->quiet)
                    kerror(k, E1027, a->pos, "no form of '%s' takes these arguments", TS(ft));
                k->quiet++;
                applyfn(k, tresolve(k, ft->u.set.v[i])->u.fn, a, 0, c, want);
                k->quiet--;
                return anyresults(k);
            }
        evalargs(k, a);
        return anyresults(k);
    }
    case K_UNION:
        if (tmaynil(k, ft)) {
            kerror(k, E1001, a->pos, "'%s' may be nil: unwrap it before calling it", TS(ft));
            return apply(k, tnonnil(k, ft), a, labels, c, want);
        }
        unknowncall(k, c);
        return gradualcall(k, a, c);
    case K_TABLE:
        if (ft->u.tab->open) {
            unknowncall(k, c);
            return evalargs(k, a), anyresults(k);
        }
        /* fallthrough */
    default:
        kerror(k, E1026, a->pos, "a value of type '%s' cannot be called", TS(ft));
        evalargs(k, a);
        return anyresults(k);
    }
}

static int isfuncdecl(const tkc_Node *fn)
{
    return fn->kind == TKC_ENAME && fn->res != TKC_RGLOBAL && CAS(tkc_EName, fn)->local &&
           (CAS(tkc_EName, fn)->local->flags & (TKC_LF_FUNC | TKC_LF_TYPE));
}

/* Point(x: 1): the memberwise initializer, by label. */
static TList memberwisecall(K *k, Class *cl, const tkc_ECall *c, Ty *expected)
{
    uint32_t i;
    Ty *instance = constructorinstance(k, cl, expected);
    Subst s;
    int specialized = tclasssubst(k, instance, &s);
    for (i = 0; i < c->n; i++) {
        Atom *label = c->labels && c->labels[i] ? natom(k, c->labels[i]) : NULL;
        Mem *m = label ? cmember(k, cl, label, 0) : NULL;
        Ty *want = m && m->kind == M_PROP ? m->t : NULL;
        if (want && specialized)
            want = tsubst(k, want, &s);
        Ty *t = ex(k, c->args[i], want);
        if (want && !tsub(k, t, toptional(k, want)))
            mismatch(k, c->args[i]->pos, t, want);
    }
    return one(k, instance);
}

static int memberwiseof(Class *cl)
{
    uint32_t i;
    for (; cl; cl = cl->parent)
        for (i = 0; i < cl->nmem; i++)
            if (cl->mems[i].kind == M_INIT)
                return 0;
    return 1;
}

/* ---- Closure timing (docs/toolchain/check.md). ---- */

/* Whether a resolved callee uses parameter i only as an immediately invoked
   callback: never stored, returned, deferred or passed to unresolved code. */
static int immediateparam(K *k, const SummaryEdge *edge, uint32_t i)
{
    const SummaryCallback *cb;
    unsigned usage = 0;
    if (!edge->callee || !edge->callee->solved || edge->dependencyonly || edge->taskusage || edge->prefixonly)
        return 0;
    for (cb = edge->callee->callbacks; cb; cb = cb->next) {
        kwork(k, KWORK_AST, 1);
        if (cb->path && cb->path->rootkind == ROOT_PARAM && cb->path->parameter == i) {
            if (cb->path->depth) return 0;
            usage |= cb->usage;
        }
    }
    return usage == CALLBACK_IMMEDIATE;
}

/* Closures passed directly to such a parameter of this call. */
static void markimmediate(K *k, const tkc_ECall *c)
{
    SummaryEdge *edge;
    uint32_t i, j;
    for (i = 0; i < c->n && c->args[i]->kind != TKC_EFUNC; i++) {}
    if (i == c->n) return;
    ksolvesummaries(k, k->cur);
    edge = (SummaryEdge *)pget(&k->summarycalls, &c->h);
    if (!edge || !edge->actuals) return;
    for (i = 0; i < c->n; i++) {
        if (c->args[i]->kind != TKC_EFUNC) continue;
        for (j = 0; j < edge->nargument; j++) {
            kwork(k, KWORK_AST, 1);
            if (edge->actuals[j] == c->args[i] && immediateparam(k, edge, j))
                pset(k, &k->immediates, CAS(tkc_EFunc, c->args[i])->f, (void *)c);
        }
    }
}

/* Whether any function nested in l's owner rebinds l. */
static int nestedrebind(K *k, const tkc_Local *l)
{
    Var *v = (Var *)pget(&k->vars, l);
    const Summary *s;
    const Effect *e;
    if (!v || !k->cur) return 1;
    if (v->nestedbind) return v->nestedbind == 1;
    ksolvesummaries(k, k->cur);
    v->nestedbind = 2;
    for (s = k->cur->summaries; s && v->nestedbind == 2; s = s->next)
        if (s->decl != l->func)
            for (e = s->first; e; e = e->next) {
                kwork(k, KWORK_AST, 1);
                if (e->kind == EFFECT_BIND && e->path && e->path->root == l) { v->nestedbind = 1; break; }
            }
    return v->nestedbind == 1;
}

/* A fact about l from an enclosing function still holds in the current one. */
static int outerfact(K *k, const tkc_Local *l)
{
    if (!k->fn || !l->func || k->fn->f == l->func || !(l->flags & TKC_LF_ASSIGNED)) return 1;
    return k->fn->immediate && k->fn->up && k->fn->up->f == l->func && !nestedrebind(k, l);
}

/* RedundantConversion (docs/toolchain/lint.md): String(x), Double(x) or
   Int(x) of the standard library's global, where x already has that type.
   The fix replaces the call with its argument. */
static int primary(const tkc_Node *e)
{
    switch (e->kind) {
    case TKC_ENAME: case TKC_ECALL: case TKC_EFIELD: case TKC_EINDEX: case TKC_ESTRING: case TKC_ENUMBER:
    case TKC_EINTEGER: case TKC_EINTERP: case TKC_EARRAY: case TKC_ETABLE: case TKC_ETRUE: case TKC_EFALSE:
    case TKC_ENIL:
        return 1;
    case TKC_EPAREN:
        return !(e->flags & TKC_NF_CAST);
    default:
        return 0;
    }
}

static void redundantconversion(K *k, const tkc_ECall *c, Ty *ft, const Args *a)
{
    static const char *const names[] = {"String", "Double", "Int"};
    Ty *const types[] = {TY_STRING, TY_NUMBER, TY_INT};
    const tkt_Src *S = &k->cur->S;
    size_t i;
    TList at;
    Ty *t;
    uint32_t open, close, first, last, count = k->cur->nerr;
    int depth = 0;
    for (i = 0; i < 3; i++) {
        Field *g = sfield(k->globals, atom(k, names[i], strlen(names[i])));
        if (strcmp(CAS(tkc_EName, c->fn)->name->data, names[i]) == 0 && g && tresolve(k, g->t) == tresolve(k, ft))
            break;
    }
    if (i == 3 || c->args[0]->kind == TKC_EFUNC)
        return;
    at = argtypes(k, a);
    if (at.n != 1 || at.tail)
        return;
    t = tresolve(k, at.v[0]);
    if (tisany(t) || t->k == K_UNKNOWN || t->k == K_GENERIC || t->k == K_GPACK || t->k == K_NEVER || t->k == K_NIL ||
        !tsub(k, t, types[i]))
        return;
    kerror(k, W1028, c->fn->pos, "this is already %s %s; remove %s(...)", i == 1 ? "a" : i == 2 ? "an" : "a",
           names[i], names[i]);
    if (k->cur->nerr == count)
        return;
    /* The argument's source, between the call's parentheses. */
    open = tkt_find(S, c->fn->pos) + 1;
    if (open >= S->n || S->items[open].t != TKC_LPAREN)
        return;
    for (close = open; close < S->n; close++) {
        int u = S->items[close].t;
        if (u == TKC_LPAREN || u == TKC_LBRACKET || u == TKC_LBRACE || u == TKC_ISTART)
            depth++;
        else if (u == TKC_RPAREN || u == TKC_RBRACKET || u == TKC_RBRACE || u == TKC_IEND)
            if (--depth == 0)
                break;
    }
    for (first = open + 1; first < close && S->items[first].t == TKC_COMMENT; first++)
        ;
    for (last = close; last > first && S->items[last - 1].t == TKC_COMMENT; last--)
        ;
    if (close >= S->n || first >= last)
        return;
    {
        Err *e = &k->cur->errs[k->cur->nerr - 1];
        uint32_t from = S->items[first].pos, to = S->items[last - 1].end, n = to - from;
        int paren = !primary(c->args[0]);
        char *text = (char *)karena(k, n + 3);
        if (paren) text[0] = '(';
        memcpy(text + paren, S->src + from, n);
        if (paren) text[n + 1] = ')';
        text[n + 2 * paren] = 0;
        e->edits = KNEW(k, tkt_Edit);
        e->edits->start = c->fn->pos;
        e->edits->end = S->items[close].end;
        e->edits->text = text;
        e->nedits = 1;
        e->fixtitle = names[i] == names[0] ? "Remove String(...)" : names[i] == names[1] ? "Remove Double(...)"
                                                                                       : "Remove Int(...)";
    }
}

static void letwrite(K *k, const tkc_Node *obj, uint32_t pos);
static int mutating(const tkc_Name *name);
static Mem *cownmember(K *k, Class *c, Atom *name, int statics);

static TList excall(K *k, const tkc_ECall *c, Ty *want)
{
    const tkc_Node *fn = c->fn;
    Args a;
    Ty *ft;
    if (k->probe && fn && !k->probe->call && probing(k) && tokenholds(&k->cur->S, fn->pos, k->probe->start))
        k->probe->call = c;
    markimmediate(k, c);
    a.n = c->n;
    a.v = (const tkc_Node *const *)c->args;
    a.labels = (const tkc_Name *const *)c->labels;
    a.self = NULL;
    a.selfobject = NULL;
    a.pos = c->h.pos;
    switch (c->h.res) {
    case TKC_CCTOR: {
        Class *cl = c->type ? classfor(k, c->type) : NULL;
        if (fn->kind == TKC_ENAME)
            exname(k, CAS(tkc_EName, fn));
        if (cl == NULL) {
            evalargs(k, &a);
            return anyresults(k);
        }
        cfill(k, cl);
        if (!k->quiet && k->fn) {
            SummaryEdge *edge;
            Ty *types[2] = {TY_ANY, TY_BOOL};
            const void *objects[2] = {NULL, NULL};
            ksolvesummaries(k, k->cur);
            edge = (SummaryEdge *)pget(&k->summarycalls, &c->h);
            if (edge) {
                edge = edge->defaults ? edge : edge->initializers;
                if (edge) edgeeffects(k, edge, types, objects, 2);
            }
        }
        if (cl->ctor == NULL) { /* the default of one of cl's own properties: only its type is needed yet */
            evalargs(k, &a);
            return one(k, constructorinstance(k, cl, want));
        }
        if (memberwiseof(cl))
            return memberwisecall(k, cl, c, want);
        return applyfn(k, constructorsig(k, cl, constructorinstance(k, cl, want)), &a, 1, c, want);
    }
    case TKC_CCASE: {
        Class *cl = c->type ? classfor(k, c->type) : NULL;
        Atom *name = natom(k, CAS(tkc_EField, fn)->name);
        Mem *m;
        if (cl == NULL && want) {
            Ty *w = tnonnil(k, tresolve(k, want));
            if (w->k == K_CLASS && w->u.cls.c->kind == C_ENUM)
                cl = w->u.cls.c;
        }
        m = cl ? cmember(k, cl, name, 1) : NULL;
        if (m && m->kind == M_CASE && tresolve(k, m->t)->k == K_FUNC) {
            recmember(k, CAS(tkc_EField, fn), m->t, m, NULL);
            return applyfn(k, tresolve(k, m->t)->u.fn, &a, 1, c, want);
        }
        if (cl && m == NULL)
            kerror(k, E1028, fn->pos, "enum '%s' has no case '%s'", cl->name->s, name->s);
        evalargs(k, &a);
        return cl ? one(k, cl->self) : anyresults(k);
    }
    case TKC_CSUPER: {
        /* super.m(...): the parent's member; args start with self. */
        const tkc_EField *f = CAS(tkc_EField, fn);
        Class *cl = k->fn && k->fn->cls ? k->fn->cls->parent : NULL;
        Atom *name = natom(k, f->name);
        if (cl == NULL) {
            evalargs(k, &a);
            return anyresults(k);
        }
        cfill(k, cl);
        if (strcmp(name->s, "__deinit") == 0) {
            evalargs(k, &a);
            return anyresults(k);
        }
        if (strcmp(name->s, "__init") == 0) {
            uint32_t i;
            for (i = 0; i < cl->nmem; i++)
                if (cl->mems[i].kind == M_INIT)
                    return applyfn(k, tresolve(k, cl->mems[i].t)->u.fn, &a, 0, c, want);
            /* skip self: the memberwise initializer has none */
            a.v++;
            a.n--;
            if (a.labels)
                a.labels++;
            return memberwiseof(cl) ? (evalargs(k, &a), one(k, TY_NIL)) : applyfn(k, cl->ctor, &a, 0, c, want);
        }
        {
            Mem *m = cmember(k, cl, name, 0);
            if (m == NULL)
                m = cmember(k, cl, name, 1);
            if (m == NULL) {
                kerror(k, E1009, fn->pos, "'%s' has no member '%s'", cl->name->s, name->s);
                evalargs(k, &a);
                return anyresults(k);
            }
            return apply(k, m->t, &a, 0, c, want);
        }
    }
    case TKC_CMETHOD:
        if (fn->kind == TKC_EFIELD) {
            const tkc_EField *f = CAS(tkc_EField, fn);
            Ty *ot = objty(k, f->obj);
            if (mutating(f->name))
                letwrite(k, f->obj, fn->pos);
            const void *receiverobject = k->lastobject;
            Mem *m;
            Field *fl;
            if (f->h.flags & TKC_NF_QDOT)
                ot = tnonnil(k, ot);
            ft = member(k, ot, natom(k, f->name), fpos(k, f), 0, &m, &fl);
            recmember(k, f, ft, m, fl);
            if (mutates(m))
                checkconstant(k, f->obj, fpos(k, f), 1);
            a.self = ot;
            a.selfobject = receiverobject;
            if (f->obj->kind == TKC_ENAME && f->obj->res == TKC_RGLOBAL && k->replglobals &&
                sfield(k->replglobals, natom(k, CAS(tkc_EName, f->obj)->name)) &&
                (tresolve(k, ot)->k == K_TYPEOBJ || tresolve(k, ot)->k == K_TABLE)) {
                /* A type or import of an earlier REPL entry: a plain call
                   (docs/toolchain/repl.md). */
                return apply(k, ft, &(Args){a.n, a.v, a.labels, NULL, a.pos, NULL}, 1, c, want);
            }
            if (m && m->kind == M_CASE && tresolve(k, ot)->k == K_TYPEOBJ) {
                Mem *d = cstatic(k, tresolve(k, ot)->u.cls.c, m->name);
                if (d) {
                    m = d;
                    ft = d->t;
                } else if (tresolve(k, m->t)->k == K_FUNC) {
                    /* A case's stored constructor is a static function
                       (docs/language/types.md): through a value, the type
                       would come first. */
                    Class *cl = tresolve(k, ot)->u.cls.c;
                    kerror(k, E1029, f->h.pos, "'%s' is a static func of '%s': this call passes the type first; call it "
                           "through the type's name, or as (%s.%s)(...)", m->name->s, cl->name->s, cl->name->s,
                           m->name->s);
                    a.self = NULL;
                }
            }
            if (m && m->kind == M_STATIC && tresolve(k, ot)->k == K_TYPEOBJ) {
                /* Type.f(x) through a value is a method call
                   (docs/language/types.md): the type comes first. Native statics take it;
                   a declared static func does not. */
                Class *cl = tresolve(k, ot)->u.cls.c;
                if (cl->native) {
                    a.self = NULL;
                } else if (m->m && m->m->kind == TKC_MFUNC) {
                    kerror(k, E1029, f->h.pos, "'%s' is a static func of '%s': this call passes the type first; call it "
                           "through the type's name, or as (%s.%s)(...)", m->name->s, cl->name->s, cl->name->s,
                           m->name->s);
                    a.self = NULL;
                }
            }
            return apply(k, ft, &a, m != NULL, c, want);
        }
        break;
    case TKC_CPLAIN:
        if (fn->kind == TKC_EFIELD && !(fn->flags & TKC_NF_OPT)) {
            Mem *m;
            Field *fl;
            const tkc_EField *f = CAS(tkc_EField, fn);
            Ty *ot = (f->h.flags & TKC_NF_SELECT) ? fieldobj(k, f) : ex(k, f->obj, NULL);
            ft = member(k, ot, natom(k, f->name), fpos(k, f), 0, &m, &fl);
            recmember(k, f, ft, m, fl);
            return apply(k, ft, &a, m != NULL || fl != NULL, c, want);
        }
        break;
    default:
        break;
    }
    if (fn->kind == TKC_ENAME && fn->res == TKC_RGLOBAL && c->n == 2 &&
        strcmp(CAS(tkc_EName, fn)->name->data, "setMetatable") == 0) {
        /* setmetatable(t, Type): an instance of Type, as the class idiom. */
        Ty *mt;
        ex(k, fn, NULL);
        ex(k, c->args[0], NULL);
        mt = tresolve(k, ex(k, c->args[1], NULL));
        if (mt->k == K_TYPEOBJ)
            return one(k, mt->u.cls.c->self);
        {
            /* Not a source type: the table's stores and reads become
               unresolved dispatch (docs/toolchain/check.md). */
            const tkc_Node *t = c->args[0];
            while (t->kind == TKC_EPAREN && !(t->flags & TKC_NF_CAST)) t = CAS(tkc_EUnary, t)->e;
            if (!k->quiet && t->kind == TKC_ENAME && t->res != TKC_RGLOBAL && CAS(tkc_EName, t)->local) {
                Var *v = (Var *)pget(&k->vars, CAS(tkc_EName, t)->local);
                if (v) v->dynmeta = 1;
            }
        }
        return one(k, TY_ANY);
    }
    ft = (fn->flags & TKC_NF_OPT) ? chainty(k, fn) : ex(k, fn, NULL);
    if (fn->flags & TKC_NF_QDOT)
        ft = tnonnil(k, ft);
    if (c->n == 1 && !(c->labels && c->labels[0]) && fn->kind == TKC_ENAME && k->globals && !k->quiet)
        redundantconversion(k, c, ft, &a);
    if (c->labels && c->labels[0] && k->globals) {
        /* f(exactly: x) with f a type value: only a call of the global name
           selects the member (docs/language/functions.md#labeled-initializers). */
        static const char *const values[] = {"Int", "Double", "String", "Buffer"};
        Ty *t = tresolve(k, ft);
        size_t i;
        for (i = 0; i < sizeof values / sizeof values[0]; i++) {
            Field *g = sfield(k->globals, atom(k, values[i], strlen(values[i])));
            if (g && tresolve(k, g->t) == t) {
                kerror(k, E1166, fn->pos, "the label '%s:' is dropped here: call %s.%s(...)", c->labels[0]->data,
                       values[i], c->labels[0]->data);
                break;
            }
        }
    }
    /* error(...) and functions declared -> Never end the flow. */
    return apply(k, ft, &a, isfuncdecl(fn), c, want);
}

/* ---- Closures and functions. ---- */

static int block(K *k, const tkc_Node *b);
static void checkbody(K *k, const tkc_Func *f, Fn *sig, Class *cls, int init, TList *ret);

static Ty *exfunc(K *k, const tkc_Func *f, Ty *want)
{
    Fn *sig = sigof(k, k->cur, f, NULL), *w = NULL, *use;
    TList *ret = NULL;
    uint32_t i;
    int annotated = ann(k->cur, TKC_ANN_RET, f->pos) != NULL;
    if (want) {
        Ty *wt = tnonnil(k, tresolve(k, want));
        if (wt->k == K_INTER)
            wt = tresolve(k, wt->u.set.v[0]);
        if (wt->k == K_FUNC)
            w = wt->u.fn;
    }
    use = sig;
    if (w) {
        /* Unannotated parameters and the result come from want. */
        use = KNEW(k, Fn);
        *use = *sig;
        use->par.v = (Ty **)karena(k, (sig->par.n ? sig->par.n : 1) * sizeof(Ty *));
        for (i = 0; i < sig->par.n; i++) {
            Ty *p = sig->par.v[i];
            if (tisany(p) && !ann(k->cur, TKC_ANN_BIND, f->params[i].b.pos)) {
                Ty *wp = i < w->par.n ? w->par.v[i] : w->par.tail;
                p = wp && wp->k != K_GPACK ? wp : TY_ANY;
            }
            use->par.v[i] = p;
        }
        if (!annotated) {
            uint32_t j;
            int gen = 0;
            for (j = 0; j < w->ret.n; j++)
                gen |= tresolve(k, w->ret.v[j])->k == K_GENERIC || tresolve(k, w->ret.v[j])->k == K_ANY;
            if (!gen && !(w->ret.tail && w->ret.tail->k == K_GPACK) && (w->ret.n || !w->ret.tail))
                ret = &w->ret;
        }
        /* Contextual safety attributes on a closure literal: enforce them on the closure's body. */
        if (w->attrs || w->forbids.n) {
            sig->attrs |= w->attrs;
            use->attrs |= w->attrs;
            efunion(k, &sig->forbids, &w->forbids);
            efunion(k, &use->forbids, &w->forbids);
        }
    } else if (annotated) {
        ret = &sig->ret;
    }
    if (annotated)
        ret = &sig->ret;
    k->ctxret = ret && !annotated;
    checkbody(k, f, use, NULL, 0, ret);
    if (w && !annotated) {
        Fn *r = KNEW(k, Fn);
        *r = *use;
        r->labels = NULL;
        if (ret)
            r->ret = *ret;
        else if (k->fn == NULL || 1) {
            /* The inferred results, kept in sig by checkbody. */
            r->ret = sig->ret;
        }
        return tfunc(k, r);
    }
    return tfunc(k, use);
}

/* ---- Expression dispatch. ---- */

static Ty *literal(K *k, const tkc_Node *e)
{
    if (e->flags & TKC_NF_CASEVAL) {
        const tkc_ECaseVal *cv = CAS(tkc_ECaseVal, e);
        Class *c = cv->m && cv->m->owner ? classfor(k, cv->m->owner) : NULL;
        if (c) {
            if (k->record && cv->m->name)
                reccase(k, e->pos, c, natom(k, cv->m->name));
            return c->self;
        }
    }
    switch (e->kind) {
    case TKC_ENIL: return TY_NIL;
    case TKC_ETRUE: return tsingle(k, NULL, 1);
    case TKC_EFALSE: return tsingle(k, NULL, 0);
    case TKC_ENUMBER: return TY_NUMBER;
    case TKC_EINTEGER: return TY_INT;
    case TKC_ESTRING: return tsingle(k, natom(k, CAS(tkc_EString, e)->s), 0);
    default: return TY_ANY;
    }
}

static Ty *exinner(K *k, const tkc_Node *e, Ty *want);

static void exobject(K *k, const tkc_Node *e, Ty *type)
{
    if (e && e->kind == TKC_ENAME && e->res != TKC_RGLOBAL && CAS(tkc_EName, e)->local)
        k->lastobject = aliasobject(k, k->aliases, CAS(tkc_EName, e)->local);
    else if (e && !k->quiet && (e->kind == TKC_EFIELD || e->kind == TKC_EINDEX)) {
        Summary *summary = currentsummary(k);
        EffectPath *path = summary ? keffectpath(k, summary, e) : NULL;
        const void *parent = path ? aliasobject(k, k->aliases, path->root) : NULL;
        type = tresolve(k, type);
        k->lastobject = NULL;
        if (path && path->depth && (type->k == K_CLASS || type->k == K_TABLE) &&
            storedpath(k, localty(k, path->root), path))
            k->lastobject = viewobject(k, parent, path);
    }
    else if (!e || (e->kind != TKC_ECALL && e->kind != TKC_EPAREN && e->kind != TKC_ETERNARY &&
             !(e->kind == TKC_EUNARY && (e->op == TKC_UTRY || e->op == TKC_UFORCE))))
        k->lastobject = NULL;
}

static void probevalue(K *k, const tkc_Node *e, Ty *t, int provenance);

static Ty *ex(K *k, const tkc_Node *e, Ty *want)
{
    uint32_t savedcause = k->cause, narrowpos = 0;
    File *savedfile = k->causefile, *narrowfile = NULL;
    uint8_t narrowed = 0, presence = 0;
    Ty *t;
    int provenance;
    k->readmutation = NULL;
    k->lastobject = NULL;
    if (!k->record || k->quiet) {
        t = exinner(k, e, want);
        exobject(k, e, t);
        return t;
    }
    k->cause = e ? e->pos : 0;
    k->causefile = k->cur;
    if (k->probe) {
        /* A nested value must not replace the lookup its parent made first. */
        narrowed = k->readnarrowed; presence = k->readpresence;
        narrowfile = k->readnarrowfile; narrowpos = k->readnarrowpos;
        k->readnarrowed = 0;
    }
    t = exinner(k, e, want);
    exobject(k, e, t);
    provenance = tisany(t) || t->k == K_UNKNOWN ? FACT_UNRESOLVED : FACT_PROVEN;
    if (e && provenance != FACT_UNRESOLVED &&
        ((e->kind == TKC_EPAREN && (e->flags & TKC_NF_CAST)) || e->kind == TKC_ECALL || e->kind == TKC_EFIELD))
        provenance = FACT_CONTRACT;
    if (e && e->kind == TKC_ENAME) {
        File *f = k->cur;
        provenance = provenance == FACT_UNRESOLVED ? FACT_UNRESOLVED : FACT_CONTRACT;
        if (f && f->nref && f->refs[f->nref - 1].pos == e->pos)
            provenance = f->refs[f->nref - 1].provenance;
    }
    if (e && k->cur) {
        File *f = k->cur;
        k->lastvalue = e;
        k->lastvalueprovenance = (uint8_t)provenance;
        k->lastvaluegeneration = f->generation;
    }
    if (k->probe) {
        if (e) probevalue(k, e, t, provenance);
        k->readnarrowed = narrowed; k->readpresence = presence;
        k->readnarrowfile = narrowfile; k->readnarrowpos = narrowpos;
    }
    k->cause = savedcause;
    k->causefile = savedfile;
    return t;
}

static Ty *exinner(K *k, const tkc_Node *e, Ty *want)
{
    kwork(k, KWORK_AST, 1);
    uint32_t i;
    if (e == NULL)
        return TY_NIL;
    switch (e->kind) {
    case TKC_ENIL: case TKC_ETRUE: case TKC_EFALSE: case TKC_ENUMBER: case TKC_EINTEGER: case TKC_ESTRING:
        return literal(k, e);
    case TKC_EINTERP: {
        const tkc_EList *l = CAS(tkc_EList, e);
        for (i = 0; i < l->n; i++)
            ex(k, l->items[i], NULL);
        return TY_STRING;
    }
    case TKC_EVARARG: {
        TList l = exl(k, e, want);
        return first(&l);
    }
    case TKC_ENAME:
        return exname(k, CAS(tkc_EName, e));
    case TKC_EFIELD: {
        Ty *t = exfield(k, CAS(tkc_EField, e), 0);
        return (e->flags & TKC_NF_OPT) ? toptional(k, t) : t;
    }
    case TKC_ESUPER: {
        const tkc_EField *f = CAS(tkc_EField, e);
        Class *cl = k->fn && k->fn->cls ? k->fn->cls->parent : NULL;
        Mem *m = cl ? cmember(k, cl, natom(k, f->name), 0) : NULL;
        return m ? m->t : TY_ANY;
    }
    case TKC_EMEMBER: {
        const tkc_EField *f = CAS(tkc_EField, e);
        Ty *w = want ? tnonnil(k, tresolve(k, want)) : NULL;
        if (w && w->k == K_CLASS) {
            Mem *m = cmember(k, w->u.cls.c, natom(k, f->name), 1);
            if (m) {
                if (k->record)
                    reccase(k, e->pos, w->u.cls.c, m->name);
                return m->t;
            }
            kerror(k, E1030, e->pos, "'%s' has no case or static member '%s'", w->u.cls.c->name->s, f->name->data);
            return TY_ERR;
        }
        return TY_ANY;
    }
    case TKC_EINDEX: {
        Ty *t = exindex(k, CAS(tkc_EIndex, e), 0);
        return (e->flags & TKC_NF_OPT) ? toptional(k, t) : t;
    }
    case TKC_ECALL: {
        TList l = excall(k, CAS(tkc_ECall, e), want);
        Ty *t = first(&l);
        return (e->flags & TKC_NF_OPT) ? toptional(k, t) : t;
    }
    case TKC_EUNARY:
        if (e->op == TKC_UAWAIT) {
            const tkc_Node *saved = k->awaited, *in = CAS(tkc_EUnary, e)->e;
            Ty *t;
            while (in->kind == TKC_EUNARY && (in->op == TKC_UTRY || in->op == TKC_UTRYQ))
                in = CAS(tkc_EUnary, in)->e;
            k->awaited = in;
            t = ex(k, CAS(tkc_EUnary, e)->e, want);
            callwrites(k, e, NULL, NULL, 0);
            k->awaited = saved;
            return t;
        }
        return exunary(k, CAS(tkc_EUnary, e), want);
    case TKC_EBINARY:
        return exbinary(k, CAS(tkc_EBinary, e), want);
    case TKC_EIS: {
        const tkc_EIs *x = CAS(tkc_EIs, e);
        ex(k, x->e, NULL);
        return TY_BOOL;
    }
    case TKC_EPAREN:
        if (e->flags & TKC_NF_CAST) {
            Ty *to = annot(k, k->cur, TKC_ANN_CAST, e->pos);
            Ty *from = ex(k, CAS(tkc_EUnary, e)->e, to);
            if (to == NULL)
                return from;
            if (!toverlap(k, from, to))
                kerror(k, E1031, e->pos, "'%s' cannot be cast to '%s'", TS(from), TS(to));
            return to;
        }
        return ex(k, CAS(tkc_EUnary, e)->e, want);
    case TKC_ETUPLE: {
        const tkc_EList *l = CAS(tkc_EList, e);
        Ty *t = TY_NIL;
        for (i = 0; i < l->n; i++) {
            Ty *x = ex(k, l->items[i], NULL);
            if (i == 0)
                t = x;
        }
        return t;
    }
    case TKC_ETERNARY: {
        const tkc_ETernary *x = CAS(tkc_ETernary, e);
        uint32_t mark;
        Mutation *base, *yes, *no;
        Alias *abase, *ayes;
        const void *aobject, *bobject;
        Ty *a, *b;
        ex(k, x->c, NULL);
        base = k->mutations;
        abase = k->aliases;
        mark = k->nnar;
        narrow(k, x->c, 1);
        a = ex(k, x->a, want);
        aobject = k->lastobject;
        ayes = k->aliases;
        k->aliases = abase;
        yes = k->mutations;
        k->mutations = base;
        k->nnar = mark;
        narrow(k, x->c, 0);
        b = ex(k, x->b, want);
        bobject = k->lastobject;
        k->aliases = aliasjoin(k, ayes, k->aliases, abase);
        no = k->mutations;
        k->mutations = base;
        mutationjoin(k, yes, base);
        mutationjoin(k, no, base);
        k->nnar = mark;
        k->lastobject = aobject == bobject ? aobject : NULL;
        return tunion2(k, a, b);
    }
    case TKC_EARRAY:
        return exarray(k, CAS(tkc_EList, e), want);
    case TKC_ETABLE:
        return extable(k, CAS(tkc_ETable, e), want);
    case TKC_EFUNC:
        return exfunc(k, CAS(tkc_EFunc, e)->f, want);
    case TKC_EOBJ: {
        Class *c = classfor(k, CAS(tkc_EObj, e)->type);
        return c ? c->self : TY_ANY;
    }
    default:
        return TY_ANY;
    }
}

/* Every value of e (a call, `...`, or one value). */
static TList exl(K *k, const tkc_Node *e, Ty *want)
{
    switch (e->kind) {
    case TKC_ECALL:
        if (!(e->flags & TKC_NF_OPT))
            return excall(k, CAS(tkc_ECall, e), want);
        break;
    case TKC_EVARARG: {
        TList l = k->fn && k->fn->f && k->fn->f->parent ? anyresults(k) : k->cur->vararg;
        if (l.v == NULL)
            l = anyresults(k);
        if (k->fn && k->fn->f) {
            Fn *s = (Fn *)pget(&k->fns, k->fn->f);
            if (s && s->par.tail && k->fn->f->parent)
                l.tail = s->par.tail, l.n = 0;
        }
        return l;
    }
    case TKC_EUNARY:
        if (e->op == TKC_UAWAIT || e->op == TKC_UTRY) {
            const tkc_Node *saved = k->awaited, *in = CAS(tkc_EUnary, e)->e;
            TList l;
            if (e->op == TKC_UAWAIT) {
                while (in->kind == TKC_EUNARY && (in->op == TKC_UTRY || in->op == TKC_UTRYQ))
                    in = CAS(tkc_EUnary, in)->e;
                k->awaited = in;
            }
            if (e->op == TKC_UTRY) k->trydepth++;
            l = exl(k, CAS(tkc_EUnary, e)->e, want);
            if (e->op == TKC_UTRY) k->trydepth--;
            if (e->op == TKC_UAWAIT) callwrites(k, e, NULL, NULL, 0);
            k->awaited = saved;
            return l;
        }
        break;
    default:
        break;
    }
    return one(k, ex(k, e, want));
}

/* ---- Narrowing. ---- */

static Ty *keyty(K *k, const tkc_Local *l, const tkc_Name *field)
{
    Ty *t;
    if (field == NULL)
        return localty(k, l);
    t = nlookup(k, l, natom(k, field));
    if (t)
        return t;
    {
        int quiet = k->quiet, failed = k->failed;
        k->quiet = 1;
        t = member(k, localty(k, l), natom(k, field), 0, 0, NULL, NULL);
        k->quiet = quiet;
        k->failed = failed;
    }
    return t;
}

static int narrowable(K *k, const tkc_Node *e)
{
    const tkc_Local *l;
    const tkc_Name *field;
    return keyof(e, &l, &field) || narrowpath(k, e) != NULL;
}

static Ty *narrowtype(K *k, const tkc_Node *e)
{
    const tkc_Local *l;
    const tkc_Name *field;
    Ty *t;
    int quiet = k->quiet, failed = k->failed, record = k->record;
    const Mutation *read = k->readmutation;
    if (keyof(e, &l, &field)) return keyty(k, l, field);
    /* Stable paths contain no executable argument/key expressions. */
    k->quiet = 1;
    k->record = 0;
    t = ex(k, e, NULL);
    k->quiet = quiet;
    k->failed = failed;
    k->record = record;
    k->readmutation = read;
    return t;
}

static void narrowto(K *k, const tkc_Node *e, Ty *t)
{
    const tkc_Local *l;
    const tkc_Name *field;
    EffectPath *path = narrowpath(k, e);
    if (path) npathpush(k, path, t);
    else if (keyof(e, &l, &field))
        npush(k, l, field ? natom(k, field) : NULL, t);
}

static Ty *tagtype(int tag)
{
    switch (tag) {
    case TK_TNIL: return TY_NIL;
    case TK_TBOOLEAN: return TY_BOOL;
    case TK_TNUMBER: return TY_NUMBER;
    case TK_TSTRING: return TY_STRING;
    case TK_TTABLE: return TY_TABLEANY;
    case TK_TFUNCTION: return TY_FUNCANY;
    case TK_TVECTOR: return TY_VECTOR;
    case TK_TBUFFER: return TY_BUFFER;
    case TK_TTHREAD: return TY_THREAD;
    case TK_TUSERDATA: case TK_TLIGHTUSERDATA: return TY_USERDATA;
    default: return NULL;
    }
}

static Ty *typenamed(const char *s)
{
    static const struct { const char *n; Ty *t; } m[] = {
        { "nil", (Ty *)(const void *)&TY_NIL_ }, { "boolean", (Ty *)(const void *)&TY_BOOL_ }, { "number", (Ty *)(const void *)&TY_NUMBER_ }, { "integer", (Ty *)(const void *)&TY_INT_ },
        { "string", (Ty *)(const void *)&TY_STRING_ }, { "table", (Ty *)(const void *)&TY_TABLEANY_ }, { "function", (Ty *)(const void *)&TY_FUNCANY_ },
        { "vector", (Ty *)(const void *)&TY_VECTOR_ }, { "buffer", (Ty *)(const void *)&TY_BUFFER_ }, { "thread", (Ty *)(const void *)&TY_THREAD_ },
        { "userdata", (Ty *)(const void *)&TY_USERDATA_ }
    };
    size_t i;
    for (i = 0; i < sizeof m / sizeof m[0]; i++)
        if (strcmp(s, m[i].n) == 0)
            return m[i].t;
    return NULL;
}

/* Members of t that may be T (sense), or that are not (otherwise). */
static Ty *refine(K *k, Ty *t, Ty *T, int sense)
{
    uint32_t i, n = 0;
    Ty **v;
    t = tresolve(k, t);
    if (tisany(t) || t->k == K_UNKNOWN)
        return sense ? T : t;
    if (t->k != K_UNION) {
        if (sense)
            return tsub(k, t, T) ? t : tsub(k, T, t) || toverlap(k, t, T) ? T : TY_NEVER;
        return tsub(k, t, T) ? TY_NEVER : t;
    }
    v = (Ty **)karena(k, t->u.set.n * sizeof(Ty *));
    for (i = 0; i < t->u.set.n; i++) {
        Ty *m = t->u.set.v[i];
        if (sense) {
            if (tsub(k, m, T))
                v[n++] = m;
            else if (tsub(k, T, m))
                v[n++] = T;
            else if (toverlap(k, m, T) && T->k != K_TABLEANY && T->k != K_FUNCANY)
                v[n++] = m;
        } else if (!tsub(k, m, T)) {
            v[n++] = m;
        }
    }
    return tunion(k, v, n);
}

static int isnil(const tkc_Node *e)
{
    return e->kind == TKC_ENIL;
}

/* type(x) / typeof(x) */
static const tkc_Node *typecall(const tkc_Node *e)
{
    const tkc_ECall *c;
    const tkc_EName *n;
    if (e->kind != TKC_ECALL)
        return NULL;
    c = CAS(tkc_ECall, e);
    if (c->n != 1 || c->fn->kind != TKC_ENAME || c->fn->res != TKC_RGLOBAL)
        return NULL;
    n = CAS(tkc_EName, c->fn);
    if (strcmp(n->name->data, "type") != 0 && strcmp(n->name->data, "typeName") != 0)
        return NULL;
    return c->args[0];
}

/* The literal type of a string or Boolean literal node, or NULL. */
static Ty *literalty(K *k, const tkc_Node *e)
{
    if (e->kind == TKC_ESTRING) {
        const tkc_EString *x = CAS(tkc_EString, e);
        return tsingle(k, natom(k, x->s), 0);
    }
    if (e->kind == TKC_ETRUE || e->kind == TKC_EFALSE) return tsingle(k, NULL, e->kind == TKC_ETRUE);
    return NULL;
}

/* x.tag == literal over a union of table shapes: keep the members whose tag
   can (eq) or need not (otherwise) equal the literal. NULL when nothing is known. */
static Ty *tagnarrow(K *k, Ty *t, Atom *tag, Ty *lit, int eq)
{
    uint32_t i, n = 0;
    Ty **v;
    int changed = 0;
    t = tresolve(k, t);
    if (t->k != K_UNION) return NULL;
    v = (Ty **)karena(k, t->u.set.n * sizeof(Ty *));
    for (i = 0; i < t->u.set.n; i++) {
        Ty *m = tresolve(k, t->u.set.v[i]);
        Field *f = m->k == K_TABLE ? sfield(m->u.tab, tag) : NULL;
        Ty *ft = f ? tresolve(k, f->t) : NULL;
        int keep = 1;
        kwork(k, KWORK_AST, 1);
        if (ft && ft->k == K_SINGLE)
            keep = eq ? toverlap(k, ft, lit) : !tsub(k, ft, lit);
        else if (ft && ft->k == K_UNION && eq)
            keep = toverlap(k, ft, lit);
        if (keep) v[n++] = t->u.set.v[i];
        else changed = 1;
    }
    return changed ? tunion(k, v, n) : NULL;
}

/* ---- Predicate helpers (docs/toolchain/check.md). ---- */

/* A parameter of f that its body never rebinds. */
static int predicateparam(const tkc_Node *e, const tkc_Func *f)
{
    const tkc_Local *l;
    if (e->kind != TKC_ENAME || e->res == TKC_RGLOBAL) return 0;
    l = CAS(tkc_EName, e)->local;
    return l && l->func == f && (l->flags & TKC_LF_PARAM) && !(l->flags & (TKC_LF_ASSIGNED | TKC_LF_SELF));
}

static int isliteral(const tkc_Node *e)
{
    return e->kind == TKC_ESTRING || e->kind == TKC_ETRUE || e->kind == TKC_EFALSE;
}

/* Only narrowing forms over f's parameters: no call, read or write that could
   run code (type()/typeof() excepted). */
static int predicateform(K *k, const tkc_Node *e, const tkc_Func *f, int local, unsigned depth)
{
    kwork(k, KWORK_AST, 1);
    if (depth > 32) return 0;
    switch (e->kind) {
    case TKC_EPAREN:
        return !(e->flags & TKC_NF_CAST) && predicateform(k, CAS(tkc_EUnary, e)->e, f, local, depth + 1);
    case TKC_EUNARY:
        return e->op == TKC_UNOT && predicateform(k, CAS(tkc_EUnary, e)->e, f, local, depth + 1);
    case TKC_ENAME:
        return predicateparam(e, f);
    case TKC_EIS: /* type paths resolve in the caller's file */
        return local && predicateparam(CAS(tkc_EIs, e)->e, f);
    case TKC_EBINARY: {
        const tkc_EBinary *b = CAS(tkc_EBinary, e);
        const tkc_Node *x, *y;
        if (b->h.op == TKC_BAND || b->h.op == TKC_BOR)
            return predicateform(k, b->l, f, local, depth + 1) && predicateform(k, b->r, f, local, depth + 1);
        if (b->h.op != TKC_BEQ && b->h.op != TKC_BNE) return 0;
        x = b->l; y = b->r;
        if (isnil(x) || isliteral(x)) { x = b->r; y = b->l; }
        if (isnil(y) || isliteral(y)) return predicateparam(x, f);
        if (y->kind != TKC_ESTRING) return 0;
        return typecall(x) && predicateparam(typecall(x), f);
    }
    default:
        return 0;
    }
}

/* The condition a resolved source helper returns, when the call can apply
   it to the caller's stable arguments; NULL otherwise. */
static const tkc_Node *predicateof(K *k, const tkc_ECall *c)
{
    SummaryEdge *edge = (SummaryEdge *)pget(&k->summarycalls, &c->h);
    const Summary *s;
    const tkc_Func *f;
    const tkc_EList *body;
    const tkc_Node *ret;
    uint32_t i;
    if (!edge || edge->receiver || edge->constructor || edge->reversed || edge->issetter ||
        edge->dependencyonly || edge->taskusage) return NULL;
    s = edge->callee;
    f = s ? s->decl : NULL;
    if (!f || !s->solved || s->writes || s->invocations || (f->flags & TKC_FF_ASYNC) || !f->body ||
        f->body->kind != TKC_SBLOCK || c->n > f->nparams) return NULL;
    for (i = 0; i < c->n; i++) {
        kwork(k, KWORK_AST, 1);
        if (edge->nargument <= i || edge->actuals[i] != c->args[i]) return NULL;
        /* Every argument is stable, so no argument evaluation intervenes. */
        if (!isnil(c->args[i]) && !isliteral(c->args[i]) && !narrowable(k, c->args[i])) return NULL;
    }
    body = CAS(tkc_EList, f->body);
    if (body->n != 1 || body->items[0]->kind != TKC_SRETURN) return NULL;
    ret = body->items[0];
    if (CAS(tkc_EList, ret)->n != 1) return NULL;
    ret = CAS(tkc_EList, ret)->items[0];
    for (i = c->n; i < f->nparams; i++)
        if (f->params[i].b.local && (f->params[i].b.local->flags & TKC_LF_CAPTURED)) return NULL;
    return predicateform(k, ret, f, s->file == k->cur, 0) ? ret : NULL;
}

/* Inside an applied predicate, a parameter reads the caller's argument. */
static const tkc_Node *substnode(K *k, const tkc_Node *e)
{
    uint32_t i;
    if (!k->substfn || !e || e->kind != TKC_ENAME || !predicateparam(e, k->substfn)) return e;
    for (i = 0; i < k->substfn->nparams; i++)
        if (k->substfn->params[i].b.local == CAS(tkc_EName, e)->local)
            return i < k->substcall->n ? k->substcall->args[i] : NULL;
    return NULL;
}

static void narrowinner(K *k, const tkc_Node *e, int sense);
static uint32_t nodestart(const tkc_Node *e);

/* Facts pushed while narrowing keep their cause for explain; an applied
   predicate's facts stay caused by its call. */
static void narrow(K *k, const tkc_Node *e, int sense)
{
    File *file = k->narrowfile;
    uint32_t pos = k->narrowpos;
    const tkc_Node *at = substnode(k, e);
    if (at && !k->substfn) { k->narrowfile = k->cur; k->narrowpos = nodestart(at) < at->pos ? nodestart(at) : at->pos; }
    narrowinner(k, e, sense);
    k->narrowfile = file;
    k->narrowpos = pos;
}

static void narrowinner(K *k, const tkc_Node *e, int sense)
{
    e = substnode(k, e);
    if (!e) return;
    if (!k->substfn) k->cause = e->pos; /* an applied predicate's facts stay caused by its call */
    switch (e->kind) {
    case TKC_EPAREN:
        if (!(e->flags & TKC_NF_CAST))
            narrow(k, CAS(tkc_EUnary, e)->e, sense);
        return;
    case TKC_EUNARY:
        if (e->op == TKC_UNOT)
            narrow(k, CAS(tkc_EUnary, e)->e, !sense);
        return;
    case TKC_EBINARY: {
        const tkc_EBinary *b = CAS(tkc_EBinary, e);
        switch (b->h.op) {
        case TKC_BAND:
            if (sense) {
                narrow(k, b->l, 1);
                narrow(k, b->r, 1);
            }
            return;
        case TKC_BOR:
            if (!sense) {
                narrow(k, b->l, 0);
                narrow(k, b->r, 0);
            }
            return;
        case TKC_BEQ: case TKC_BNE: {
            const tkc_Node *x = NULL, *tc;
            int eq = (b->h.op == TKC_BEQ) == sense;
            if (isnil(b->r))
                x = b->l;
            else if (isnil(b->l))
                x = b->r;
            if (x) x = substnode(k, x);
            if (x && narrowable(k, x)) {
                Ty *t = narrowtype(k, x);
                narrowto(k, x, eq ? (tmaynil(k, t) || tisany(t) ? TY_NIL : t) : tnonnil(k, t));
                return;
            }
            /* type(x) == "string" */
            tc = typecall(b->l);
            x = b->r;
            if (!tc) {
                tc = typecall(b->r);
                x = b->l;
            }
            tc = substnode(k, tc);
            if (tc && x->kind == TKC_ESTRING && narrowable(k, tc)) {
                Ty *T = typenamed(CAS(tkc_EString, x)->s->data);
                if (T)
                    narrowto(k, tc, refine(k, narrowtype(k, tc), T, eq));
                return;
            }
            /* x.tag == literal: a discriminated union of table shapes */
            {
                const tkc_Node *field = b->l, *lit = b->r;
                Ty *L;
                if (field->kind != TKC_EFIELD) { field = b->r; lit = b->l; }
                if (field->kind == TKC_EFIELD && !(field->flags & TKC_NF_OPT) && (L = literalty(k, lit)) &&
                    narrowable(k, CAS(tkc_EField, field)->obj)) {
                    const tkc_Node *obj = CAS(tkc_EField, field)->obj;
                    Atom *tag = natom(k, CAS(tkc_EField, field)->name);
                    Ty *n = tagnarrow(k, narrowtype(k, obj), tag, L, eq);
                    uint32_t before = k->nnar;
                    if (n) {
                        narrowto(k, obj, n);
                        if (k->nnar > before) k->nar[k->nnar - 1].tag = tag;
                    }
                }
            }
            /* x == literal */
            {
                const tkc_Node *lhs = substnode(k, b->l), *rhs = b->r;
                if (isliteral(b->l)) { lhs = substnode(k, b->r); rhs = b->l; }
                if (eq && lhs && isliteral(rhs) && narrowable(k, lhs)) {
                    Ty *t = narrowtype(k, lhs);
                    if (tmaynil(k, t))
                        narrowto(k, lhs, tnonnil(k, t));
                }
            }
            narrownumcmp(k, b, sense);
            return;
        }
        case TKC_BLT: case TKC_BLE: case TKC_BGT: case TKC_BGE:
            narrownumcmp(k, b, sense);
            return;
        default:
            return;
        }
    }
    case TKC_EIS: {
        const tkc_EIs *x = CAS(tkc_EIs, e);
        const tkc_EType *ty = CAS(tkc_EType, x->type);
        const tkc_Node *operand = substnode(k, x->e);
        Ty *T = NULL;
        if (!operand || !narrowable(k, operand))
            return;
        if (ty->h.op)
            T = tagtype(ty->h.op - 1);
        if (T == NULL && ty->path) {
            Class *c = classpath(k, k->cur, ty->path);
            if (c)
                T = c->self;
            else if (ty->path->kind == TKC_ENAME) {
                const char *nm = CAS(tkc_EName, ty->path)->name->data;
                if (strcmp(nm, "Int") == 0)
                    T = TY_INT;
            }
        }
        if (T)
            narrowto(k, operand, refine(k, narrowtype(k, operand), T, sense));
        return;
    }
    case TKC_ECALL: {
        /* A proven predicate helper: apply its returned condition to the
           caller's arguments, in both senses. */
        const tkc_Node *cond;
        const tkc_Func *savedfn = k->substfn;
        const tkc_ECall *savedcall = k->substcall;
        uint32_t cause = k->cause;
        if (k->substfn) return; /* no nested predicates */
        narrowcallensures(k, CAS(tkc_ECall, e), sense);
        cond = predicateof(k, CAS(tkc_ECall, e));
        if (!cond) return;
        k->substfn = ((SummaryEdge *)pget(&k->summarycalls, e))->callee->decl;
        k->substcall = CAS(tkc_ECall, e);
        narrow(k, cond, sense);
        k->substfn = savedfn;
        k->substcall = savedcall;
        k->cause = cause;
        return;
    }
    case TKC_ENAME: case TKC_EFIELD: case TKC_EINDEX:
        if (narrowable(k, e)) {
            Ty *t = narrowtype(k, e);
            narrowto(k, e, sense ? ttruthy(k, t) : t);
        }
        if (sense && e->kind == TKC_ENAME && e->res != TKC_RGLOBAL)
            correlated(k, CAS(tkc_EName, e)->local);
        return;
    default:
        return;
    }
}

/* ---- Decidable contracts (@requires / @ensures) and numeric flow facts. ---- */

static uint8_t flipcmp(uint8_t op)
{
    switch (op) {
    case TKC_BLT: return TKC_BGT;
    case TKC_BLE: return TKC_BGE;
    case TKC_BGT: return TKC_BLT;
    case TKC_BGE: return TKC_BLE;
    default: return op;
    }
}

static uint8_t negcmp(uint8_t op)
{
    switch (op) {
    case TKC_BLT: return TKC_BGE;
    case TKC_BLE: return TKC_BGT;
    case TKC_BGT: return TKC_BLE;
    case TKC_BGE: return TKC_BLT;
    case TKC_BEQ: return TKC_BNE;
    case TKC_BNE: return TKC_BEQ;
    default: return 0;
    }
}

static int cmpimplies(uint8_t have, uint8_t want)
{
    if (have == want) return 1;
    if (have == TKC_BLT && (want == TKC_BLE || want == TKC_BNE)) return 1;
    if (have == TKC_BGT && (want == TKC_BGE || want == TKC_BNE)) return 1;
    if (have == TKC_BEQ && (want == TKC_BLE || want == TKC_BGE)) return 1;
    return 0;
}

static const tkc_Node *strip_parens(const tkc_Node *e)
{
    while (e && e->kind == TKC_EPAREN && !(e->flags & TKC_NF_CAST))
        e = CAS(tkc_EUnary, e)->e;
    return e;
}

static int extractnum(const tkc_Node *e, double *out)
{
    e = strip_parens(e);
    if (!e) return 0;
    if (e->kind == TKC_ENUMBER) { *out = CAS(tkc_ENumber, e)->n; return 1; }
    if (e->kind == TKC_EINTEGER) { *out = (double)CAS(tkc_EInteger, e)->i; return 1; }
    if (e->kind == TKC_EUNARY && e->op == TKC_UNEG) {
        double v;
        if (extractnum(CAS(tkc_EUnary, e)->e, &v)) { *out = -v; return 1; }
    }
    return 0;
}

static const tkc_Local *extractlocal(const tkc_Node *e)
{
    e = strip_parens(e);
    if (e && e->kind == TKC_ENAME && e->res != TKC_RGLOBAL)
        return CAS(tkc_EName, e)->local;
    return NULL;
}

static const tkc_Local *extractcount(const tkc_Node *e)
{
    const tkc_ECall *c;
    const tkc_EField *fl;
    e = strip_parens(e);
    if (!e || e->kind != TKC_ECALL) return NULL;
    c = CAS(tkc_ECall, e);
    if (c->n != 0 || !c->fn || c->fn->kind != TKC_EFIELD) return NULL;
    fl = CAS(tkc_EField, c->fn);
    if (!fl->name || strcmp(fl->name->data, "count") != 0) return NULL;
    return extractlocal(fl->obj);
}

static int numfactalive(K *k, const Narrow *n)
{
    const Mutation *m;
    if (!n->numop || !n->l) return 0;
    if (!outerfact(k, n->l)) return 0;
    if (n->numrhs != NF_CONST && n->rhs && !outerfact(k, n->rhs)) return 0;
    for (m = k->mutations; m; m = m->next) {
        if (m->serial <= n->mutation) break;
        if (!m->path) continue;
        if (!m->path->depth && m->path->root == n->l) return 0;
        if (n->numrhs == NF_LOCAL && n->rhs && !m->path->depth && m->path->root == n->rhs) return 0;
        if (n->numrhs == NF_COUNT && n->rhs && m->path->root == n->rhs) return 0;
    }
    return 1;
}

static void numpush(K *k, const tkc_Local *l, uint8_t op, uint8_t rhskind, double numval, const tkc_Local *rhs)
{
    Narrow *n;
    if (!l || !op) return;
    if (k->nnar == k->capnar) {
        uint32_t cap = k->capnar ? k->capnar * 2 : 64;
        Narrow *p = (Narrow *)krealloc(k, k->nar, cap * sizeof *p);
        kowner(k, p, NULL, 0);
        k->nar = p;
        k->capnar = cap;
    }
    n = &k->nar[k->nnar++];
    memset(n, 0, sizeof *n);
    n->l = l;
    n->mutation = k->mutationserial;
    n->numop = op;
    n->numrhs = rhskind;
    n->provenance = k->narrowprov ? k->narrowprov : FACT_PROVEN;
    n->numval = numval;
    n->rhs = rhs;
    n->causefile = k->narrowfile;
    n->cause = k->narrowpos;
}

static void numpush_expr(K *k, const tkc_Local *l, uint8_t op, const tkc_Node *rhs)
{
    double v;
    const tkc_Local *rl;
    if (!l || !op || !rhs) return;
    if (extractnum(rhs, &v)) {
        numpush(k, l, op, NF_CONST, v, NULL);
    } else if ((rl = extractlocal(rhs)) != NULL) {
        numpush(k, l, op, NF_LOCAL, 0, rl);
    } else if ((rl = extractcount(rhs)) != NULL) {
        numpush(k, l, op, NF_COUNT, 0, rl);
    }
}

static void narrownumcmp(K *k, const tkc_EBinary *b, int sense)
{
    uint8_t op = sense ? b->h.op : negcmp(b->h.op);
    const tkc_Node *l = substnode(k, b->l), *r = substnode(k, b->r);
    const tkc_Local *ll, *rl;
    if (!op || !l || !r) return;
    ll = extractlocal(l);
    rl = extractlocal(r);
    if (ll) {
        numpush_expr(k, ll, op, r);
    } else if (rl) {
        numpush_expr(k, rl, flipcmp(op), l);
    }
}

typedef struct Interval {
    int haslo, hashi, lostrict, histrict;
    double lo, hi;
} Interval;

static void tighten_lo(Interval *iv, double v, int strict)
{
    if (!iv->haslo || v > iv->lo || (v == iv->lo && strict && !iv->lostrict)) {
        iv->haslo = 1;
        iv->lo = v;
        iv->lostrict = strict;
    }
}

static void tighten_hi(Interval *iv, double v, int strict)
{
    if (!iv->hashi || v < iv->hi || (v == iv->hi && strict && !iv->histrict)) {
        iv->hashi = 1;
        iv->hi = v;
        iv->histrict = strict;
    }
}

static Fn *callfnof(K *k, const tkc_ECall *c);

static Interval evalinterval(K *k, const tkc_Node *e, int depth)
{
    Interval iv;
    double v;
    const tkc_Local *l;
    memset(&iv, 0, sizeof iv);
    if (!e || depth > 8) return iv;
    e = strip_parens(e);
    if (extractnum(e, &v)) {
        iv.haslo = iv.hashi = 1;
        iv.lo = iv.hi = v;
        return iv;
    }
    if ((l = extractlocal(e)) != NULL) {
        uint32_t i;
        for (i = k->nnar; i-- > 0;) {
            const Narrow *n = &k->nar[i];
            if (!numfactalive(k, n)) continue;
            if (n->l == l && n->numrhs == NF_CONST) {
                switch (n->numop) {
                case TKC_BGT: tighten_lo(&iv, n->numval, 1); break;
                case TKC_BGE: tighten_lo(&iv, n->numval, 0); break;
                case TKC_BLT: tighten_hi(&iv, n->numval, 1); break;
                case TKC_BLE: tighten_hi(&iv, n->numval, 0); break;
                case TKC_BEQ: tighten_lo(&iv, n->numval, 0); tighten_hi(&iv, n->numval, 0); break;
                default: break;
                }
            } else if (n->l == l && n->numrhs == NF_LOCAL && n->rhs && n->rhs != l && depth < 4) {
                tkc_EName ref;
                Interval rv;
                memset(&ref, 0, sizeof ref);
                ref.h.kind = TKC_ENAME;
                ref.h.res = TKC_RLOCAL;
                ref.local = (tkc_Local *)(uintptr_t)n->rhs;
                rv = evalinterval(k, &ref.h, depth + 1);
                if (n->numop == TKC_BGT && rv.haslo) tighten_lo(&iv, rv.lo, 1);
                if (n->numop == TKC_BGE && rv.haslo) tighten_lo(&iv, rv.lo, rv.lostrict);
                if (n->numop == TKC_BLT && rv.hashi) tighten_hi(&iv, rv.hi, 1);
                if (n->numop == TKC_BLE && rv.hashi) tighten_hi(&iv, rv.hi, rv.histrict);
                if (n->numop == TKC_BEQ) {
                    if (rv.haslo) tighten_lo(&iv, rv.lo, rv.lostrict);
                    if (rv.hashi) tighten_hi(&iv, rv.hi, rv.histrict);
                }
            } else if (n->numrhs == NF_LOCAL && n->rhs == l && n->l != l && depth < 4) {
                tkc_EName ref;
                Interval lv;
                uint8_t fop = flipcmp(n->numop);
                memset(&ref, 0, sizeof ref);
                ref.h.kind = TKC_ENAME;
                ref.h.res = TKC_RLOCAL;
                ref.local = (tkc_Local *)(uintptr_t)n->l;
                lv = evalinterval(k, &ref.h, depth + 1);
                if (fop == TKC_BGT && lv.haslo) tighten_lo(&iv, lv.lo, 1);
                if (fop == TKC_BGE && lv.haslo) tighten_lo(&iv, lv.lo, lv.lostrict);
                if (fop == TKC_BLT && lv.hashi) tighten_hi(&iv, lv.hi, 1);
                if (fop == TKC_BLE && lv.hashi) tighten_hi(&iv, lv.hi, lv.histrict);
                if (fop == TKC_BEQ) {
                    if (lv.haslo) tighten_lo(&iv, lv.lo, lv.lostrict);
                    if (lv.hashi) tighten_hi(&iv, lv.hi, lv.histrict);
                }
            }
        }
        return iv;
    }
    if (extractcount(e) != NULL) {
        tighten_lo(&iv, 0.0, 0);
        return iv;
    }
    if (e->kind == TKC_ECALL && depth < 4) {
        const tkc_ECall *c = CAS(tkc_ECall, e);
        Fn *cf = callfnof(k, c);
        if (cf && cf->contracts) {
            uint32_t ci;
            int off = (c->h.res == TKC_CMETHOD && cf->method) ? 1 : 0;
            parsecontracts(k, cf);
            for (ci = 0; ci < cf->nclause; ci++) {
                const ContractClause *cl = &cf->clauses[ci];
                const ContractPred *p = &cl->pred;
                Interval rv;
                if (!cl->is_ensures || cl->has_implies || p->kind != CP_CMP || p->lhs.kind != CT_RESULT) continue;
                memset(&rv, 0, sizeof rv);
                if (p->rhs.kind == CT_NUM) {
                    rv.haslo = rv.hashi = 1;
                    rv.lo = rv.hi = p->rhs.num;
                } else if (p->rhs.kind == CT_PARAM && p->rhs.idx >= (uint16_t)off &&
                           (uint32_t)(p->rhs.idx - off) < c->n) {
                    rv = evalinterval(k, c->args[p->rhs.idx - off], depth + 1);
                }
                if (p->op == TKC_BGT && rv.haslo) tighten_lo(&iv, rv.lo, 1);
                if (p->op == TKC_BGE && rv.haslo) tighten_lo(&iv, rv.lo, rv.lostrict);
                if (p->op == TKC_BLT && rv.hashi) tighten_hi(&iv, rv.hi, 1);
                if (p->op == TKC_BLE && rv.hashi) tighten_hi(&iv, rv.hi, rv.histrict);
                if (p->op == TKC_BEQ) {
                    if (rv.haslo) tighten_lo(&iv, rv.lo, rv.lostrict);
                    if (rv.hashi) tighten_hi(&iv, rv.hi, rv.histrict);
                }
            }
        }
        return iv;
    }
    if (e->kind == TKC_EUNARY && e->op == TKC_UNEG) {
        Interval a = evalinterval(k, CAS(tkc_EUnary, e)->e, depth + 1);
        if (a.hashi) tighten_lo(&iv, -a.hi, a.histrict);
        if (a.haslo) tighten_hi(&iv, -a.lo, a.lostrict);
        return iv;
    }
    if (e->kind == TKC_EBINARY) {
        const tkc_EBinary *b = CAS(tkc_EBinary, e);
        Interval a = evalinterval(k, b->l, depth + 1);
        Interval r = evalinterval(k, b->r, depth + 1);
        if (b->h.op == TKC_BADD) {
            if (a.haslo && r.haslo) tighten_lo(&iv, a.lo + r.lo, a.lostrict || r.lostrict);
            if (a.hashi && r.hashi) tighten_hi(&iv, a.hi + r.hi, a.histrict || r.histrict);
        } else if (b->h.op == TKC_BSUB) {
            if (a.haslo && r.hashi) tighten_lo(&iv, a.lo - r.hi, a.lostrict || r.histrict);
            if (a.hashi && r.haslo) tighten_hi(&iv, a.hi - r.lo, a.histrict || r.lostrict);
        } else if (b->h.op == TKC_BMUL) {
            const tkc_Local *ll = extractlocal(b->l), *rl = extractlocal(b->r);
            if (ll && rl && ll == rl) {
                tighten_lo(&iv, 0.0, 0);
            } else if (a.haslo && a.hashi && a.lo == a.hi && a.lo >= 0) {
                if (r.haslo) tighten_lo(&iv, a.lo * r.lo, a.lo > 0 ? r.lostrict : 0);
                if (r.hashi) tighten_hi(&iv, a.lo * r.hi, a.lo > 0 ? r.histrict : 0);
            } else if (r.haslo && r.hashi && r.lo == r.hi && r.lo >= 0) {
                if (a.haslo) tighten_lo(&iv, r.lo * a.lo, r.lo > 0 ? a.lostrict : 0);
                if (a.hashi) tighten_hi(&iv, r.lo * a.hi, r.lo > 0 ? a.histrict : 0);
            } else if (a.haslo && r.haslo && a.lo >= 0 && r.lo >= 0) {
                tighten_lo(&iv, a.lo * r.lo, a.lostrict || r.lostrict);
            }
        }
        return iv;
    }
    if (e->kind == TKC_ETERNARY) {
        const tkc_ETernary *t = CAS(tkc_ETernary, e);
        uint32_t mark = k->nnar;
        Interval a, b;
        narrow(k, t->c, 1);
        a = evalinterval(k, t->a, depth + 1);
        k->nnar = mark;
        narrow(k, t->c, 0);
        b = evalinterval(k, t->b, depth + 1);
        k->nnar = mark;
        if (a.haslo && b.haslo) {
            iv.haslo = 1;
            if (a.lo < b.lo) { iv.lo = a.lo; iv.lostrict = a.lostrict; }
            else if (b.lo < a.lo) { iv.lo = b.lo; iv.lostrict = b.lostrict; }
            else { iv.lo = a.lo; iv.lostrict = a.lostrict && b.lostrict; }
        }
        if (a.hashi && b.hashi) {
            iv.hashi = 1;
            if (a.hi > b.hi) { iv.hi = a.hi; iv.histrict = a.histrict; }
            else if (b.hi > a.hi) { iv.hi = b.hi; iv.histrict = b.histrict; }
            else { iv.hi = a.hi; iv.histrict = a.histrict && b.histrict; }
        }
        return iv;
    }
    return iv;
}

static int prove_rel_local(K *k, uint8_t op, const tkc_Local *ll, uint8_t rhskind, double numval, const tkc_Local *rl)
{
    uint32_t i;
    if (!ll || !op) return 0;
    if (rhskind == NF_LOCAL && ll == rl)
        return op == TKC_BLE || op == TKC_BGE || op == TKC_BEQ;
    for (i = k->nnar; i-- > 0;) {
        const Narrow *n = &k->nar[i];
        if (!numfactalive(k, n)) continue;
        if (n->l == ll && n->numrhs == rhskind) {
            if (rhskind == NF_CONST && n->numval == numval && cmpimplies(n->numop, op)) return 1;
            if (rhskind != NF_CONST && n->rhs == rl && cmpimplies(n->numop, op)) return 1;
        }
        if (rhskind == NF_LOCAL && n->l == rl && n->numrhs == NF_LOCAL && n->rhs == ll) {
            if (cmpimplies(flipcmp(n->numop), op)) return 1;
        }
    }
    /* One-step transitivity: ll <op1> mid && mid <op2> rl */
    if (rhskind != NF_CONST) {
        for (i = k->nnar; i-- > 0;) {
            const Narrow *n = &k->nar[i];
            uint32_t j;
            if (!numfactalive(k, n) || n->l != ll || n->numrhs != NF_LOCAL || !n->rhs || n->rhs == ll) continue;
            if (n->numop != TKC_BLT && n->numop != TKC_BLE && n->numop != TKC_BGT && n->numop != TKC_BGE && n->numop != TKC_BEQ)
                continue;
            for (j = k->nnar; j-- > 0;) {
                const Narrow *m = &k->nar[j];
                if (!numfactalive(k, m) || m->l != n->rhs || m->numrhs != rhskind || m->rhs != rl) continue;
                if ((n->numop == TKC_BLT || n->numop == TKC_BLE || n->numop == TKC_BEQ) &&
                    (m->numop == TKC_BLT || m->numop == TKC_BLE || m->numop == TKC_BEQ)) {
                    uint8_t res = (n->numop == TKC_BLT || m->numop == TKC_BLT) ? TKC_BLT
                                  : (n->numop == TKC_BEQ && m->numop == TKC_BEQ) ? TKC_BEQ : TKC_BLE;
                    if (cmpimplies(res, op)) return 1;
                }
                if ((n->numop == TKC_BGT || n->numop == TKC_BGE || n->numop == TKC_BEQ) &&
                    (m->numop == TKC_BGT || m->numop == TKC_BGE || m->numop == TKC_BEQ)) {
                    uint8_t res = (n->numop == TKC_BGT || m->numop == TKC_BGT) ? TKC_BGT
                                  : (n->numop == TKC_BEQ && m->numop == TKC_BEQ) ? TKC_BEQ : TKC_BGE;
                    if (cmpimplies(res, op)) return 1;
                }
            }
        }
    }
    return 0;
}

static int prove_cmp(K *k, uint8_t op, const tkc_Node *lhs, const tkc_Node *rhs)
{
    Interval a, b;
    const tkc_Local *ll, *rl, *lc, *rc;
    double v;
    if (!lhs || !rhs || !op) return 0;
    lhs = strip_parens(lhs);
    rhs = strip_parens(rhs);
    ll = extractlocal(lhs);
    rl = extractlocal(rhs);
    lc = extractcount(lhs);
    rc = extractcount(rhs);
    if (lc && rc && lc == rc && (op == TKC_BLE || op == TKC_BGE || op == TKC_BEQ)) return 1;
    if (ll && rl && prove_rel_local(k, op, ll, NF_LOCAL, 0, rl)) return 1;
    if (ll && rc && prove_rel_local(k, op, ll, NF_COUNT, 0, rc)) return 1;
    if (ll && extractnum(rhs, &v) && prove_rel_local(k, op, ll, NF_CONST, v, NULL)) return 1;
    if (rl && extractnum(lhs, &v) && prove_rel_local(k, flipcmp(op), rl, NF_CONST, v, NULL)) return 1;
    /* Algebraic offset: (x + k) vs x or (x - k) vs x */
    if (lhs->kind == TKC_EBINARY && rl) {
        const tkc_EBinary *eb = CAS(tkc_EBinary, lhs);
        const tkc_Local *bl = extractlocal(eb->l);
        if (bl && bl == rl && (eb->h.op == TKC_BADD || eb->h.op == TKC_BSUB)) {
            Interval off = evalinterval(k, eb->r, 0);
            if (eb->h.op == TKC_BADD && off.haslo && (off.lo > 0 || (off.lo == 0 && off.lostrict))) {
                if (cmpimplies(TKC_BGT, op)) return 1;
            }
            if (eb->h.op == TKC_BADD && off.haslo && off.lo >= 0) {
                if (cmpimplies(TKC_BGE, op)) return 1;
            }
            if (eb->h.op == TKC_BSUB && off.haslo && (off.lo > 0 || (off.lo == 0 && off.lostrict))) {
                if (cmpimplies(TKC_BLT, op)) return 1;
            }
            if (eb->h.op == TKC_BSUB && off.haslo && off.lo >= 0) {
                if (cmpimplies(TKC_BLE, op)) return 1;
            }
        }
    }
    a = evalinterval(k, lhs, 0);
    b = evalinterval(k, rhs, 0);
    switch (op) {
    case TKC_BLT:
        return a.hashi && b.haslo && (a.hi < b.lo || (a.hi == b.lo && (a.histrict || b.lostrict)));
    case TKC_BLE:
        return a.hashi && b.haslo && a.hi <= b.lo;
    case TKC_BGT:
        return a.haslo && b.hashi && (a.lo > b.hi || (a.lo == b.hi && (a.lostrict || b.histrict)));
    case TKC_BGE:
        return a.haslo && b.hashi && a.lo >= b.hi;
    case TKC_BEQ:
        return a.haslo && a.hashi && b.haslo && b.hashi &&
               !a.lostrict && !a.histrict && !b.lostrict && !b.histrict &&
               a.lo == a.hi && b.lo == b.hi && a.lo == b.lo;
    case TKC_BNE:
        if (a.hashi && b.haslo && (a.hi < b.lo || (a.hi == b.lo && (a.histrict || b.lostrict)))) return 1;
        if (a.haslo && b.hashi && (a.lo > b.hi || (a.lo == b.hi && (a.lostrict || b.histrict)))) return 1;
        return 0;
    default:
        return 0;
    }
}

/* ---- Contract parsing (decidable subset, E1175 on unsupported forms). ---- */

static int findparamindex(const Fn *fn, const char *name)
{
    uint32_t i;
    if (fn->declfunc) {
        uint32_t skip = ((fn->declfunc->flags & TKC_FF_INIT) && !fn->method && fn->declfunc->nparams > 0 &&
                         fn->declfunc->params[0].b.name && strcmp(fn->declfunc->params[0].b.name->data, "self") == 0) ? 1 : 0;
        for (i = skip; i < fn->declfunc->nparams; i++)
            if (fn->declfunc->params[i].b.name && strcmp(fn->declfunc->params[i].b.name->data, name) == 0)
                return (int)(i - skip);
    }
    if (fn->labels) {
        for (i = 0; i < fn->par.n; i++)
            if (fn->labels[i] && strcmp(fn->labels[i]->s, name) == 0)
                return (int)i;
    }
    return -1;
}

static int parsecterm(const Fn *fn, const tkc_Node *e, int is_ensures, ContractTerm *out)
{
    double v;
    int idx;
    memset(out, 0, sizeof *out);
    e = strip_parens(e);
    if (!e) return 0;
    if (extractnum(e, &v)) {
        out->kind = CT_NUM;
        out->num = v;
        return 1;
    }
    if (e->kind == TKC_ETRUE || e->kind == TKC_EFALSE) {
        out->kind = CT_BOOL;
        out->bval = e->kind == TKC_ETRUE;
        return 1;
    }
    if (e->kind == TKC_ENAME) {
        const char *nm = CAS(tkc_EName, e)->name->data;
        if (strcmp(nm, "result") == 0) {
            if (!is_ensures) return 0;
            out->kind = CT_RESULT;
            return 1;
        }
        idx = findparamindex(fn, nm);
        if (idx >= 0) {
            out->kind = CT_PARAM;
            out->idx = (uint16_t)idx;
            return 1;
        }
        return 0;
    }
    if (e->kind == TKC_ECALL) {
        const tkc_ECall *c = CAS(tkc_ECall, e);
        if (c->n == 0 && c->fn && c->fn->kind == TKC_EFIELD) {
            const tkc_EField *fl = CAS(tkc_EField, c->fn);
            if (fl->name && strcmp(fl->name->data, "count") == 0 && fl->obj && fl->obj->kind == TKC_ENAME) {
                const char *nm = CAS(tkc_EName, fl->obj)->name->data;
                idx = findparamindex(fn, nm);
                if (idx >= 0) {
                    out->kind = CT_COUNT;
                    out->idx = (uint16_t)idx;
                    return 1;
                }
            }
        }
    }
    return 0;
}

static Ty *resolvecistype(K *k, File *f, const tkc_EType *ty)
{
    if (ty->h.op)
        return tagtype(ty->h.op - 1);
    if (ty->path) {
        Class *c = classpath(k, f, ty->path);
        if (c) return c->self;
        if (ty->path->kind == TKC_ENAME) {
            const char *nm = CAS(tkc_EName, ty->path)->name->data;
            if (strcmp(nm, "Int") == 0) return TY_INT;
            if (strcmp(nm, "Double") == 0) return TY_NUMBER;
            if (strcmp(nm, "String") == 0) return TY_STRING;
            if (strcmp(nm, "Bool") == 0) return TY_BOOL;
            {
                TypeDef *td = findtype(k, f, atom(k, nm, strlen(nm)));
                if (td && td->t) return td->t;
            }
        }
    }
    return NULL;
}

static int parsecpred(K *k, File *f, const Fn *fn, const tkc_Node *e, int is_ensures, ContractPred *out)
{
    memset(out, 0, sizeof *out);
    e = strip_parens(e);
    if (!e) return 0;
    if (e->kind == TKC_EIS) {
        const tkc_EIs *x = CAS(tkc_EIs, e);
        Ty *T = resolvecistype(k, f, CAS(tkc_EType, x->type));
        if (!T || !parsecterm(fn, x->e, is_ensures, &out->lhs)) return 0;
        if (out->lhs.kind != CT_PARAM && out->lhs.kind != CT_RESULT) return 0;
        out->kind = CP_ISTYPE;
        out->ty = T;
        return 1;
    }
    if (e->kind == TKC_EBINARY) {
        const tkc_EBinary *b = CAS(tkc_EBinary, e);
        if (b->h.op == TKC_BEQ || b->h.op == TKC_BNE) {
            const tkc_Node *x = NULL;
            if (isnil(b->r)) x = b->l;
            else if (isnil(b->l)) x = b->r;
            if (x) {
                if (!parsecterm(fn, x, is_ensures, &out->lhs)) return 0;
                if (out->lhs.kind != CT_PARAM && out->lhs.kind != CT_RESULT) return 0;
                out->kind = b->h.op == TKC_BNE ? CP_NONNIL : CP_ISNIL;
                return 1;
            }
        }
        if (b->h.op == TKC_BLT || b->h.op == TKC_BLE || b->h.op == TKC_BGT ||
            b->h.op == TKC_BGE || b->h.op == TKC_BEQ || b->h.op == TKC_BNE) {
            if (!parsecterm(fn, b->l, is_ensures, &out->lhs) ||
                !parsecterm(fn, b->r, is_ensures, &out->rhs))
                return 0;
            out->kind = CP_CMP;
            out->op = b->h.op;
            return 1;
        }
        return 0;
    }
    if (e->kind == TKC_EUNARY && e->op == TKC_UNOT) {
        if (parsecterm(fn, CAS(tkc_EUnary, e)->e, is_ensures, &out->lhs) &&
            (out->lhs.kind == CT_PARAM || out->lhs.kind == CT_RESULT)) {
            out->kind = CP_CMP;
            out->op = TKC_BEQ;
            out->rhs.kind = CT_BOOL;
            out->rhs.bval = 0;
            return 1;
        }
        return 0;
    }
    if (parsecterm(fn, e, is_ensures, &out->lhs) &&
        (out->lhs.kind == CT_PARAM || out->lhs.kind == CT_RESULT)) {
        out->kind = CP_CMP;
        out->op = TKC_BEQ;
        out->rhs.kind = CT_BOOL;
        out->rhs.bval = 1;
        return 1;
    }
    return 0;
}

static void addclause(K *k, File *f, Fn *fn, const ContractClause *cl)
{
    File *saved = k->cur;
    ContractClause *nv;
    k->cur = f;
    nv = (ContractClause *)karena(k, (fn->nclause + 1) * sizeof(ContractClause));
    if (fn->nclause)
        if (fn->nclause) memcpy(nv, fn->clauses, fn->nclause * sizeof(ContractClause));
    nv[fn->nclause++] = *cl;
    fn->clauses = nv;
    k->cur = saved;
}

static int parseconj(K *k, File *f, Fn *fn, const tkc_Node *e, int is_ensures, int has_implies,
                     const ContractPred *cond, uint32_t pos)
{
    ContractClause cl;
    e = strip_parens(e);
    if (!e) return 0;
    if (e->kind == TKC_EBINARY && e->op == TKC_BAND) {
        const tkc_EBinary *b = CAS(tkc_EBinary, e);
        return parseconj(k, f, fn, b->l, is_ensures, has_implies, cond, pos) &&
               parseconj(k, f, fn, b->r, is_ensures, has_implies, cond, pos);
    }
    memset(&cl, 0, sizeof cl);
    cl.is_ensures = (uint8_t)is_ensures;
    cl.has_implies = (uint8_t)has_implies;
    cl.pos = pos;
    if (has_implies && cond) cl.cond = *cond;
    if (!parsecpred(k, f, fn, e, is_ensures, &cl.pred))
        return 0;
    addclause(k, f, fn, &cl);
    return 1;
}

static void parsecontracts(K *k, Fn *fn)
{
    const tkc_Attr *a;
    File *f;
    if (!fn || !fn->contracts || fn->clausesparsed) return;
    fn->clausesparsed = 1;
    f = fn->declfile ? fn->declfile : k->cur;
    for (a = fn->contracts; a; a = a->next) {
        if (a->kind != TKC_AK_REQUIRES && a->kind != TKC_AK_ENSURES) continue;
        if (a->kind == TKC_AK_REQUIRES) {
            if (a->rhs || !parseconj(k, f, fn, a->cond, 0, 0, NULL, a->pos)) {
                if (!k->quiet)
                    kerrorin(k, E1175, f, a->pos,
                             "unsupported '@requires' expression; use nullability, 'is T', numeric bounds, or '&&'");
            }
        } else {
            if (a->rhs) {
                ContractPred cond;
                if (!parsecpred(k, f, fn, a->cond, 1, &cond) ||
                    !parseconj(k, f, fn, a->rhs, 1, 1, &cond, a->pos)) {
                    if (!k->quiet)
                        kerrorin(k, E1175, f, a->pos,
                                 "unsupported '@ensures' implication; use e.g. 'result == true => x != nil'");
                }
            } else {
                if (!parseconj(k, f, fn, a->cond, 1, 0, NULL, a->pos)) {
                    if (!k->quiet)
                        kerrorin(k, E1175, f, a->pos,
                                 "unsupported '@ensures' expression; use nullability, 'is T', numeric bounds, '&&', or '=>'");
                }
            }
        }
    }
}

/* ---- Contract seeding on entry, return verification, call-site verification & narrowing. ---- */

static void seedrequires(K *k, const tkc_Func *f, Fn *sig)
{
    uint32_t i;
    uint8_t savedprov = k->narrowprov;
    File *savedfile = k->narrowfile;
    uint32_t savedpos = k->narrowpos;
    parsecontracts(k, sig);
    k->narrowprov = FACT_CONTRACT;
    for (i = 0; i < sig->nclause; i++) {
        const ContractClause *cl = &sig->clauses[i];
        const ContractPred *p = &cl->pred;
        const tkc_Local *ll = NULL, *rl = NULL;
        uint32_t skip = ((f->flags & TKC_FF_INIT) && !sig->method && f->nparams > 0 &&
                         f->params[0].b.name && strcmp(f->params[0].b.name->data, "self") == 0) ? 1 : 0;
        if (cl->is_ensures || cl->has_implies) continue;
        k->narrowfile = sig->declfile ? sig->declfile : k->cur;
        k->narrowpos = cl->pos;
        if (p->lhs.kind == CT_PARAM && p->lhs.idx + skip < f->nparams)
            ll = f->params[p->lhs.idx + skip].b.local;
        if (!ll) continue;
        if (p->kind == CP_NONNIL) {
            Ty *t = localty(k, ll);
            if (tmaynil(k, t)) npush(k, ll, NULL, tnonnil(k, t));
        } else if (p->kind == CP_ISNIL) {
            npush(k, ll, NULL, TY_NIL);
        } else if (p->kind == CP_ISTYPE && p->ty) {
            npush(k, ll, NULL, refine(k, localty(k, ll), p->ty, 1));
        } else if (p->kind == CP_CMP) {
            if (p->rhs.kind == CT_NUM) {
                numpush(k, ll, p->op, NF_CONST, p->rhs.num, NULL);
            } else if (p->rhs.kind == CT_PARAM && p->rhs.idx + skip < f->nparams) {
                rl = f->params[p->rhs.idx + skip].b.local;
                if (rl) numpush(k, ll, p->op, NF_LOCAL, 0, rl);
            } else if (p->rhs.kind == CT_COUNT && p->rhs.idx + skip < f->nparams) {
                rl = f->params[p->rhs.idx + skip].b.local;
                if (rl) numpush(k, ll, p->op, NF_COUNT, 0, rl);
            }
        }
    }
    k->narrowprov = savedprov;
    k->narrowfile = savedfile;
    k->narrowpos = savedpos;
}

static const tkc_Node *termnode_body(const tkc_Func *f, const ContractTerm *t, const tkc_Node *ret,
                                     tkc_EName *nbuf, tkc_ENumber *numbuf, tkc_ECall *cbuf, tkc_EField *fbuf,
                                     tkc_EName *objbuf, tkc_Name *cntname)
{
    if (t->kind == CT_RESULT) return ret;
    if (t->kind == CT_NUM) {
        memset(numbuf, 0, sizeof *numbuf);
        numbuf->h.kind = TKC_ENUMBER;
        numbuf->n = t->num;
        return &numbuf->h;
    }
    if (t->kind == CT_PARAM && t->idx < f->nparams && f->params[t->idx].b.local) {
        memset(nbuf, 0, sizeof *nbuf);
        nbuf->h.kind = TKC_ENAME;
        nbuf->h.res = TKC_RLOCAL;
        nbuf->local = f->params[t->idx].b.local;
        return &nbuf->h;
    }
    if (t->kind == CT_COUNT && t->idx < f->nparams && f->params[t->idx].b.local) {
        memset(objbuf, 0, sizeof *objbuf);
        objbuf->h.kind = TKC_ENAME;
        objbuf->h.res = TKC_RLOCAL;
        objbuf->local = f->params[t->idx].b.local;
        memset(fbuf, 0, sizeof *fbuf);
        fbuf->h.kind = TKC_EFIELD;
        fbuf->obj = &objbuf->h;
        fbuf->name = cntname;
        memset(cbuf, 0, sizeof *cbuf);
        cbuf->h.kind = TKC_ECALL;
        cbuf->fn = &fbuf->h;
        return &cbuf->h;
    }
    return NULL;
}

static int checkpred_body(K *k, const tkc_Func *f, const ContractPred *p, const tkc_Node *ret, Ty *retty)
{
    tkc_EName nb1, nb2, ob1, ob2;
    tkc_ENumber num1, num2;
    tkc_ECall cb1, cb2;
    tkc_EField fb1, fb2;
    struct { tkc_Name h; char extra[6]; } cntbuf;
    memset(&cntbuf, 0, sizeof cntbuf);
    memcpy(cntbuf.h.data, "count", 6);
    cntbuf.h.len = 5;
    if (p->kind == CP_NONNIL) {
        Ty *t = NULL;
        if (p->lhs.kind == CT_RESULT) t = retty;
        else if (p->lhs.kind == CT_PARAM && p->lhs.idx < f->nparams && f->params[p->lhs.idx].b.local)
            t = localty(k, f->params[p->lhs.idx].b.local);
        return t && !tmaynil(k, t);
    }
    if (p->kind == CP_ISNIL) {
        Ty *t = NULL;
        if (p->lhs.kind == CT_RESULT) t = retty;
        else if (p->lhs.kind == CT_PARAM && p->lhs.idx < f->nparams && f->params[p->lhs.idx].b.local)
            t = localty(k, f->params[p->lhs.idx].b.local);
        return t && tresolve(k, t)->k == K_NIL;
    }
    if (p->kind == CP_ISTYPE) {
        Ty *t = NULL;
        if (p->lhs.kind == CT_RESULT) t = retty;
        else if (p->lhs.kind == CT_PARAM && p->lhs.idx < f->nparams && f->params[p->lhs.idx].b.local)
            t = localty(k, f->params[p->lhs.idx].b.local);
        return t && p->ty && tsub(k, t, p->ty);
    }
    if (p->kind == CP_CMP) {
        if (p->lhs.kind == CT_RESULT && p->rhs.kind == CT_BOOL && p->op == TKC_BEQ) {
            const tkc_Node *r = strip_parens(ret);
            if (p->rhs.bval) return r && r->kind == TKC_ETRUE;
            return r && r->kind == TKC_EFALSE;
        }
        {
            const tkc_Node *ln = termnode_body(f, &p->lhs, ret, &nb1, &num1, &cb1, &fb1, &ob1, &cntbuf.h);
            const tkc_Node *rn = termnode_body(f, &p->rhs, ret, &nb2, &num2, &cb2, &fb2, &ob2, &cntbuf.h);
            return prove_cmp(k, p->op, ln, rn);
        }
    }
    return 0;
}

static void checkensures(K *k, const tkc_Func *f, Fn *sig, const tkc_EList *l, Ty *retty)
{
    const tkc_Node *ret = l->n > 0 ? l->items[0] : NULL;
    uint32_t i, pos = ret ? ret->pos : l->h.pos;
    parsecontracts(k, sig);
    for (i = 0; i < sig->nclause; i++) {
        const ContractClause *cl = &sig->clauses[i];
        int ok = 0;
        if (!cl->is_ensures) continue;
        if (cl->has_implies) {
            const tkc_Node *r = strip_parens(ret);
            if (cl->cond.kind == CP_CMP && cl->cond.lhs.kind == CT_RESULT && cl->cond.rhs.kind == CT_BOOL &&
                cl->cond.op == TKC_BEQ) {
                int want = cl->cond.rhs.bval;
                if ((want && r && r->kind == TKC_EFALSE) || (!want && r && r->kind == TKC_ETRUE)) {
                    ok = 1;
                } else {
                    uint32_t mark = k->nnar;
                    if (r) narrow(k, r, want);
                    ok = checkpred_body(k, f, &cl->pred, ret, retty);
                    k->nnar = mark;
                }
            } else if (cl->cond.kind == CP_NONNIL && cl->cond.lhs.kind == CT_RESULT) {
                if (r && r->kind == TKC_ENIL) ok = 1;
                else ok = checkpred_body(k, f, &cl->pred, ret, retty);
            } else if (cl->cond.kind == CP_ISNIL && cl->cond.lhs.kind == CT_RESULT) {
                if (retty && !tmaynil(k, retty)) ok = 1;
                else ok = checkpred_body(k, f, &cl->pred, ret, retty);
            } else {
                ok = checkpred_body(k, f, &cl->pred, ret, retty);
            }
        } else {
            ok = checkpred_body(k, f, &cl->pred, ret, retty);
        }
        if (!ok) {
            kerrorrel(k, E1181, pos, sig->declfile ? sig->declfile : k->cur, cl->pos, TKT_RELATED_DECLARED,
                      "cannot prove '@ensures' postcondition of '%s' at this return",
                      f->name ? f->name->data : "this function");
        }
    }
}

static const tkc_Node *argnodefor(const Args *a, const uint32_t *argat, int off, const tkc_ECall *c, uint16_t idx)
{
    if (idx < (uint16_t)off) {
        if (c && c->fn && c->fn->kind == TKC_EFIELD)
            return CAS(tkc_EField, c->fn)->obj;
        return NULL;
    }
    if (argat) {
        uint32_t ai = argat[idx];
        return ai < a->n ? a->v[ai] : NULL;
    }
    return (uint32_t)(idx - off) < a->n ? a->v[idx - off] : NULL;
}

static const tkc_Node *termnode_call(const Args *a, const uint32_t *argat, int off, const tkc_ECall *c,
                                     const ContractTerm *t, tkc_ENumber *numbuf, tkc_ECall *cbuf,
                                     tkc_EField *fbuf, tkc_Name *cntname)
{
    if (t->kind == CT_NUM) {
        memset(numbuf, 0, sizeof *numbuf);
        numbuf->h.kind = TKC_ENUMBER;
        numbuf->n = t->num;
        return &numbuf->h;
    }
    if (t->kind == CT_PARAM)
        return argnodefor(a, argat, off, c, t->idx);
    if (t->kind == CT_COUNT) {
        const tkc_Node *obj = argnodefor(a, argat, off, c, t->idx);
        if (!obj) return NULL;
        memset(fbuf, 0, sizeof *fbuf);
        fbuf->h.kind = TKC_EFIELD;
        fbuf->obj = (tkc_Node *)(uintptr_t)obj;
        fbuf->name = cntname;
        memset(cbuf, 0, sizeof *cbuf);
        cbuf->h.kind = TKC_ECALL;
        cbuf->fn = &fbuf->h;
        return &cbuf->h;
    }
    return NULL;
}

static void checkcallcontracts(K *k, Fn *f, const Args *a, Ty **argt, const uint32_t *argat, int off,
                               uint32_t np, const tkc_ECall *c, TList *ret)
{
    uint32_t i;
    struct { tkc_Name h; char extra[6]; } cntbuf;
    memset(&cntbuf, 0, sizeof cntbuf);
    memcpy(cntbuf.h.data, "count", 6);
    cntbuf.h.len = 5;
    parsecontracts(k, f);
    for (i = 0; i < f->nclause; i++) {
        const ContractClause *cl = &f->clauses[i];
        const ContractPred *p = &cl->pred;
        if (!cl->is_ensures && !cl->has_implies) {
            int ok = 0;
            if (p->kind == CP_NONNIL && p->lhs.kind == CT_PARAM && p->lhs.idx < np && argt[p->lhs.idx]) {
                ok = !tmaynil(k, argt[p->lhs.idx]);
            } else if (p->kind == CP_ISNIL && p->lhs.kind == CT_PARAM && p->lhs.idx < np && argt[p->lhs.idx]) {
                ok = tresolve(k, argt[p->lhs.idx])->k == K_NIL;
            } else if (p->kind == CP_ISTYPE && p->lhs.kind == CT_PARAM && p->lhs.idx < np && argt[p->lhs.idx] && p->ty) {
                ok = tsub(k, argt[p->lhs.idx], p->ty);
            } else if (p->kind == CP_CMP) {
                tkc_ENumber num1, num2;
                tkc_ECall cb1, cb2;
                tkc_EField fb1, fb2;
                const tkc_Node *ln = termnode_call(a, argat, off, c, &p->lhs, &num1, &cb1, &fb1, &cntbuf.h);
                const tkc_Node *rn = termnode_call(a, argat, off, c, &p->rhs, &num2, &cb2, &fb2, &cntbuf.h);
                ok = prove_cmp(k, p->op, ln, rn);
            }
            if (!ok) {
                const tkc_Node *blame = p->lhs.kind == CT_PARAM ? argnodefor(a, argat, off, c, p->lhs.idx) : NULL;
                kerrorrel(k, E1180, blame ? blame->pos : c->h.pos,
                          f->declfile ? f->declfile : k->cur, cl->pos, TKT_RELATED_DECLARED,
                          "cannot prove '@requires' precondition of '%s'", f->name ? f->name->s : "this function");
            }
        } else if (cl->is_ensures && !cl->has_implies && ret && ret->n > 0) {
            if (p->kind == CP_NONNIL && p->lhs.kind == CT_RESULT)
                ret->v[0] = tnonnil(k, ret->v[0]);
            else if (p->kind == CP_ISTYPE && p->lhs.kind == CT_RESULT && p->ty)
                ret->v[0] = refine(k, ret->v[0], p->ty, 1);
        }
    }
}

static Fn *callfnof(K *k, const tkc_ECall *c)
{
    SummaryEdge *edge;
    int q, r, fl;
    Ty *ft;
    if (!c) return NULL;
    if (k->appliedcall == c && k->appliedfn) return k->appliedfn;
    edge = (SummaryEdge *)pget(&k->summarycalls, c);
    if (edge && edge->callee && edge->callee->decl) {
        Fn *fn = (Fn *)pget(&k->fns, edge->callee->decl);
        if (fn) return fn;
    }
    q = k->quiet; r = k->record; fl = k->failed;
    k->quiet = 1; k->record = 0;
    ft = ex(k, c->fn, NULL);
    k->quiet = q; k->record = r; k->failed = fl;
    ft = tresolve(k, ft);
    return ft->k == K_FUNC ? ft->u.fn : NULL;
}

static void narrowcallensures(K *k, const tkc_ECall *c, int sense)
{
    Fn *fn = callfnof(k, c);
    uint32_t i;
    int off;
    uint8_t savedprov;
    File *savedfile;
    uint32_t savedpos;
    if (!fn || !fn->contracts) return;
    parsecontracts(k, fn);
    off = (c->h.res == TKC_CMETHOD && fn->method) ? 1 : 0;
    savedprov = k->narrowprov;
    savedfile = k->narrowfile;
    savedpos = k->narrowpos;
    k->narrowprov = FACT_CONTRACT;
    for (i = 0; i < fn->nclause; i++) {
        const ContractClause *cl = &fn->clauses[i];
        const ContractPred *p = &cl->pred;
        const tkc_Node *arg = NULL;
        if (!cl->is_ensures || !cl->has_implies) continue;
        if (cl->cond.kind != CP_CMP || cl->cond.lhs.kind != CT_RESULT ||
            cl->cond.rhs.kind != CT_BOOL || cl->cond.op != TKC_BEQ)
            continue;
        if (cl->cond.rhs.bval != (sense != 0)) continue;
        if (p->lhs.kind != CT_PARAM) continue;
        if (p->lhs.idx < (uint16_t)off) {
            if (c->fn && c->fn->kind == TKC_EFIELD) arg = CAS(tkc_EField, c->fn)->obj;
        } else if ((uint32_t)(p->lhs.idx - off) < c->n) {
            arg = c->args[p->lhs.idx - off];
        }
        if (!arg) continue;
        k->narrowfile = fn->declfile ? fn->declfile : k->cur;
        k->narrowpos = cl->pos;
        if (p->kind == CP_NONNIL && narrowable(k, arg)) {
            narrowto(k, arg, tnonnil(k, narrowtype(k, arg)));
        } else if (p->kind == CP_ISNIL && narrowable(k, arg)) {
            narrowto(k, arg, TY_NIL);
        } else if (p->kind == CP_ISTYPE && p->ty && narrowable(k, arg)) {
            narrowto(k, arg, refine(k, narrowtype(k, arg), p->ty, 1));
        } else if (p->kind == CP_CMP) {
            const tkc_Local *ll = extractlocal(arg);
            if (ll && p->rhs.kind == CT_NUM)
                numpush(k, ll, p->op, NF_CONST, p->rhs.num, NULL);
        }
    }
    k->narrowprov = savedprov;
    k->narrowfile = savedfile;
    k->narrowpos = savedpos;
}

static void bindnumexpr(K *k, const tkc_Local *l, const tkc_Node *rhs, const Fn *callfn, const tkc_ECall *call)
{
    uint32_t i;
    if (!l || !rhs) return;
    numpush_expr(k, l, TKC_BEQ, rhs);
    if (callfn && callfn->contracts) {
        Fn *mfn = (Fn *)(uintptr_t)callfn;
        uint8_t savedprov = k->narrowprov;
        File *savedfile = k->narrowfile;
        uint32_t savedpos = k->narrowpos;
        int off = (call && call->h.res == TKC_CMETHOD && mfn->method) ? 1 : 0;
        parsecontracts(k, mfn);
        k->narrowprov = FACT_CONTRACT;
        for (i = 0; i < mfn->nclause; i++) {
            const ContractClause *cl = &mfn->clauses[i];
            const ContractPred *p = &cl->pred;
            if (!cl->is_ensures || cl->has_implies || p->kind != CP_CMP || p->lhs.kind != CT_RESULT) continue;
            k->narrowfile = mfn->declfile ? mfn->declfile : k->cur;
            k->narrowpos = cl->pos;
            if (p->rhs.kind == CT_NUM) {
                numpush(k, l, p->op, NF_CONST, p->rhs.num, NULL);
            } else if (call && p->rhs.kind == CT_PARAM && p->rhs.idx >= (uint16_t)off &&
                       (uint32_t)(p->rhs.idx - off) < call->n) {
                numpush_expr(k, l, p->op, call->args[p->rhs.idx - off]);
            }
        }
        k->narrowprov = savedprov;
        k->narrowfile = savedfile;
        k->narrowpos = savedpos;
    }
}

static void seedforbounds(K *k, const tkc_SFor *s)
{
    const tkc_Local *l = s->vars[0].local;
    if (!l) return;
    if (s->a) numpush_expr(k, l, TKC_BGE, s->a);
    if (s->b) numpush_expr(k, l, (s->h.flags & TKC_NF_EXCL) ? TKC_BLT : TKC_BLE, s->b);
}

static int samecontractpred(const ContractPred *a, const ContractPred *b)
{
    if (a->kind != b->kind || a->op != b->op) return 0;
    if (a->lhs.kind != b->lhs.kind || a->lhs.idx != b->lhs.idx || a->lhs.num != b->lhs.num || a->lhs.bval != b->lhs.bval)
        return 0;
    if (a->rhs.kind != b->rhs.kind || a->rhs.idx != b->rhs.idx || a->rhs.num != b->rhs.num || a->rhs.bval != b->rhs.bval)
        return 0;
    return a->ty == b->ty;
}

static int samecontractclause(const ContractClause *a, const ContractClause *b)
{
    if (a->is_ensures != b->is_ensures || a->has_implies != b->has_implies) return 0;
    if (a->has_implies && !samecontractpred(&a->cond, &b->cond)) return 0;
    return samecontractpred(&a->pred, &b->pred);
}

static void checkoverridecontracts(K *k, const Mem *impl, const Mem *base, const char *ownername)
{
    Ty *it = tresolve(k, impl->t), *bt = tresolve(k, base->t);
    Fn *ifn, *bfn;
    uint32_t i, j;
    if (it->k != K_FUNC || bt->k != K_FUNC) return;
    ifn = it->u.fn;
    bfn = bt->u.fn;
    if (!ifn->contracts && !bfn->contracts) return;
    parsecontracts(k, ifn);
    parsecontracts(k, bfn);
    /* Override cannot strengthen @requires (every impl @requires must exist in base). */
    for (i = 0; i < ifn->nclause; i++) {
        int found = 0;
        if (ifn->clauses[i].is_ensures) continue;
        for (j = 0; j < bfn->nclause; j++)
            if (samecontractclause(&ifn->clauses[i], &bfn->clauses[j])) { found = 1; break; }
        if (!found)
            kerrorrel(k, E1182, ifn->clauses[i].pos, base->file, base->pos, TKT_RELATED_DECLARED,
                      "'%s' cannot strengthen '@requires' of '%s.%s'", impl->name->s, ownername, base->name->s);
    }
    /* Override cannot weaken @ensures (every base @ensures must exist in impl). */
    for (i = 0; i < bfn->nclause; i++) {
        int found = 0;
        if (!bfn->clauses[i].is_ensures) continue;
        for (j = 0; j < ifn->nclause; j++)
            if (samecontractclause(&bfn->clauses[i], &ifn->clauses[j])) { found = 1; break; }
        if (!found)
            kerrorrel(k, E1182, impl->pos, base->file, bfn->clauses[i].pos, TKT_RELATED_DECLARED,
                      "'%s' cannot weaken '@ensures' of '%s.%s'", impl->name->s, ownername, base->name->s);
    }
}

/* Conditions of if, guard and while: each `let x = e` binds x when e is
   not nil; returns after narrowing for sense (1: all hold). */
static void conds(K *k, const tkc_Cond *c, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        if (c[i].bind) {
            Ty *want = annot(k, k->cur, TKC_ANN_BIND, c[i].bind->pos);
            Ty *t = ex(k, c[i].e, want ? toptional(k, want) : NULL);
            Ty *nn = tnonnil(k, t);
            if (want)
                expect(k, c[i].e->pos, nn, want);
            setvar(k, c[i].bind->local, want ? want : nn, want);
            if (k->record && c[i].bind->local)
                adddecl(k, c[i].bind->pos, c[i].bind->name->len, want ? want : nn, c[i].bind->pos, RK_LOCAL,
                        want ? 0 : RF_INFER);
        } else {
            ex(k, c[i].e, NULL);
            narrow(k, c[i].e, 1);
        }
    }
}

/* ---- Statements. ---- */

static int stmt(K *k, const tkc_Node *s);

/* A block's statements; returns 1 when it always exits. */
static int stmts(K *k, const tkc_Node *b)
{
    const tkc_EList *l = CAS(tkc_EList, b);
    uint32_t i;
    int exits = 0;
    for (i = 0; i < l->n; i++) {
        Mutation *flow = k->mutations, *all = k->allmutations;
        Alias *aliases = k->aliases;
        int ended = stmt(k, l->items[i]);
        if (exits) {
            /* Check unreachable source without making its writes executable. */
            k->mutations = flow;
            k->allmutations = all;
            k->aliases = aliases;
        }
        if (ended) exits = 1;
    }
    return exits;
}

static int block(K *k, const tkc_Node *b)
{
    uint32_t mark = k->nnar, saved = k->scopeto;
    int r;
    if (b == NULL)
        return 0;
    if (k->record)
        k->scopeto = blockend(k, b->pos);
    r = stmts(k, b);
    k->nnar = mark;
    k->scopeto = saved;
    return r;
}


/* ---- E1168: writes to a let's table literal (docs/language/variables.md#constant-tables). ---- */

/* The `let` keyword just before a declared name (a local's or a member's); 0 when there is none. */
static uint32_t memberlet(K *k, uint32_t namepos)
{
    const tkt_Src *S = &k->cur->S;
    uint32_t i = tkt_find(S, namepos), n = 0;
    while (i > 0 && n++ < 4) {
        i--;
        if (S->items[i].t == TKC_LPAREN || S->items[i].t == TKC_COMMA)
            continue; /* let (a, b) = ... */
        if (S->items[i].t == TKC_LET)
            return S->items[i].pos + 1;
    }
    return 0;
}

/* Records a let bound to a table literal. */
static void sealvar(K *k, const tkc_SLocal *s, const tkc_Bind *b, const tkc_Node *value)
{
    Var *v;
    if (!b->local || !(s->h.op & TKC_BIND_LET) || (s->h.op & TKC_BIND_ASYNC) || value == NULL ||
        (value->kind != TKC_EARRAY && value->kind != TKC_ETABLE) || !(v = (Var *)pget(&k->vars, b->local)))
        return;
    v->sealed = value;
    v->sealmodule = b->local->sealend;
    v->letpos = memberlet(k, b->pos);
}

/* The literal written at key in a table or array literal, when it is one. */
static const tkc_Node *literalat(const tkc_Node *lit, const tkc_Node *key, const tkc_Name *name)
{
    uint32_t i;
    if (lit->kind == TKC_ETABLE) {
        const tkc_ETable *t = CAS(tkc_ETable, lit);
        for (i = 0; i < t->n; i++) {
            const tkc_Node *kn = t->keys[i];
            if (kn && kn->kind == TKC_ESTRING && name && CAS(tkc_EString, kn)->s == name &&
                (t->vals[i]->kind == TKC_EARRAY || t->vals[i]->kind == TKC_ETABLE))
                return t->vals[i];
        }
    } else if (lit->kind == TKC_EARRAY && key && key->kind == TKC_ENUMBER) {
        const tkc_EList *l = CAS(tkc_EList, lit);
        double n = CAS(tkc_ENumber, key)->n;
        if (n >= 1 && n <= l->n && n == (double)(uint32_t)n) {
            const tkc_Node *x = l->items[(uint32_t)n - 1];
            if (x->kind == TKC_EARRAY || x->kind == TKC_ETABLE)
                return x;
        }
    }
    return NULL;
}

typedef struct Sealed {
    const tkc_Name *name;       /* the let's name */
    uint32_t declpos, letpos;
    int root;                   /* the let's own table, not a literal inside it */
    int module;                 /* a module-level let */
} Sealed;

/* The read-only literal table that e names: a let's, a literal inside one,
   or a let property's read through self; NULL when e names none. */
static const tkc_Node *sealedtable(K *k, const tkc_Node *e, Sealed *out)
{
    while (e->kind == TKC_EPAREN && !(e->flags & TKC_NF_CAST))
        e = CAS(tkc_EUnary, e)->e;
    if (e->kind == TKC_ENAME) {
        const tkc_EName *n = CAS(tkc_EName, e);
        Var *v = n->h.res != TKC_RGLOBAL && n->local ? (Var *)pget(&k->vars, n->local) : NULL;
        if (!v || !v->sealed)
            return NULL;
        out->name = n->name;
        out->declpos = n->local->pos;
        out->letpos = v->letpos;
        out->root = 1;
        out->module = v->sealmodule;
        return v->sealed;
    }
    if (e->kind == TKC_EFIELD || e->kind == TKC_EINDEX) {
        const tkc_Node *obj = e->kind == TKC_EFIELD ? CAS(tkc_EField, e)->obj : CAS(tkc_EIndex, e)->obj;
        const tkc_Node *key = e->kind == TKC_EINDEX ? CAS(tkc_EIndex, e)->key : NULL;
        const tkc_Name *name = e->kind == TKC_EFIELD ? CAS(tkc_EField, e)->name
                             : key && key->kind == TKC_ESTRING ? CAS(tkc_EString, key)->s : NULL;
        const tkc_Node *parent, *lit;
        if (!obj)
            return NULL;
        if (e->kind == TKC_EFIELD && obj->kind == TKC_ENAME && CAS(tkc_EName, obj)->local &&
            (CAS(tkc_EName, obj)->local->flags & TKC_LF_SELF) && k->fn && k->fn->cls && name) {
            /* self.items, a let property with a literal default. */
            Mem *m = cownmember(k, k->fn->cls, natom(k, name), 0);
            if (m && m->kind == M_PROP && m->m && (m->m->flags & TKC_MF_LET) && m->m->value &&
                (m->m->value->kind == TKC_EARRAY || m->m->value->kind == TKC_ETABLE)) {
                out->name = name;
                out->declpos = m->m->pos;
                out->letpos = memberlet(k, m->m->pos);
                out->root = 0;
                out->module = 0;
                return m->m->value;
            }
        }
        parent = sealedtable(k, obj, out);
        if (!parent || !(lit = literalat(parent, key, name)))
            return NULL;
        out->root = 0;
        return lit;
    }
    return NULL;
}

/* A write into the table obj names, at pos. */
static void letwrite(K *k, const tkc_Node *obj, uint32_t pos)
{
    Sealed s;
    uint32_t count = k->cur->nerr;
    memset(&s, 0, sizeof s);
    if (k->quiet || !sealedtable(k, obj, &s))
        return;
    /* A module-level let is filled by its module's top-level code. */
    if (s.root && s.module && k->fn && k->fn->f == k->cur->S.main)
        return;
    kerror(k, E1168, pos, "'%s' is a let table: it cannot be changed; declare it with var", s.name->data);
    if (k->cur->nerr > count) {
        Err *e = &k->cur->errs[k->cur->nerr - 1];
        e->related = KNEW(k, tkt_Evidence);
        e->related->chunk = k->cur->chunk;
        e->related->generation = k->cur->generation;
        e->related->start = s.declpos;
        e->related->end = tkt_spanend(&k->cur->S, s.declpos);
        e->related->kind = TKT_RELATED_DECLARED;
        e->nrelated = 1;
        if (s.letpos) {
            e->edits = KNEW(k, tkt_Edit);
            e->edits->start = s.letpos - 1;
            e->edits->end = s.letpos + 2;
            e->edits->text = "var";
            e->nedits = 1;
            e->fixtitle = "Declare it with var";
        }
    }
}

/* The table methods that change their table (toolchain/check/types.tork). */
static int mutating(const tkc_Name *name)
{
    static const char *const names[] = {"append", "appendContents", "insert", "remove", "removeAll",
                                        "removeFirst", "removeLast", "sort"};
    size_t i;
    for (i = 0; i < sizeof names / sizeof names[0]; i++)
        if (strcmp(name->data, names[i]) == 0)
            return 1;
    return 0;
}

static void assignto(K *k, const tkc_Node *t, Ty *v, uint32_t vpos, const void *valueobject, const Mutation *valuecause)
{
    const Mutation *assignment = directmutation(k, t);
    if (t->kind == TKC_EFIELD && CAS(tkc_EField, t)->obj)
        letwrite(k, CAS(tkc_EField, t)->obj, t->pos);
    else if (t->kind == TKC_EINDEX)
        letwrite(k, CAS(tkc_EIndex, t)->obj, t->pos);
    switch (t->kind) {
    case TKC_ENAME: {
        const tkc_EName *n = CAS(tkc_EName, t);
        const tkc_Local *l = n->local;
        if (n->h.res == TKC_RGLOBAL || l == NULL) {
            globalty(k, n);
            return;
        }
        {
            Var *x = (Var *)pget(&k->vars, l);
            Ty *decl = x ? x->decl : NULL;
            addref(k, n->h.pos, n->name->len, x ? x->t : TY_ANY, x ? x->file : k->cur, l->pos, RK_LOCAL);
            unnarrow(k, l, NULL, 1);
            if (decl) {
                if (expectwrite(k, vpos, v, decl, valuecause) && !tisany(tresolve(k, decl)) && !tkc_boxed(l))
                    npush(k, l, NULL, tisany(tresolve(k, v)) ? decl : v);
                else
                    npush(k, l, NULL, decl);
            } else {
                npush(k, l, NULL, x ? x->t : TY_ANY);
            }
        }
        return;
    }
    case TKC_EFIELD: {
        const tkc_EField *f = CAS(tkc_EField, t);
        Atom *name = natom(k, f->name);
        Ty *ot = objty(k, f->obj), *ft;
        Ty *types[3] = {ot, TY_STRING, v};
        const void *objects[3] = {k->lastobject, NULL, valueobject};
        Mem *m;
        Field *fl;
        const tkc_Local *l;
        const tkc_Name *fn;
        calleffects(k, t, types, objects, 3, 1);
        if (f->h.flags & TKC_NF_QDOT)
            ot = tnonnil(k, ot);
        ot = tresolve(k, ot);
        if (ot->k == K_TABLE && ot->u.tab->open && sfield(ot->u.tab, name) == NULL &&
            !(ot->u.tab->key && tsub(k, TY_STRING, ot->u.tab->key))) {
            Field *nf;
            ksharedtype(k, ot);
            nf = saddfield(k, ot->u.tab, name, twiden(k, v));
            nf->file = k->cur;
            nf->pos = fpos(k, f);
            recmember(k, f, nf->t, NULL, nf);
            return;
        }
        if (ot->k == K_TYPEOBJ && ot->u.cls.c->file == k->cur &&
            (cmember(k, ot->u.cls.c, name, 1) == NULL ||
             (cmember(k, ot->u.cls.c, name, 1)->kind == M_CASE && cstatic(k, ot->u.cls.c, name) == NULL))) {
            /* func Type.f(...): a static added to the type table. */
            Class *c = ot->u.cls.c;
            Mem *nm;
            if (c->nmem == c->capmem) {
                uint32_t cap = c->capmem ? c->capmem * 2 : 8;
                Mem *p = (Mem *)karena(k, cap * sizeof(Mem));
                if (c->nmem)
                    if (c->nmem) memcpy(p, c->mems, c->nmem * sizeof(Mem));
                c->mems = p;
                c->capmem = cap;
            }
            nm = &c->mems[c->nmem++];
            memset(nm, 0, sizeof *nm);
            nm->name = name;
            nm->kind = M_STATIC;
            nm->t = twiden(k, v);
            nm->file = k->cur;
            nm->pos = fpos(k, f);
            recmember(k, f, nm->t, nm, NULL);
            return;
        }
        ft = member(k, ot, name, fpos(k, f), 1, &m, &fl);
        recmember(k, f, ft, m, fl);
        {
            Ty *rot = tresolve(k, ot);
            if (m && m->kind == M_PROP && m->let &&
                !(k->fn && k->fn->init && k->fn->cls && rot->k == K_CLASS && cdescends(k->fn->cls, rot->u.cls.c)))
                kerror(k, E1032, f->h.pos, "'%s' is a let property of '%s'", name->s, TS(ot));
            else if (m && m->kind == M_PROP)
                checkconstant(k, f->obj, fpos(k, f), 0);
        }
        if (ot->k == K_TABLE && ot->u.tab->open && fl && !tsub(k, v, fl->t)) {
            fl->t = tunion2(k, fl->t, twiden(k, v));
            return;
        }
        if (m && (m->kind == M_METHOD || m->kind == M_STATIC) && tresolve(k, m->t)->k == K_FUNC &&
            tresolve(k, v)->k == K_FUNC)
            return; /* replacing a method */
        if (!(ot->k == K_TABLE && ot->u.tab->dictionary && !fl && v->k == K_NIL))
            expectwrite(k, vpos, v, ft, valuecause);
        if (narrowpath(k, t)) {
            npathpush(k, narrowpath(k, t), tsub(k, v, ft) && !tisany(tresolve(k, v)) ? v : NULL);
            k->nar[k->nnar - 1].write = assignment;
        } else if (keyof(t, &l, &fn)) {
            npush(k, l, name, tsub(k, v, ft) && !tisany(tresolve(k, v)) ? v : NULL);
            k->nar[k->nnar - 1].write = assignment;
        }
        return;
    }
    case TKC_EINDEX: {
        const tkc_EIndex *x = CAS(tkc_EIndex, t);
        Ty *ot = tresolve(k, objty(k, x->obj)), *kt;
        Ty *types[3];
        const void *objects[3];
        objects[0] = k->lastobject;
        kt = ex(k, x->key, NULL);
        objects[1] = k->lastobject; objects[2] = valueobject;
        types[0] = ot; types[1] = kt; types[2] = v;
        calleffects(k, t, types, objects, 3, 1);
        if (x->h.flags & TKC_NF_QDOT)
            ot = tnonnil(k, ot);
        if (tmaynil(k, ot)) {
            kerror(k, E1001, x->h.pos, "'%s' may be nil: unwrap it before indexing", TS(ot));
            return;
        }
        if (x->key->kind == TKC_ESTRING &&
            ((ot->k == K_CLASS && cmember(k, ot->u.cls.c, natom(k, CAS(tkc_EString, x->key)->s), 0)) ||
             (ot->k == K_TABLE && sfield(ot->u.tab, natom(k, CAS(tkc_EString, x->key)->s))))) {
            /* t["name"] = v: as t.name = v (docs/toolchain/check.md#the-gradual-rules). */
            tkc_EField fe;
            memset(&fe, 0, sizeof fe);
            fe.h.kind = TKC_EFIELD;
            fe.h.pos = x->h.pos;
            fe.obj = x->obj;
            fe.name = CAS(tkc_EString, x->key)->s;
            assignto(k, &fe.h, v, vpos, valueobject, valuecause);
            return;
        }
        if (ot->k == K_TYPEOBJ && ot->u.cls.c->file == k->cur) {
            Ty *kr = tresolve(k, kt);
            if (kr->k == K_SINGLE && kr->u.lit.s && x->key->kind == TKC_ESTRING) {
                /* T["name"] = v: a static, as T.name = v */
                tkc_EField fe;
                memset(&fe, 0, sizeof fe);
                fe.h.kind = TKC_EFIELD;
                fe.h.pos = x->h.pos;
                fe.obj = x->obj;
                fe.name = CAS(tkc_EString, x->key)->s;
                assignto(k, &fe.h, v, vpos, valueobject, valuecause);
                return;
            }
            /* T[name] = v: members added at runtime. */
            ot->u.cls.c->openparent = 1;
            return;
        }
        if (ot->k == K_TABLE) {
            Shape *s = ot->u.tab;
            Ty *kr = tresolve(k, kt);
            if (kr->k == K_SINGLE && kr->u.lit.s && sfield(s, kr->u.lit.s)) {
                expectwrite(k, vpos, v, sfield(s, kr->u.lit.s)->t, valuecause);
            } else if (s->key) {
                if (!tsub(k, kt, s->key) && !tisany(kt))
                    mismatch(k, x->key->pos, kt, s->key);
                if (!tsub(k, v, s->val) && !(v->k == K_NIL)) {
                    if (s->open)
                        s->val = tunion2(k, s->val, twiden(k, v)); /* a literal takes what it is given */
                    else
                        expectwrite(k, vpos, v, s->val, valuecause);
                } else if (s->dictionary && x->key->kind == TKC_ESTRING && x->obj->kind == TKC_ENAME &&
                           !tmaynil(k, v) && !tisany(tresolve(k, v)) && contained(k, CAS(tkc_EName, x->obj)->local)) {
                    /* d["key"] = value proves the key present until d may change. */
                    presence(k, CAS(tkc_EName, x->obj)->local, natom(k, CAS(tkc_EString, x->key)->s), twiden(k, v), x->key->pos);
                }
            }
        } else if (ot->k == K_NUMBER || ot->k == K_BOOL || ot->k == K_STRING || ot->k == K_FUNC) {
            kerror(k, E1013, x->h.pos, "a value of type '%s' cannot be indexed", TS(ot));
        }
        return;
    }
    default:
        ex(k, t, NULL);
        return;
    }
}

/* The type a target has now, for compound assignment. */
static Ty *targetty(K *k, const tkc_Node *t)
{
    switch (t->kind) {
    case TKC_ENAME:
        return ex(k, t, NULL);
    case TKC_EFIELD:
        return exfield(k, CAS(tkc_EField, t), 0);
    case TKC_EINDEX:
        return exindex(k, CAS(tkc_EIndex, t), 0);
    default:
        return TY_ANY;
    }
}

/* ---- Dictionary key presence (docs/toolchain/check.md). ---- */

static int isname(const tkc_Node *e, const tkc_Local *l)
{
    return e && e->kind == TKC_ENAME && e->res != TKC_RGLOBAL && CAS(tkc_EName, e)->local == l;
}

/* Whether l can reach code other than its own indexed reads and writes: any
   use as a value (argument, alias, element, result, operand) or a node this
   scan does not know. Nested functions are excluded by TKC_LF_CAPTURED. */
static int escapes(K *k, const tkc_Node *e, const tkc_Local *l, unsigned depth)
{
    uint32_t i;
#define ESC(n) escapes(k, (n), l, depth + 1)
    if (!e) return 0;
    kwork(k, KWORK_AST, 1);
    if (depth > 200) return 1;
    switch (e->kind) {
    case TKC_ENIL: case TKC_ETRUE: case TKC_EFALSE: case TKC_EVARARG: case TKC_ENUMBER: case TKC_EINTEGER:
    case TKC_ESTRING: case TKC_ESUPER: case TKC_EMEMBER: case TKC_ETYPE: case TKC_EFUNC:
    case TKC_SBREAK: case TKC_SCONTINUE: case TKC_SFUNC: case TKC_STYPE: case TKC_SIMPORT:
        return 0;
    case TKC_ENAME:
        return isname(e, l);
    case TKC_EFIELD:
        return isname(CAS(tkc_EField, e)->obj, l) ? 0 : ESC(CAS(tkc_EField, e)->obj);
    case TKC_EINDEX: {
        const tkc_EIndex *x = CAS(tkc_EIndex, e);
        return (isname(x->obj, l) ? 0 : ESC(x->obj)) || ESC(x->key);
    }
    case TKC_ECALL: {
        const tkc_ECall *c = CAS(tkc_ECall, e);
        if (c->fn->kind == TKC_EFIELD && isname(CAS(tkc_EField, c->fn)->obj, l)) return 1; /* d.f(...) */
        if (ESC(c->fn)) return 1;
        for (i = 0; i < c->n; i++) if (ESC(c->args[i])) return 1;
        return 0;
    }
    case TKC_EUNARY:
        if (e->op == TKC_ULEN && isname(CAS(tkc_EUnary, e)->e, l)) return 0;
        return ESC(CAS(tkc_EUnary, e)->e);
    case TKC_EPAREN:
        return ESC(CAS(tkc_EUnary, e)->e);
    case TKC_EBINARY: {
        const tkc_EBinary *b = CAS(tkc_EBinary, e);
        if ((b->h.op == TKC_BEQ || b->h.op == TKC_BNE) && ((isname(b->l, l) && isnil(b->r)) || (isname(b->r, l) && isnil(b->l))))
            return 0;
        return ESC(b->l) || ESC(b->r);
    }
    case TKC_EIS:
        return isname(CAS(tkc_EIs, e)->e, l) ? 0 : ESC(CAS(tkc_EIs, e)->e);
    case TKC_ETERNARY:
        return ESC(CAS(tkc_ETernary, e)->c) || ESC(CAS(tkc_ETernary, e)->a) || ESC(CAS(tkc_ETernary, e)->b);
    case TKC_ETABLE: {
        const tkc_ETable *t = CAS(tkc_ETable, e);
        for (i = 0; i < t->n; i++) if ((t->keys && ESC(t->keys[i])) || ESC(t->vals[i])) return 1;
        return 0;
    }
    case TKC_EINTERP: case TKC_ETUPLE: case TKC_EARRAY: case TKC_SBLOCK: case TKC_SRETURN: {
        const tkc_EList *x = CAS(tkc_EList, e);
        for (i = 0; i < x->n; i++) if (ESC(x->items[i])) return 1;
        return 0;
    }
    case TKC_SLOCAL: {
        const tkc_SLocal *x = CAS(tkc_SLocal, e);
        for (i = 0; i < x->nv; i++) if (ESC(x->vals[i])) return 1;
        return 0;
    }
    case TKC_SASSIGN: {
        const tkc_SAssign *x = CAS(tkc_SAssign, e);
        for (i = 0; i < x->nv; i++) if (ESC(x->vals[i])) return 1;
        for (i = 0; i < x->nt; i++) if (!isname(x->targets[i], l) && ESC(x->targets[i])) return 1;
        return 0;
    }
    case TKC_SEXPR: case TKC_STHROW:
        return ESC(CAS(tkc_SExpr, e)->e);
    case TKC_SIF: case TKC_SGUARD: case TKC_SWHILE: {
        const tkc_SIf *x = CAS(tkc_SIf, e);
        for (i = 0; i < x->n; i++) if (ESC(x->conds[i].e)) return 1;
        return ESC(x->body) || ESC(x->orelse);
    }
    case TKC_SREPEAT:
        return ESC(CAS(tkc_SRepeat, e)->body) || ESC(CAS(tkc_SRepeat, e)->cond);
    case TKC_SFOR: {
        const tkc_SFor *x = CAS(tkc_SFor, e);
        /* for (k, v) in d reads the plain table in place. */
        return (isname(x->a, l) ? 0 : ESC(x->a)) || ESC(x->b) || ESC(x->c) || ESC(x->body);
    }
    case TKC_SSWITCH: {
        const tkc_SSwitch *x = CAS(tkc_SSwitch, e);
        if (ESC(x->subj) || ESC(x->dflt)) return 1;
        for (i = 0; i < x->ncase; i++) {
            const tkc_Case *c = &x->cases[i];
            uint32_t j, m;
            if (ESC(c->where) || ESC(c->body)) return 1;
            for (j = 0; j < c->npat; j++) {
                if (ESC(c->pats[j].a) || ESC(c->pats[j].b)) return 1;
                for (m = 0; m < c->pats[j].nbind; m++) if (ESC(c->pats[j].binds[m].e)) return 1;
            }
        }
        return 0;
    }
    case TKC_SDO: {
        const tkc_SDo *x = CAS(tkc_SDo, e);
        if (ESC(x->body)) return 1;
        for (i = 0; i < x->ncatch; i++) if (ESC(x->catches[i].body)) return 1;
        return 0;
    }
    default:
        return 1;
    }
#undef ESC
}

/* A dictionary local whose only uses are its own indexed reads and writes:
   every change to it is a visible store the mutation history records. */
static int contained(K *k, const tkc_Local *l)
{
    Var *v = l ? (Var *)pget(&k->vars, l) : NULL;
    if (!v || !v->fresh || !l->func || !l->func->body || v->dynmeta ||
        (l->flags & (TKC_LF_CAPTURED | TKC_LF_ASSIGNED | TKC_LF_PARAM | TKC_LF_MODULE | TKC_LF_GLOBAL)))
        return 0;
    if (!v->contained) v->contained = escapes(k, l->func->body, l, 0) ? 2 : 1;
    return v->contained == 1;
}

/* A presence proof: d[key] holds a value of type t. */
static void presence(K *k, const tkc_Local *l, Atom *key, Ty *t, uint32_t pos)
{
    Summary *summary = currentsummary(k);
    EffectPath *path = summary ? keffectlocal(k, summary, l, key) : NULL;
    if (!path || path->depth != 1) return;
    npathpush(k, path, t);
    k->nar[k->nnar - 1].presence = 1;
    k->nar[k->nnar - 1].causefile = k->cur;
    k->nar[k->nnar - 1].cause = pos;
}

/* An ordinary dictionary whose values are never nil. */
static Shape *plaindictionary(K *k, Ty *t)
{
    t = tresolve(k, t);
    if (t->k != K_TABLE || !t->u.tab->dictionary || !t->u.tab->val) return NULL;
    if (tmaynil(k, t->u.tab->val) || tisany(tresolve(k, t->u.tab->val))) return NULL;
    return t->u.tab;
}

/* let d: [String: V] = ["a": ...]: each literal string key holds a V. */
static void literalpresence(K *k, const tkc_Local *l, const tkc_Node *value)
{
    const tkc_ETable *t;
    Shape *s;
    uint32_t i;
    Var *v = (Var *)pget(&k->vars, l);
    while (value->kind == TKC_EPAREN && !(value->flags & TKC_NF_CAST)) value = CAS(tkc_EUnary, value)->e;
    if (value->kind != TKC_ETABLE || !v) return;
    v->fresh = 1; /* contained() also requires that it is never rebound */
    if (!(s = plaindictionary(k, localty(k, l))) || !contained(k, l)) return;
    t = CAS(tkc_ETable, value);
    for (i = 0; i < t->n; i++) {
        kwork(k, KWORK_AST, 1);
        if (!t->keys || !t->keys[i] || t->keys[i]->kind != TKC_ESTRING || isnil(t->vals[i])) continue;
        presence(k, l, natom(k, CAS(tkc_EString, t->keys[i])->s), s->val, t->keys[i]->pos);
    }
}

/* A local whose value cannot change after its declaration. */
static int stablelocal(const tkc_Local *l)
{
    return l && !(l->flags & (TKC_LF_ASSIGNED | TKC_LF_EARLY | TKC_LF_GLOBAL));
}

/* let (ok, results...) = pcall(f, ...) / xpcall(f, handler, ...): a true ok
   gives each result its position in f's known results. */
static void protectedcorrelate(K *k, const tkc_SLocal *s)
{
    const tkc_ECall *c;
    const tkc_Node *callee;
    const char *name;
    Var *guard;
    Ty *ft;
    const Fn *f;
    uint32_t i;
    int quiet = k->quiet, failed = k->failed, record = k->record;
    const Mutation *read = k->readmutation;
    if (s->nv != 1 || s->nt < 2 || s->vals[0]->kind != TKC_ECALL) return;
    c = CAS(tkc_ECall, s->vals[0]);
    if (c->fn->kind != TKC_ENAME || c->fn->res != TKC_RGLOBAL || c->n < 1) return;
    name = CAS(tkc_EName, c->fn)->name->data;
    if (strcmp(name, "pcall") != 0 && (strcmp(name, "xpcall") != 0 || c->n < 2)) return;
    if (!stablelocal(s->targets[0].local)) return;
    guard = (Var *)pget(&k->vars, s->targets[0].local);
    callee = c->args[0];
    while (callee->kind == TKC_EPAREN && !(callee->flags & TKC_NF_CAST)) callee = CAS(tkc_EUnary, callee)->e;
    /* Only stable callee expressions: re-typing them runs no code or closure body. */
    if (!guard || (callee->kind != TKC_ENAME && (callee->kind != TKC_EFIELD || !narrowpath(k, callee)))) return;
    k->quiet = 1;
    k->record = 0;
    ft = tresolve(k, ex(k, callee, NULL));
    k->quiet = quiet;
    k->failed = failed;
    k->record = record;
    k->readmutation = read;
    if (ft->k != K_FUNC) return;
    f = ft->u.fn;
    if (f->async || f->ngen) return;
    for (i = 1; i < s->nt; i++) {
        const tkc_Local *target = s->targets[i].local;
        Correlation *x;
        Ty *t;
        kwork(k, KWORK_AST, 1);
        if (!stablelocal(target)) continue;
        if (i - 1 < f->ret.n) t = f->ret.v[i - 1];
        else if (f->ret.tail) break; /* past the known prefix */
        else t = TY_NIL;
        x = KNEW(k, Correlation);
        x->target = target;
        x->t = t;
        x->next = guard->corr;
        guard->corr = x;
    }
}

/* Facts that hold while a local is truthy. */
static void correlated(K *k, const tkc_Local *l)
{
    Var *v = stablelocal(l) ? (Var *)pget(&k->vars, l) : NULL;
    Correlation *x;
    for (x = v ? v->corr : NULL; x; x = x->next) {
        kwork(k, KWORK_AST, 1);
        npush(k, x->target, NULL, x->t);
    }
}

static void slocal(K *k, const tkc_SLocal *s)
{
    uint32_t i;
    int let = (s->h.op & TKC_BIND_LET) != 0;
    if (s->h.op & TKC_BIND_ASYNC) {
        for (i = 0; i < s->nv; i++)
            ex(k, s->vals[i], NULL);
        for (i = 0; i < s->nt; i++)
            setvar(k, s->targets[i].local, TY_ANY, NULL);
        return;
    }
    if (s->nt == 1 && s->nv <= 1) {
        const tkc_Bind *b = &s->targets[0];
        Ty *want = annot(k, k->cur, TKC_ANN_BIND, b->pos), *t;
        if (s->nv == 1) {
            Ty *v = ex(k, s->vals[0], want);
            const void *object = k->lastobject;
            if (want)
                expectwrite(k, s->vals[0]->pos, v, want, k->readmutation);
            t = want ? want : let ? twiden(k, v) : TY_ANY;
            if (!want && let && tresolve(k, v)->k == K_FUNC)
                t = tresolve(k, v);
            setvar(k, b->local, t, want);
            sealvar(k, s, b, s->vals[0]);
            aliasbind(k, b->local, object);
            varorigin(k, b->local, s->vals[0]);
            if (k->probe && b->local && probing(k)) pset(k, &k->probe->inits, b->local, (void *)s->vals[0]);
            if (b->local) literalpresence(k, b->local, s->vals[0]);
            if (let && s->vals[0]->kind == TKC_ENAME && stablelocal(b->local)) {
                /* let ok2 = ok: the copy carries ok's correlations. */
                const tkc_Local *from = CAS(tkc_EName, s->vals[0])->local;
                Var *src = stablelocal(from) ? (Var *)pget(&k->vars, from) : NULL;
                Var *dst = (Var *)pget(&k->vars, b->local);
                if (src && dst) dst->corr = src->corr;
            }
            if (want && !tisany(tresolve(k, want)) && tsub(k, v, want) && !tisany(tresolve(k, v)) &&
                tresolve(k, v)->k != K_TABLE && b->local && !let && !tkc_boxed(b->local))
                npush(k, b->local, NULL, v);
            if (b->local)
                bindnumexpr(k, b->local, s->vals[0],
                            s->vals[0]->kind == TKC_ECALL && k->appliedcall == CAS(tkc_ECall, s->vals[0]) ? k->appliedfn : NULL,
                            s->vals[0]->kind == TKC_ECALL ? CAS(tkc_ECall, s->vals[0]) : NULL);
        } else {
            setvar(k, b->local, want ? want : TY_ANY, want);
        }
        adddecl(k, b->pos, b->name ? b->name->len : 0, ((Var *)pget(&k->vars, b->local)) ? ((Var *)pget(&k->vars, b->local))->t : TY_ANY,
                b->pos, RK_LOCAL, want ? 0 : RF_INFER);
        return;
    }
    {
        /* let (a, b) = f(), or several values. */
        const tkc_Type *tup = (const tkc_Type *)ann(k->cur, TKC_ANN_TUPLE, s->h.pos);
        TList want, vals;
        uint32_t nv = 0;
        Ty **v = (Ty **)karena(k, (s->nt + s->nv + 1) * sizeof(Ty *));
        const void **objects = (const void **)karena(k, (s->nt + s->nv + 1) * sizeof *objects);
        const Mutation **causes = (const Mutation **)karena(k, (s->nt + s->nv + 1) * sizeof *causes);
        memset(&want, 0, sizeof want);
        if (tup)
            want = convlist(k, k->cur, tup);
        for (i = 0; i < s->nv; i++) {
            Ty *w = i < want.n ? want.v[i] : NULL;
            if (i + 1 == s->nv && expands(s->vals[i])) {
                uint32_t j;
                vals = exl(k, s->vals[i], w);
                for (j = 0; j < vals.n && nv < s->nt; j++)
                    v[nv++] = vals.v[j];
                while (nv < s->nt)
                    v[nv++] = vals.tail ? (vals.tail->k == K_GPACK ? TY_ANY : vals.tail) : TY_NIL;
            } else {
                v[nv] = ex(k, s->vals[i], w);
                causes[nv] = k->readmutation;
                objects[nv++] = k->lastobject;
            }
        }
        for (i = 0; i < s->nt; i++) {
            const tkc_Bind *b = &s->targets[i];
            Ty *w = i < want.n ? want.v[i] : NULL;
            Ty *t = i < nv ? v[i] : TY_NIL, *bound;
            if (w)
                expectwrite(k, i < s->nv ? s->vals[i]->pos : s->h.pos, t, w, i < nv ? causes[i] : NULL);
            bound = w ? w : let ? (s->nv ? twiden(k, t) : TY_ANY) : TY_ANY;
            setvar(k, b->local, bound, w);
            if (s->nt == s->nv)
                sealvar(k, s, b, s->vals[i]);
            aliasbind(k, b->local, i < nv ? objects[i] : NULL);
            if (i < s->nv) varorigin(k, b->local, s->vals[i]);
            if (k->probe && b->local && i < s->nv && probing(k))
                pset(k, &k->probe->inits, b->local, (void *)s->vals[i]);
            adddecl(k, b->pos, b->name ? b->name->len : 0, bound, b->pos, RK_LOCAL, w ? 0 : RF_INFER);
        }
        protectedcorrelate(k, s);
    }
}

static void sassign(K *k, const tkc_SAssign *s)
{
    uint32_t i, nv = 0;
    Ty **v;
    const void **objects;
    const Mutation **causes;
    if (s->h.op != TKC_BNONE) {
        /* x += v, x ??= v */
        const tkc_Node *t = s->targets[0];
        Ty *cur = targetty(k, t), *r;
        Ty *types[2];
        const void *operandobjects[2], *resultobject = NULL;
        operandobjects[0] = k->lastobject;
        types[0] = cur;
        if (s->h.op == TKC_BCOALESCE) {
            r = ex(k, s->vals[0], tnonnil(k, cur));
            r = tunion2(k, tnonnil(k, cur), r);
        } else if (s->h.op == TKC_BCONCAT) {
            Ty *x = ex(k, s->vals[0], NULL);
            types[1] = x; operandobjects[1] = k->lastobject;
            callwrites(k, &s->h, types, operandobjects, 2);
            resultobject = summaryobject(k, &s->h, operandobjects, 2);
            if (!concatok(k, cur) || !concatok(k, x))
                kerror(k, E1016, s->h.pos, "'..' cannot be applied to '%s' and '%s'", TS(cur), TS(x));
            r = TY_STRING;
        } else {
            Ty *x = ex(k, s->vals[0], NULL);
            types[1] = x; operandobjects[1] = k->lastobject;
            callwrites(k, &s->h, types, operandobjects, 2);
            resultobject = summaryobject(k, &s->h, operandobjects, 2);
            r = arith(k, s->h.op, cur, x, s->h.pos);
        }
        assignto(k, t, r, s->vals[0]->pos, resultobject, NULL);
        if (t->kind == TKC_ENAME) aliasbind(k, CAS(tkc_EName, t)->local, resultobject);
        return;
    }
    v = (Ty **)karena(k, (s->nt + s->nv + 1) * sizeof(Ty *));
    objects = (const void **)karena(k, (s->nt + s->nv + 1) * sizeof *objects);
    causes = (const Mutation **)karena(k, (s->nt + s->nv + 1) * sizeof *causes);
    for (i = 0; i < s->nv; i++) {
        if (i + 1 == s->nv && expands(s->vals[i]) && s->nt > s->nv) {
            TList l = exl(k, s->vals[i], NULL);
            uint32_t j;
            for (j = 0; j < l.n && nv < s->nt; j++)
                v[nv++] = l.v[j];
            while (nv < s->nt)
                v[nv++] = l.tail ? (l.tail->k == K_GPACK ? TY_ANY : l.tail) : TY_NIL;
        } else {
            Ty *want = NULL;
            if (s->nt == 1 && s->targets[0]->kind == TKC_ENAME && CAS(tkc_EName, s->targets[0])->local) {
                Var *x = (Var *)pget(&k->vars, CAS(tkc_EName, s->targets[0])->local);
                want = x ? x->decl : NULL;
            } else if (s->nt == 1 && s->targets[0]->kind == TKC_EFIELD) {
                int quiet = k->quiet, failed = k->failed;
                k->quiet = 1;
                want = exfield(k, CAS(tkc_EField, s->targets[0]), 1);
                k->quiet = quiet;
                k->failed = failed;
            }
            v[nv] = ex(k, s->vals[i], want);
            causes[nv] = k->readmutation;
            objects[nv++] = k->lastobject;
        }
    }
    for (i = 0; i < s->nt; i++) {
        assignto(k, s->targets[i], i < nv ? v[i] : TY_NIL, i < s->nv ? s->vals[i]->pos : s->h.pos, i < nv ? objects[i] : NULL, i < nv ? causes[i] : NULL);
        if (s->targets[i]->kind == TKC_ENAME) {
            const tkc_Local *tl = CAS(tkc_EName, s->targets[i])->local;
            aliasbind(k, tl, i < nv ? objects[i] : NULL);
            if (tl && i < s->nv)
                bindnumexpr(k, tl, s->vals[i],
                            s->vals[i]->kind == TKC_ECALL && k->appliedcall == CAS(tkc_ECall, s->vals[i]) ? k->appliedfn : NULL,
                            s->vals[i]->kind == TKC_ECALL ? CAS(tkc_ECall, s->vals[i]) : NULL);
        }
    }
}

static void sreturn(K *k, const tkc_EList *l)
{
    FnCtx *fc = k->fn;
    TList got;
    uint32_t i;
    const Mutation **causes = (const Mutation **)karena(k, (l->n + 1) * sizeof *causes);
    memset(&got, 0, sizeof got);
    got.v = (Ty **)karena(k, (l->n + 1) * sizeof(Ty *));
    for (i = 0; i < l->n; i++) {
        Ty *w = fc && fc->ret && i < fc->ret->n ? fc->ret->v[i] : NULL;
        if (i + 1 == l->n && expands(l->items[i])) {
            TList r = exl(k, l->items[i], w);
            uint32_t j;
            Ty **nv = (Ty **)karena(k, (got.n + r.n + 1) * sizeof(Ty *));
            if (got.n) memcpy(nv, got.v, got.n * sizeof(Ty *));
            for (j = 0; j < r.n; j++)
                nv[got.n++] = r.v[j];
            got.v = nv;
            got.tail = r.tail;
        } else {
            got.v[got.n++] = ex(k, l->items[i], w);
            causes[i] = k->readmutation;
        }
    }
    if (fc == NULL)
        return;
    fc->returns++;
    if (!k->quiet && fc->f) {
        Fn *fsig = (Fn *)pget(&k->fns, fc->f);
        if (fsig && fsig->contracts)
            checkensures(k, fc->f, fsig, l, got.n > 0 ? got.v[0] : TY_NIL);
    }
    if (fc->ret) {
        TList *want = fc->ret;
        for (i = 0; i < want->n; i++) {
            Ty *g = i < got.n ? got.v[i] : got.tail ? (got.tail->k == K_GPACK ? TY_ANY : got.tail) : TY_NIL;
            uint32_t pos = i < l->n ? l->items[i]->pos : l->h.pos;
            if (!tsub(k, g, want->v[i])) {
                if (i >= got.n && !got.tail)
                    kerror(k, E1033, pos, "the function returns '%s', but this returns %u value%s",
                           TL(want), (unsigned)got.n, got.n == 1 ? "" : "s");
                else
                    expectwrite(k, pos, g, want->v[i], i < l->n ? causes[i] : NULL);
                return;
            }
        }
        if (!want->tail && got.n > want->n && want->n == 0 && !fc->ctxret &&
            !(got.n == 1 && tresolve(k, got.v[0])->k == K_NIL))
            kerror(k, E1034, l->h.pos, "the function returns nothing, but this returns '%s'", TL(&got));
    } else if (fc->inferredall) {
        TList *a = fc->inferredall;
        for (i = 0; i < a->n && i < got.n; i++)
            a->v[i] = tunion2(k, a->v[i], twiden(k, got.v[i]));
        for (; i < a->n; i++)
            a->v[i] = toptional(k, a->v[i]);
        if (got.n > a->n) {
            Ty **nv = (Ty **)karena(k, got.n * sizeof(Ty *));
            if (a->n) memcpy(nv, a->v, a->n * sizeof(Ty *));
            for (i = a->n; i < got.n; i++)
                nv[i] = fc->returns > 1 ? toptional(k, twiden(k, got.v[i])) : twiden(k, got.v[i]);
            a->v = nv;
            a->n = got.n;
        }
        if (got.tail)
            a->tail = TY_ANY;
    }
}

static void bindfor(K *k, const tkc_Bind *b, Ty *t)
{
    Ty *want = annot(k, k->cur, TKC_ANN_BIND, b->pos);
    if (b->local == NULL)
        return;
    setvar(k, b->local, want ? want : t, want);
    adddecl(k, b->pos, b->name ? b->name->len : 0, want ? want : t, b->pos, RK_LOCAL, want ? 0 : RF_INFER);
}

/* The types of an iteration's values over a value of type t. */
static TList iterof(K *k, Ty *t, uint32_t pos)
{
    TList r;
    memset(&r, 0, sizeof r);
    r.v = (Ty **)karena(k, 2 * sizeof(Ty *));
    t = tresolve(k, t);
    switch (t->k) {
    case K_TABLE:
        if (t->u.tab->key) {
            r.n = 2;
            r.v[0] = t->u.tab->key;
            r.v[1] = t->u.tab->val;
            return r;
        }
        if (!t->u.tab->open && t->u.tab->n) {
            Ty *v = NULL;
            uint32_t i;
            for (i = 0; i < t->u.tab->n; i++)
                v = tunion2(k, v, t->u.tab->f[i].t);
            r.n = 2;
            r.v[0] = TY_STRING;
            r.v[1] = v;
            return r;
        }
        break;
    case K_FUNC:
        return t->u.fn->ret;
    case K_CLASS: {
        Mem *m = cmember(k, t->u.cls.c, ATOM(k, "makeIterator"), 0);
        if (m && tresolve(k, m->t)->k == K_FUNC) {
            TList it = tresolve(k, m->t)->u.fn->ret;
            if (it.n && tresolve(k, it.v[0])->k == K_FUNC)
                return tresolve(k, it.v[0])->u.fn->ret;
        }
        break;
    }
    case K_NUMBER: case K_INT: case K_BOOL: case K_STRING: case K_SINGLE: case K_NIL:
        kerror(k, E1035, pos, "a value of type '%s' cannot be iterated", TS(t));
        break;
    case K_UNION:
        if (tmaynil(k, t)) {
            kerror(k, E1001, pos, "'%s' may be nil: unwrap it before iterating", TS(t));
            return iterof(k, tnonnil(k, t), pos);
        }
        break;
    default:
        break;
    }
    r.n = 0;
    r.tail = TY_ANY;
    return r;
}

static Ty *at(const TList *l, uint32_t i)
{
    if (i < l->n)
        return l->v[i];
    return l->tail ? (l->tail->k == K_GPACK ? TY_ANY : l->tail) : TY_NIL;
}

static void iterationwrites(K *k, const tkc_SFor *s, Ty *source, const void *object)
{
    SummaryEdge *edge;
    Ty *args[2] = {TY_ANY, TY_ANY};
    const void *objects[2] = {NULL, NULL};
    if (k->quiet || !k->fn) return;
    ksolvesummaries(k, k->cur);
    edge = (SummaryEdge *)pget(&k->summarycalls, &s->h);
    if (!edge) return;
    if (edge->nargument == 1) { args[0] = source; objects[0] = object; }
    edgeeffects(k, edge, args, objects, edge->nargument);
    for (edge = edge->iteration; edge; edge = edge->iteration) {
        kwork(k, KWORK_DEPENDENCY, 1);
        args[0] = edge->actuals[0] ? source : TY_ANY;
        objects[0] = edge->actuals[0] ? object : NULL;
        edgeeffects(k, edge, args, objects, edge->nargument);
    }
}

static void sfor(K *k, const tkc_SFor *s)
{
    uint32_t mark = k->nnar, saved = k->scopeto;
    if (k->record)
        k->scopeto = blockend(k, s->body->pos);
    switch (s->h.op) {
    case TKC_FNUM: case TKC_FSTRIDE: {
        Ty *a = ex(k, s->a, NULL), *bb = s->b ? ex(k, s->b, NULL) : TY_NUMBER, *c = s->c ? ex(k, s->c, NULL) : TY_NUMBER;
        Ty *v = tresolve(k, a)->k == K_INT && tresolve(k, bb)->k == K_INT ? TY_INT : TY_NUMBER;
        if (!arithok(k, a) || tmaynil(k, a))
            kerror(k, E1036, s->a->pos, "a range bound must be a number, not '%s'", TS(a));
        if (!arithok(k, bb) || tmaynil(k, bb))
            kerror(k, E1036, s->b ? s->b->pos : s->h.pos, "a range bound must be a number, not '%s'", TS(bb));
        (void)c;
        if (s->nvars) {
            bindfor(k, &s->vars[0], v);
            if (s->h.op == TKC_FNUM)
                seedforbounds(k, s);
        }
        break;
    }
    case TKC_FARRAY: case TKC_FENUM: {
        Ty *t = tresolve(k, ex(k, s->a, NULL));
        Ty *elem = TY_ANY;
        iterationwrites(k, s, t, k->lastobject);
        if (t->k == K_TABLE && t->u.tab->key)
            elem = t->u.tab->val;
        else if (t->k == K_FUNC)
            elem = first(&t->u.fn->ret);
        else if (t->k == K_CLASS) {
            TList it = iterof(k, t, s->a->pos);
            elem = at(&it, 1);
        } else if (tmaynil(k, t))
            kerror(k, E1001, s->a->pos, "'%s' may be nil: unwrap it before iterating", TS(t));
        else if (t->k == K_NUMBER || t->k == K_BOOL || t->k == K_STRING || t->k == K_SINGLE || t->k == K_FUNC)
            kerror(k, E1035, s->a->pos, "a value of type '%s' cannot be iterated", TS(t));
        if (s->h.op == TKC_FENUM) {
            if (s->nvars > 0)
                bindfor(k, &s->vars[0], TY_NUMBER);
            if (s->nvars > 1)
                bindfor(k, &s->vars[1], elem);
        } else if (s->nvars) {
            bindfor(k, &s->vars[0], elem);
        }
        break;
    }
    default: {
        TList src = exl(k, s->a, NULL), it;
        Ty *f = tresolve(k, first(&src));
        uint32_t i;
        iterationwrites(k, s, f, k->lastobject);
        if (src.n >= 2 || (f->k == K_FUNC && src.n == 1 && !src.tail))
            it = f->k == K_FUNC ? f->u.fn->ret : anyresults(k);
        else
            it = iterof(k, f, s->a->pos);
        for (i = 0; i < s->nvars; i++)
            bindfor(k, &s->vars[i], i == 0 ? tnonnil(k, at(&it, i)) : at(&it, i));
        break;
    }
    }
    block(k, s->body);
    k->nnar = mark;
    k->scopeto = saved;
}

/* Finite domains are checker-only: each atom is a literal or a resolved enum
   member. No payload solver, runtime tags or key-presence facts are added. */
typedef struct Cover {
    struct Cover *next;
    Ty *type;
    Mem *variant;
    uint32_t prior;
    int covered;
} Cover;

static int domain(K *k, Ty *t, Cover **out)
{
    uint32_t i;
    t = tresolve(k, t);
    kwork(k, KWORK_TYPES, 1);
    if (t->k == K_UNION) {
        if (k->recdepth >= 64)
            return 0;
        k->recdepth++;
        for (i = 0; i < t->u.set.n; i++)
            if (!domain(k, t->u.set.v[i], out)) {
                k->recdepth--;
                return 0;
            }
        k->recdepth--;
        return 1;
    }
    if (t->k == K_BOOL)
        return domain(k, tsingle(k, NULL, 0), out) && domain(k, tsingle(k, NULL, 1), out);
    if (t->k == K_CLASS && t->u.cls.c->kind == C_ENUM) {
        Class *cl = t->u.cls.c;
        cfill(k, cl);
        for (i = 0; i < cl->nmem; i++) {
            if (cl->mems[i].kind == M_CASE) {
                Cover *c = KNEW(k, Cover);
                memset(c, 0, sizeof *c);
                c->type = t;
                c->variant = &cl->mems[i];
                c->next = *out;
                *out = c;
            }
        }
        return 1;
    }
    if (t->k == K_NIL || t->k == K_SINGLE) {
        Cover *c = KNEW(k, Cover);
        memset(c, 0, sizeof *c);
        c->type = t;
        c->next = *out;
        *out = c;
        return 1;
    }
    return t->k == K_NEVER;
}

static Mem *patternvariant(K *k, const tkc_Pat *p, Class *cl)
{
    const tkc_Node *e = p->a;
    if (p->kind == TKC_PCASE) {
        Mem *m = cl ? cmember(k, cl, natom(k, p->name), 1) : NULL;
        return m && m->kind == M_CASE ? m : NULL;
    }
    if (p->kind != TKC_PEXPR || !e) return NULL;
    if (e->flags & TKC_NF_CASEVAL) {
        const tkc_Member *m = CAS(tkc_ECaseVal, e)->m;
        Class *owner = m && m->owner ? classfor(k, m->owner) : NULL;
        return owner ? cmember(k, owner, natom(k, m->name), 1) : NULL;
    }
    if (e->kind == TKC_EFIELD) {
        const tkc_EField *f = CAS(tkc_EField, e);
        Ty *owner = tresolve(k, objty(k, f->obj));
        Mem *m = owner->k == K_TYPEOBJ ? cmember(k, owner->u.cls.c, natom(k, f->name), 1) : NULL;
        return m && m->kind == M_CASE ? m : NULL;
    }
    return NULL;
}

static int equalpatternliteral(K *k, const tkc_Node *a, const tkc_Node *b)
{
    if (!a || !b || (a->flags & TKC_NF_CASEVAL) || a->kind != b->kind) return 0;
    switch (a->kind) {
    case TKC_ENIL: case TKC_ETRUE: case TKC_EFALSE: return 1;
    case TKC_ESTRING: return natom(k, CAS(tkc_EString, a)->s) == natom(k, CAS(tkc_EString, b)->s);
    case TKC_ENUMBER: return CAS(tkc_ENumber, a)->n == CAS(tkc_ENumber, b)->n;
    case TKC_EINTEGER: return CAS(tkc_EInteger, a)->i == CAS(tkc_EInteger, b)->i;
    default: return 0;
    }
}

static int patterncovers(K *k, const tkc_Pat *p, Cover *atom, Class *cl)
{
    uint32_t i;
    if (p->kind == TKC_PLET) return 1;
    if (p->kind == TKC_PIS) {
        const tkc_EType *ty = CAS(tkc_EType, p->a);
        Ty *t = ty->h.op ? tagtype(ty->h.op - 1) : NULL;
        Class *c = !t && ty->path ? classpath(k, k->cur, ty->path) : NULL;
        if (c) t = c->self;
        return t && tsub(k, atom->type, t);
    }
    if (atom->variant) {
        if (patternvariant(k, p, cl) != atom->variant) {
            const tkc_Member *m = atom->variant->m;
            if (p->kind != TKC_PEXPR || !p->a || !m || m->nassoc || (p->a->flags & TKC_NF_CASEVAL)) return 0;
            if (m->value) return equalpatternliteral(k, p->a, m->value);
            return p->a->kind == TKC_ESTRING && natom(k, CAS(tkc_EString, p->a)->s) == atom->variant->name;
        }
        if (p->kind == TKC_PEXPR && tresolve(k, atom->variant->t)->k == K_FUNC) return 0;
        if (p->kind == TKC_PCASE)
            for (i = 0; i < p->nbind; i++)
                if (p->binds[i].kind == TKC_PBEXPR) return 0;
        return 1;
    }
    if (p->kind == TKC_PEXPR && p->a && !(p->a->flags & TKC_NF_CASEVAL)) {
        Ty *t = literal(k, p->a);
        return (t->k == K_NIL || t->k == K_SINGLE) && tsub(k, t, atom->type);
    }
    return 0;
}

static int coverpattern(K *k, Cover *atoms, Class *cl, const tkc_Pat *p, int guarded)
{
    Cover *a;
    int matched = 0, fresh = 0;
    uint32_t prior = 0;
    for (a = atoms; a; a = a->next) {
        if (!patterncovers(k, p, a, cl) &&
            !(p->kind == TKC_PCASE && a->variant && patternvariant(k, p, cl) == a->variant)) continue;
        matched = 1;
        if (!a->covered) fresh = 1;
        else prior = a->prior;
    }
    if (matched && !fresh) {
        unsigned code = p->kind == TKC_PLET || guarded ? W1011 : W1025;
        uint32_t i;
        for (i = 0; i < p->nbind; i++)
            if (p->binds[i].kind == TKC_PBEXPR) code = W1011;
        uint32_t count = k->cur->nerr;
        kerror(k, code, p->pos, "switch pattern is already covered by an earlier case");
        if (k->cur->nerr > count) {
            Err *e = &k->cur->errs[k->cur->nerr - 1];
            e->related = KNEW(k, tkt_Evidence);
            e->related->chunk = k->cur->chunk;
            e->related->generation = k->cur->generation;
            e->related->start = prior;
            e->related->end = tkt_spanend(&k->cur->S, prior);
            e->related->kind = TKT_RELATED_EARLIER;
            e->nrelated = 1;
        }
    }
    for (a = atoms; a; a = a->next)
        if (a->variant) break;
    if (!matched && !a && p->kind == TKC_PEXPR && p->a && !(p->a->flags & TKC_NF_CASEVAL)) {
        Ty *t = literal(k, p->a);
        if (t->k == K_NIL || t->k == K_SINGLE) {
            kerror(k, W1011, p->pos, "switch pattern is outside the subject's finite domain");
            return 0;
        }
    }
    if (!guarded)
        for (a = atoms; a; a = a->next)
            if (!a->covered && patterncovers(k, p, a, cl)) {
                a->covered = 1;
                a->prior = p->pos;
            }
    return !matched || fresh;
}

static int sswitch(K *k, const tkc_SSwitch *s)
{
    Ty *subj = ex(k, s->subj, NULL), *sr = tresolve(k, subj);
    uint32_t i, j, m;
    int allexit = 1;
    Mutation *base = k->mutations, *joined = base;
    Alias *abase = k->aliases, *ajoined = abase;
    int acontinuing = 0;
    Cover *atoms = NULL, *atom;
    int finite = domain(k, sr, &atoms);
    Ty *nonoptional = tresolve(k, tnonnil(k, sr));
    Class *enumclass = nonoptional->k == K_CLASS && nonoptional->u.cls.c->kind == C_ENUM
                       ? nonoptional->u.cls.c : NULL;
    const tkc_Local *l;
    const tkc_Name *field;
    for (i = 0; i < s->ncase; i++) {
        const tkc_Case *c = &s->cases[i];
        k->mutations = base;
        k->aliases = abase;
        uint32_t mark = k->nnar;
        int reachable = !finite;
        for (j = 0; j < c->npat; j++) {
            const tkc_Pat *p = &c->pats[j];
            if (finite) reachable |= coverpattern(k, atoms, enumclass, p, c->where != NULL);
            switch (p->kind) {
            case TKC_PEXPR:
                ex(k, p->a, subj);
                break;
            case TKC_PRANGE:
                ex(k, p->a, NULL);
                ex(k, p->b, NULL);
                break;
            case TKC_PLET:
                if (p->bind.local)
                    setvar(k, p->bind.local, subj, NULL);
                break;
            case TKC_PIS: {
                const tkc_EType *ty = CAS(tkc_EType, p->a);
                Ty *T = ty->h.op ? tagtype(ty->h.op - 1) : NULL;
                if (T == NULL && ty->path) {
                    Class *cl = classpath(k, k->cur, ty->path);
                    if (cl)
                        T = cl->self;
                }
                if (T && c->npat == 1 && keyof(s->subj, &l, &field))
                    narrowto(k, s->subj, refine(k, keyty(k, l, field), T, 1));
                break;
            }
            case TKC_PCASE: {
                /* .circle(let r): the associated values' types, when the
                   subject's enum is known. */
                Class *cl = enumclass;
                Mem *cm = cl ? cmember(k, cl, natom(k, p->name), 1) : NULL;
                Fn *cf = cm && tresolve(k, cm->t)->k == K_FUNC ? tresolve(k, cm->t)->u.fn : NULL;
                if (cl && cm == NULL)
                    kerror(k, E1028, p->pos, "enum '%s' has no case '%s'", cl->name->s, p->name->data);
                for (m = 0; m < p->nbind; m++) {
                    const tkc_PatBind *pb = &p->binds[m];
                    Ty *bt = cf && m < cf->par.n ? cf->par.v[m] : TY_ANY;
                    if (pb->kind == TKC_PBLET && pb->b.local)
                        setvar(k, pb->b.local, bt, NULL);
                    else if (pb->kind == TKC_PBEXPR)
                        ex(k, pb->e, bt);
                }
                break;
            }
            default:
                break;
            }
        }
        if (c->where) {
            ex(k, c->where, NULL);
            narrow(k, c->where, 1);
        }
        if (!reachable) kfact(k, c->body, NULL, c->pos, FACT_COVERAGE, FACT_PROVEN, 2);
        if (!block(k, c->body) && reachable) {
            Mutation *branch = k->mutations;
            ajoined = acontinuing ? aliasjoin(k, ajoined, k->aliases, abase) : k->aliases;
            acontinuing = 1;
            k->mutations = joined;
            mutationjoin(k, branch, base);
            joined = k->mutations;
            allexit = 0;
        }
        k->nnar = mark;
    }
    {
        int remaining = !finite;
        for (atom = atoms; finite && atom; atom = atom->next)
            remaining |= !atom->covered;
        if (!remaining) kfact(k, &s->h, subj, s->h.pos, FACT_COVERAGE, FACT_PROVEN, 1);
        k->mutations = base;
        k->aliases = abase;
        if (s->dflt) {
            if (!remaining) kerror(k, W1011, s->dflt->pos, "default is unreachable: earlier cases cover the finite domain");
            if (!block(k, s->dflt) && remaining) {
                Mutation *branch = k->mutations;
                ajoined = acontinuing ? aliasjoin(k, ajoined, k->aliases, abase) : k->aliases;
                acontinuing = 1;
                k->mutations = joined;
                mutationjoin(k, branch, base);
                joined = k->mutations;
                allexit = 0;
            }
        } else if (remaining) {
            ajoined = acontinuing ? aliasjoin(k, ajoined, abase, abase) : abase;
            acontinuing = 1;
            allexit = 0;
            for (atom = atoms; finite && atom; atom = atom->next) {
                if (!atom->covered) {
                    kerror(k, E1003, s->h.pos, "switch does not cover %s%s%s",
                           atom->variant ? atom->type->u.cls.c->name->s : TS(atom->type),
                           atom->variant ? "." : "", atom->variant ? atom->variant->name->s : "");
                    break;
                }
            }
        }
    }
    k->mutations = joined;
    k->aliases = ajoined;
    return allexit;
}

static void stype(K *k, const tkc_SType *s);
static void sfunc(K *k, const tkc_SFunc *s);

static int stmtinner(K *k, const tkc_Node *s);

static int stmt(K *k, const tkc_Node *s)
{
    if (!k->record || k->quiet) return stmtinner(k, s);
    int ends = stmtinner(k, s);
    if (ends) kfact(k, s, NULL, s->pos, FACT_REACH, FACT_PROVEN, ends);
    return ends;
}

/* UnusedResult (docs/language/functions.md#results-that-may-be-ignored): a
   call statement discards every result of a known, non-empty contract. */
static void unusedresult(K *k, const tkc_Node *e)
{
    const tkc_ECall *c;
    const Fn *f;
    uint32_t i;
    int known = 0;
    while (e->kind == TKC_EUNARY && (e->op == TKC_UAWAIT || e->op == TKC_UTRY))
        e = CAS(tkc_EUnary, e)->e;
    if (e->kind != TKC_ECALL) return;
    c = CAS(tkc_ECall, e);
    if (c->h.res == TKC_CCTOR) {
        /* docs/language/functions.md#results-that-may-be-ignored */
        Class *cl = c->type ? classfor(k, c->type) : NULL;
        if (cl && cl->name)
            kerror(k, W1001, c->h.pos, "the new '%s' is unused; use it, or write 'let _ =' to discard it", cl->name->s);
        return;
    }
    if (c->h.res == TKC_CSUPER && c->fn->kind == TKC_ESUPER &&
        strcmp(CAS(tkc_EField, c->fn)->name->data, "__init") == 0)
        return; /* super.init(...) runs the parent's initializer on self */
    if (k->appliedcall != c || !(f = k->appliedfn) || f->discardable) return;
    for (i = 0; i < f->ret.n; i++) {
        Ty *t = tresolve(k, f->ret.v[i]);
        if (t->k == K_NEVER) return;
        if (!tisany(t) && t->k != K_UNKNOWN && t->k != K_GENERIC && t->k != K_GPACK && t->k != K_NIL) known = 1;
    }
    if (!known) return;
    if (f->name)
        kerror(k, W1001, c->h.pos, "the result of '%s' is unused; use it, or write 'let _ =' to discard it", f->name->s);
    else
        kerror(k, W1001, c->h.pos, "the call's result is unused; use it, or write 'let _ =' to discard it");
}

static int stmtinner(K *k, const tkc_Node *s)
{
    kwork(k, KWORK_AST, 1);
    uint32_t mark;
    switch (s->kind) {
    case TKC_SLOCAL:
        slocal(k, CAS(tkc_SLocal, s));
        return 0;
    case TKC_SASSIGN:
        sassign(k, CAS(tkc_SAssign, s));
        return 0;
    case TKC_SEXPR: {
        const tkc_Node *e = CAS(tkc_SExpr, s)->e;
        if (expands(e)) {
            TList l;
            if (k->probe) k->readnarrowed = 0;
            k->appliedcall = NULL;
            l = exl(k, e, NULL);
            if (k->probe) probevalue(k, e, first(&l), FACT_CONTRACT); /* a call statement is selectable too */
            if (l.n == 1 && tresolve(k, l.v[0])->k == K_NEVER)
                return 1;
            unusedresult(k, e);
        } else {
            ex(k, e, NULL);
        }
        return tkt_exitcall(e);
    }
    case TKC_SRETURN:
        sreturn(k, CAS(tkc_EList, s));
        return 1;
    case TKC_SBREAK: case TKC_SCONTINUE:
        return 1;
    case TKC_STHROW:
        ex(k, CAS(tkc_SExpr, s)->e, NULL);
        if (!k->quiet && unhandled(k))
            kerror(k, E1163, s->pos, "this throw leaves '%s', which is not declared throws: catch the error or declare it throws",
                   k->fn->f->name ? k->fn->f->name->data : "this closure");
        return 1;
    case TKC_SIF: {
        const tkc_SIf *x = CAS(tkc_SIf, s);
        int a, b = 0;
        Mutation *base, *yes, *no;
        Alias *abase, *ayes, *ano, *ajoined;
        uint64_t before;
        uint32_t i, promoted;
        mark = k->nnar;
        conds(k, x->conds, x->n);
        base = k->mutations;
        abase = k->aliases;
        before = k->mutationserial;
        a = block(k, x->body);
        yes = k->mutations;
        ayes = k->aliases;
        k->aliases = abase;
        k->mutations = base;
        k->nnar = mark;
        /* else: the opposite of a single condition */
        if (x->n == 1 && !x->conds[0].bind)
            narrow(k, x->conds[0].e, 0);
        if (x->orelse) {
            if (x->orelse->kind == TKC_SIF)
                b = stmt(k, x->orelse);
            else
                b = block(k, x->orelse);
        }
        k->nnar = mark;
        no = k->mutations;
        ano = k->aliases;
        k->aliases = a ? ano : b ? ayes : aliasjoin(k, ayes, ano, abase);
        k->mutations = base;
        if (!a) mutationjoin(k, yes, base);
        if (!b) mutationjoin(k, no, base);
        /* Promoted facts predate branch writes; disjoint writes preserve them. */
        promoted = k->nnar;
        ajoined = k->aliases;
        k->aliases = abase;
        if (a && !b && x->n == 1 && !x->conds[0].bind)
            narrow(k, x->conds[0].e, 0);
        else if (b && !a && x->orelse && x->orelse->kind != TKC_SIF) {
            for (i = 0; i < x->n; i++)
                if (!x->conds[i].bind)
                    narrow(k, x->conds[i].e, 1);
        }
        for (i = promoted; i < k->nnar; i++) k->nar[i].mutation = before;
        k->aliases = ajoined;
        return tkt_flowbranches(a, b);
    }
    case TKC_SGUARD: {
        const tkc_SIf *x = CAS(tkc_SIf, s);
        uint32_t m2;
        Mutation *base;
        Alias *abase;
        /* The else block runs when a condition fails. */
        m2 = k->nnar;
        {
            int quiet = k->quiet;
            uint32_t i;
            for (i = 0; i < x->n; i++)
                if (x->conds[i].bind) {
                    (void)quiet;
                }
        }
        if (x->n == 1 && !x->conds[0].bind) {
            ex(k, x->conds[0].e, NULL);
            base = k->mutations;
            abase = k->aliases;
            narrow(k, x->conds[0].e, 0);
            block(k, x->body);
            k->mutations = base;
            k->aliases = abase;
            k->nnar = m2;
            narrow(k, x->conds[0].e, 1);
        } else {
            conds(k, x->conds, x->n);
            {
                uint32_t m3 = k->nnar;
                base = k->mutations;
                abase = k->aliases;
                block(k, x->body);
                k->mutations = base;
                k->aliases = abase;
                k->nnar = m3;
            }
        }
        return 0;
    }
    case TKC_SWHILE: {
        const tkc_SIf *x = CAS(tkc_SIf, s);
        Alias *abase = k->aliases;
        aliasforgetwrites(k, x->body);
        mark = k->nnar;
        conds(k, x->conds, x->n);
        block(k, x->body);
        k->aliases = aliasjoin(k, abase, k->aliases, abase);
        k->nnar = mark;
        if (x->n == 1 && !x->conds[0].bind)
            narrow(k, x->conds[0].e, 0);
        return 0;
    }
    case TKC_SREPEAT: {
        const tkc_SRepeat *x = CAS(tkc_SRepeat, s);
        aliasforgetwrites(k, x->body);
        mark = k->nnar;
        stmts(k, x->body);
        ex(k, x->cond, NULL);
        k->nnar = mark;
        return 0;
    }
    case TKC_SFOR: {
        Alias *abase = k->aliases;
        aliasforgetwrites(k, CAS(tkc_SFor, s)->body);
        sfor(k, CAS(tkc_SFor, s));
        k->aliases = aliasjoin(k, abase, k->aliases, abase);
        return 0;
    }
    case TKC_SSWITCH:
        return sswitch(k, CAS(tkc_SSwitch, s));
    case TKC_SDO: {
        const tkc_SDo *x = CAS(tkc_SDo, s);
        uint32_t i;
        Mutation *base = k->mutations, *allbase = k->allmutations, *bodyall, *normal, *m;
        Alias *abase = k->aliases, *anormal, *handlerbase;
        int exits, all = 0;
        for (i = 0; i < x->ncatch; i++) all |= x->catches[i].type == NULL;
        if (all && k->fn) k->fn->handled++;
        exits = block(k, x->body);
        if (all && k->fn) k->fn->handled--;
        int acontinuing = !exits;
        anormal = exits ? abase : k->aliases;
        k->aliases = abase;
        aliasforgetwrites(k, x->body);
        handlerbase = k->aliases;
        normal = exits ? base : k->mutations;
        bodyall = k->allmutations;
        for (i = 0; i < x->ncatch; i++) {
            const tkc_Catch *c = &x->catches[i];
            Ty *t = TY_ANY;
            if (c->type) {
                const tkc_EType *ty = CAS(tkc_EType, c->type);
                Class *cl = ty->path ? classpath(k, k->cur, ty->path) : NULL;
                if (cl)
                    t = cl->self;
                else if (ty->h.op && tagtype(ty->h.op - 1))
                    t = tagtype(ty->h.op - 1);
            }
            k->mutations = base;
            k->aliases = handlerbase;
            /* A handler observes every possible write before the exceptional exit. */
            for (m = bodyall; m && m != allbase; m = m->allnext) {
                Mutation *copy = KNEW(k, Mutation);
                kwork(k, KWORK_AST, 1);
                *copy = *m;
                copy->next = k->mutations;
                k->mutations = copy;
            }
            setvar(k, c->bind.local, t, NULL);
            if (!block(k, c->body)) {
                Mutation *handler = k->mutations;
                anormal = acontinuing ? aliasjoin(k, anormal, k->aliases, abase) : k->aliases;
                acontinuing = 1;
                k->mutations = normal;
                mutationjoin(k, handler, base);
                normal = k->mutations;
                exits = 0;
            }
        }
        k->mutations = normal;
        k->aliases = anormal;
        return exits && x->ncatch > 0;
    }
    case TKC_SBLOCK:
        return block(k, s);
    case TKC_SFUNC:
        sfunc(k, CAS(tkc_SFunc, s));
        return 0;
    case TKC_STYPE:
        stype(k, CAS(tkc_SType, s));
        return 0;
    case TKC_SIMPORT: {
        const tkc_SImport *x = CAS(tkc_SImport, s);
        Import *im;
        Ty *t = TY_ANY;
        int sub = 0;
        for (im = k->cur->imports; im; im = im->next)
            if (im->decl == x) {
                t = im->module;
                sub = im->sub;
            }
        if (t == TY_ANY && !k->cur->imports)
            t = x->path ? importpath(k, k->cur, x->path->data, NULL, NULL) : importname(k, x->module ? x->module->data : x->b.name->data);
        /* A namespace's module is the selection itself. Uses read it as a field
           of the shared root, so the root holds each selected module, or the
           whole namespace after an explicit import of it
           (docs/language/modules.md#sub-modules). */
        if (!sub) {
            setvar(k, x->root, t, NULL);
        } else {
            Var *rv = x->first ? NULL : (Var *)pget(&k->vars, x->root);
            Ty *rt = rv ? tresolve(k, rv->t) : NULL;
            if (rt == NULL || rt->k != K_TABLE) {
                rt = ttable(k, 0);
                rt->u.tab->name = atom(k, x->module->data, strlen(x->module->data));
            }
            saddfield(k, rt->u.tab, natom(k, x->b.name), t);
            setvar(k, x->root, rt, NULL);
        }
        if (x->module && !sub) {
            Atom *name = natom(k, x->b.name);
            Ty *mt = tresolve(k, t);
            /* A name the module declares only as a type serves annotations; a
               read of it as a value is checked at the read
               (docs/language/modules.md#selective-imports). */
            if (mt->k == K_TABLE && !sfield(mt->u.tab, name) && moduletype(k, t, name))
                t = TY_ANY;
            else
                t = member(k, t, name, x->b.pos, 0, NULL, NULL);
        }
        setvar(k, x->b.local, t, NULL);
        adddecl(k, x->b.pos, x->b.name->len, t, x->b.pos, RK_MODULE, 0);
        return 0;
    }
    default:
        return 0;
    }
}

/* ---- Functions and declared types. ---- */

typedef struct Pending {
    struct Pending *next;
    const tkc_Func *f;
    Fn *sig;
    Class *cls;
    int init;
} Pending;

static void checkbody(K *k, const tkc_Func *f, Fn *sig, Class *cls, int init, TList *ret)
{
    FnCtx fc, *up = k->fn;
    uint32_t i, n = 0, mark = k->nnar, gmark = k->ngscope, saved = k->scopeto;
    TList inferred;
    const tkc_Node *savedawait = k->awaited;
    uint32_t savedtry = k->trydepth;
    Mutation *savedmutations = k->mutations, *savedall = k->allmutations;
    Alias *savedaliases = k->aliases;
    ObjectView *savedviews = k->objectviews;
    const void *savedobject = k->lastobject;
    const Mutation *savedread = k->readmutation, *savederror = k->errorwrite;
    if (!k->quiet) ksummary(k, k->cur, f);
    memset(&fc, 0, sizeof fc);
    memset(&inferred, 0, sizeof inferred);
    fc.up = up;
    fc.f = f;
    fc.ret = ret;
    fc.async = (f->flags & (TKC_FF_ASYNC | TKC_FF_TASKBODY)) != 0;
    fc.cls = cls;
    fc.init = init;
    fc.ctxret = k->ctxret;
    fc.immediate = pget(&k->immediates, f) != NULL;
    k->ctxret = 0;
    if (!ret)
        fc.inferredall = &inferred;
    k->fn = &fc;
    k->readmutation = k->errorwrite = NULL;
    k->awaited = NULL;
    k->trydepth = 0;
    if (k->record && f->body)
        k->scopeto = blockend(k, f->body->pos);
    if (cls)
        for (i = 0; i < cls->ngen; i++)
            gpush(k, cls->gen[i]);
    for (i = 0; i < sig->ngen; i++)
        gpush(k, sig->gen[i]);
    for (i = 0; i < f->nparams; i++) {
        const tkc_Param *pa = &f->params[i];
        Ty *t, *decl = NULL;
        if (pa->flags & TKC_PF_VARIADIC) {
            t = tarray(k, sig->par.tail ? sig->par.tail : TY_ANY); /* packed as [...] */
        } else {
            decl = annot(k, k->cur, TKC_ANN_BIND, pa->b.pos);
            t = n < sig->par.n ? sig->par.v[n] : TY_ANY;
            if (pa->def && decl)
                t = decl; /* the default fills nil */
            if (pa->def) {
                Ty *d = ex(k, pa->def, t);
                expect(k, pa->def->pos, d, decl ? decl : t);
            }
            n++;
        }
        if (pa->b.local) {
            setvar(k, pa->b.local, t, t);
            /* A hint for a closure's own named parameter without a type. */
            adddecl(k, pa->b.pos, pa->b.name ? pa->b.name->len : 0, t, pa->b.pos, RK_LOCAL,
                    !decl && !(pa->flags & TKC_PF_VARIADIC) && (f->flags & TKC_FF_CLOSURE) &&
                    !(f->flags & TKC_FF_DOLLAR) ? RF_INFER : 0);
        }
    }
    if (sig->contracts && !k->quiet)
        seedrequires(k, f, sig);
    if (f->body) {
        block(k, f->body);
        kdefinite(k, f->body);
    }
    if (!ret) {
        /* Closures with a known context keep their inferred results. */
        if (fc.returns == 0)
            inferred.n = 0, inferred.tail = NULL, inferred.v = (Ty **)karena(k, sizeof(Ty *));
        if ((f->flags & TKC_FF_CLOSURE) && !ann(k->cur, TKC_ANN_RET, f->pos)) {
            Fn *s = (Fn *)pget(&k->fns, f);
            if (s)
                s->ret = inferred;
        }
    } else if (ret->n > 0 && fc.returns == 0 && !(f->flags & TKC_FF_INIT) && f->body &&
               CAS(tkc_EList, f->body)->n > 0) {
        uint32_t j;
        int allopt = 1;
        for (j = 0; j < ret->n; j++)
            allopt &= tmaynil(k, ret->v[j]) || tisany(tresolve(k, ret->v[j])) || tresolve(k, ret->v[j])->k == K_NEVER;
        if (!allopt && !(ret->n == 1 && tresolve(k, ret->v[0])->k == K_NEVER)) {
            /* a body that only throws or loops forever is fine; ImplicitReturn lints the rest */
        }
    }
    k->ngscope = gmark;
    k->nnar = mark;
    k->fn = up;
    k->awaited = savedawait;
    k->trydepth = savedtry;
    k->mutations = savedmutations;
    k->allmutations = savedall;
    k->aliases = savedaliases;
    k->objectviews = savedviews;
    k->lastobject = savedobject;
    k->readmutation = savedread;
    k->errorwrite = savederror;
    k->scopeto = saved;
}

static void queue(K *k, const tkc_Func *f, Fn *sig, Class *cls, int init)
{
    Pending *p = KNEW(k, Pending);
    p->f = f;
    p->sig = sig;
    p->cls = cls;
    p->init = init;
    p->next = k->pending;
    k->pending = p;
}

static void funcbody(K *k, const tkc_Func *f, Fn *sig, Class *cls, int init)
{
    int annotated = ann(k->cur, TKC_ANN_RET, f->pos) != NULL || (f->flags & TKC_FF_INIT);
    if (k->fn == NULL || (k->fn->f && k->fn->f->parent == NULL && k->fn->f == k->cur->S.main)) {
        queue(k, f, sig, cls, init);
        return;
    }
    checkbody(k, f, sig, cls, init, annotated && !(f->flags & TKC_FF_INIT) ? &sig->ret : NULL);
}

static void sfunc(K *k, const tkc_SFunc *s)
{
    Fn *sig = sigof(k, k->cur, s->f, NULL);
    Ty *t = tfunc(k, sig);
    if (s->npath == 1) {
        if (s->b.local) {
            setvar(k, s->b.local, t, NULL);
            adddecl(k, s->b.pos, s->b.name->len, t, s->b.pos, RK_LOCAL, 0);
        }
    } else if (s->target) {
        assignto(k, s->target, t, s->h.pos, NULL, NULL);
    }
    funcbody(k, s->f, sig, NULL, 0);
}

/* A member of c or its parents, not of its protocols. */
static Mem *cownmember(K *k, Class *c, Atom *name, int statics)
{
    uint32_t i;
    for (; c; c = c->parent) {
        cfill(k, c);
        for (i = 0; i < c->nmem; i++) {
            Mem *m = &c->mems[i];
            int st = m->kind == M_STATIC || m->kind == M_CASE;
            if (m->name == name && m->kind != M_INIT && m->kind != M_OP && st == statics)
                return m;
        }
    }
    return NULL;
}

static void checkoverrideattrs(K *k, const Mem *impl, const Mem *base, const char *ownername)
{
    Ty *it = tresolve(k, impl->t), *bt = tresolve(k, base->t);
    const Fn *ifn, *bfn;
    uint32_t i;
    if (it->k != K_FUNC || bt->k != K_FUNC) return;
    ifn = it->u.fn;
    bfn = bt->u.fn;
    if ((bfn->attrs & FN_PURE) && !(ifn->attrs & FN_PURE))
        kerrorrel(k, E1182, impl->pos, base->file, base->pos, TKT_RELATED_DECLARED,
                  "'%s' must be '@pure' to satisfy '%s.%s'", impl->name->s, ownername, base->name->s);
    if ((bfn->attrs & FN_NOTHROW) && ifn->throws)
        kerrorrel(k, E1182, impl->pos, base->file, base->pos, TKT_RELATED_DECLARED,
                  "'%s' cannot be 'throws' because '%s.%s' is '@nothrow'", impl->name->s, ownername, base->name->s);
    if ((bfn->attrs & FN_BOUNDED) && !(ifn->attrs & FN_BOUNDED))
        kerrorrel(k, E1182, impl->pos, base->file, base->pos, TKT_RELATED_DECLARED,
                  "'%s' must be '@bounded' to satisfy '%s.%s'", impl->name->s, ownername, base->name->s);
    for (i = 0; i < bfn->forbids.n; i++) {
        Atom *ef = bfn->forbids.v[i];
        if (efhas(&ifn->effects, ef) || !efhas(&ifn->forbids, ef)) {
            if (efhas(&ifn->effects, ef))
                kerrorrel(k, E1182, impl->pos, base->file, base->pos, TKT_RELATED_DECLARED,
                          "'%s' declares '@effect(%s)', which is forbidden by '%s.%s'",
                          impl->name->s, ef->s, ownername, base->name->s);
            else if (!(ifn->attrs & FN_PURE))
                kerrorrel(k, E1182, impl->pos, base->file, base->pos, TKT_RELATED_DECLARED,
                          "'%s' must preserve '@forbid(%s)' from '%s.%s'",
                          impl->name->s, ef->s, ownername, base->name->s);
        }
    }
    checkoverridecontracts(k, impl, base, ownername);
}

static void conformance(K *k, Class *c)
{
    uint32_t i, j;
    cfill(k, c);
    for (i = 0; i < c->nproto; i++) {
        Class *p = c->protos[i];
        cfill(k, p);
        for (j = 0; j < p->nmem; j++) {
            Mem *req = &p->mems[j], *impl;
            if (req->kind == M_OP || req->kind == M_INIT)
                continue;
            impl = cownmember(k, c, req->name, req->kind == M_STATIC);
            if (impl == NULL && !c->openparent)
                kerror(k, E1037, c->pos, "'%s' does not implement '%s' of protocol '%s'", c->name->s, req->name->s,
                       p->name->s);
            else if (impl && (req->kind == M_METHOD || req->kind == M_STATIC)) {
                checkoverrideattrs(k, impl, req, p->name->s);
                if (mutates(impl) && !mutates(req))
                    kerrorrel(k, E1182, impl->pos, req->file, req->pos, TKT_RELATED_DECLARED,
                              "'%s' cannot be 'mutating' because '%s.%s' is not", impl->name->s, p->name->s,
                              req->name->s);
            }
        }
    }
    if (c->parent) {
        for (i = 0; i < c->nmem; i++) {
            Mem *m = &c->mems[i];
            Mem *pm;
            if (m->kind != M_METHOD)
                continue;
            pm = cmember(k, c->parent, m->name, 0);
            if (pm && pm->kind == M_METHOD && !m->override && pm->file != c->file)
                kerror(k, E1038, m->pos, "'%s' overrides a method of '%s': declare it override", m->name->s,
                       c->parent->name->s);
            else if (!pm && m->override && c->parent->file != c->file)
                kerror(k, E1039, m->pos, "'%s' overrides nothing in '%s'", m->name->s, c->parent->name->s);
            if (pm && pm->kind == M_METHOD)
                checkoverrideattrs(k, m, pm, c->parent->name->s);
        }
    }
}

static void stype(K *k, const tkc_SType *s)
{
    Class *c;
    uint32_t i;
    if (s->h.op == TKC_TEXTENSION) {
        tkc_EName n;
        memset(&n, 0, sizeof n);
        n.h.kind = TKC_ENAME;
        n.name = s->name;
        c = classpath(k, k->cur, &n.h);
    } else {
        c = mkclass(k, k->cur, s);
    }
    if (s->b.local && s->h.op != TKC_TEXTENSION && c) {
        setvar(k, s->b.local, c->typeobj, NULL);
        adddecl(k, s->b.pos, s->name->len, c->self, s->b.pos, RK_TYPE, 0);
    }
    if (c == NULL || s->h.op == TKC_TPROTOCOL)
        return;
    cfill(k, c);
    if (s->h.op != TKC_TEXTENSION)
        conformance(k, c);
    for (i = 0; i < s->nmem; i++) {
        const tkc_Member *m = &s->mems[i];
        switch (m->kind) {
        case TKC_MPROP:
            if (m->value) {
                Ty *want = annot(k, k->cur, TKC_ANN_BIND, m->pos);
                Ty *v = ex(k, m->value, want);
                if (want)
                    expect(k, m->value->pos, v, want);
            }
            if (k->record) {
                Mem *x = cmember(k, c, natom(k, m->name), (m->flags & TKC_MF_STATIC) != 0);
                adddecl(k, m->pos, m->name->len, x ? x->t : TY_ANY, m->pos, RK_FIELD, 0);
            }
            break;
        case TKC_MCASE:
            if (k->record && m->name) {
                Mem *x = cmember(k, c, natom(k, m->name), 1);
                adddecl(k, m->pos, m->name->len, x ? x->t : c->self, m->pos, RK_FIELD, RF_CASE);
            }
            break;
        case TKC_MFUNC: case TKC_MOP: case TKC_MINIT: case TKC_MDEINIT: {
            Fn *sig = sigof(k, k->cur, m->f, c);
            if (k->record && m->kind == TKC_MFUNC) {
                uint32_t len, np = namepos(k, m->pos, &len);
                adddecl(k, np, len, tfunc(k, sig), m->pos, RK_FIELD, 0);
            }
            funcbody(k, m->f, sig, c, m->kind == TKC_MINIT);
            break;
        }
        case TKC_MSUBSCRIPT:
            if (m->f)
                funcbody(k, m->f, sigof(k, k->cur, m->f, c), c, 0);
            if (m->f2)
                funcbody(k, m->f2, sigof(k, k->cur, m->f2, c), c, 0);
            break;
        default:
            break;
        }
    }
}

/* ---- Files. ---- */

static int byerrpos(const void *a, const void *b)
{
    const Err *x = (const Err *)a, *y = (const Err *)b;
    return x->pos < y->pos ? -1 : x->pos > y->pos;
}

/* The module value: public declarations as a sealed shape, or what the
   module returns. */
static Ty *exports(K *k, File *f, Ty *returned)
{
    const tkc_EList *b = CAS(tkc_EList, f->S.main->body);
    Ty *m;
    uint32_t i, j;
    int any = 0;
    if (returned)
        return returned;
    m = ttable(k, 0);
    {
        /* Named after the file, for messages. */
        const char *base = strrchr(f->chunk, '/'), *dot;
        base = base ? base + 1 : f->chunk[0] == '@' ? f->chunk + 1 : f->chunk;
        dot = strrchr(base, '.');
        m->u.tab->name = atom(k, base, dot ? (size_t)(dot - base) : strlen(base));
    }
    for (i = 0; i < b->n; i++) {
        const tkc_Node *s = b->items[i];
        Field *fl;
        if (!(s->flags & TKC_NF_PUBLIC))
            continue;
        any = 1;
        switch (s->kind) {
        case TKC_SLOCAL: {
            const tkc_SLocal *x = CAS(tkc_SLocal, s);
            for (j = 0; j < x->nt; j++) {
                fl = saddfield(k, m->u.tab, natom(k, x->targets[j].name),
                               x->targets[j].local ? localdecl(k, x->targets[j].local) : TY_ANY);
                fl->file = f;
                fl->pos = x->targets[j].pos;
                fl->acc = (x->h.op & TKC_BIND_LET) ? ACC_LET : ACC_VAR;
            }
            break;
        }
        case TKC_SFUNC: {
            const tkc_SFunc *x = CAS(tkc_SFunc, s);
            if (x->npath == 1) {
                fl = saddfield(k, m->u.tab, natom(k, x->b.name), tfunc(k, sigof(k, f, x->f, NULL)));
                fl->file = f;
                fl->pos = x->b.pos;
                fl->acc = ACC_LET;
            }
            break;
        }
        case TKC_STYPE: {
            const tkc_SType *x = CAS(tkc_SType, s);
            Class *c = classfor(k, x);
            if (c && x->h.op != TKC_TPROTOCOL) {
                fl = saddfield(k, m->u.tab, c->name, c->typeobj);
                fl->file = f;
                fl->pos = x->b.pos;
                fl->acc = ACC_LET;
            }
            break;
        }
        default:
            break;
        }
    }
    (void)any;
    return m;
}

/* Verifies @pure, @bounded, and @forbid(...) against solved summaries in f. */
static void checkfnattrs(K *k, File *f)
{
    Summary *s;
    for (s = f->summaries; s; s = s->next) {
        Fn *fn;
        const char *fname;
        uint32_t i;
        if (s->bodyunknown || !s->decl) continue;
        fn = (Fn *)pget(&k->fns, s->decl);
        if (!fn) continue;
        if (!(fn->attrs & (FN_PURE | FN_BOUNDED)) && fn->forbids.n == 0) continue;
        fname = s->decl->name ? s->decl->name->data : "this closure";
        if (fn->attrs & FN_PURE) {
            if (s->effects & SUMMARY_MUTATES_OUTER)
                kerror(k, E1177, s->mutpos ? s->mutpos : s->decl->pos,
                       "'%s' is '@pure' and cannot mutate outer, captured, module, or parameter state", fname);
            if (s->effects & SUMMARY_SUSPENDS)
                kerror(k, E1177, s->decl->pos, "'%s' is '@pure' and cannot suspend", fname);
            if (s->hosteffects.n > 0) {
                uint32_t hi;
                int nonalloc = -1;
                for (hi = 0; hi < s->hosteffects.n; hi++) {
                    if (s->hosteffects.v[hi] != k->a_alloc) {
                        nonalloc = (int)hi;
                        break;
                    }
                }
                if (nonalloc >= 0) {
                    File *evf = s->hosteffectfile ? s->hosteffectfile[nonalloc] : s->file;
                    uint32_t evp = s->hosteffectpos ? s->hosteffectpos[nonalloc] : s->decl->pos;
                    uint32_t pos = s->hosteffecthere && s->hosteffecthere[nonalloc] ? s->hosteffecthere[nonalloc] : s->decl->pos;
                    kerrorrel(k, E1177, pos, evf, evp, TKT_RELATED_CAUSE,
                              "'%s' is '@pure' and cannot perform effect '%s'", fname, s->hosteffects.v[nonalloc]->s);
                }
            }
            if (s->effects & SUMMARY_CALLS_IMPURE) {
                if (s->impurename)
                    kerror(k, E1177, s->impurepos ? s->impurepos : s->decl->pos,
                           "'%s' is '@pure' and cannot call non-'@pure' function '%s'", fname, s->impurename->s);
                else
                    kerror(k, E1177, s->impurepos ? s->impurepos : s->decl->pos,
                           "'%s' is '@pure' and cannot call a non-'@pure' function", fname);
            }
        }
        if (fn->attrs & FN_BOUNDED) {
            if (s->effects & SUMMARY_UNBOUNDED)
                kerror(k, E1178, s->unboundedpos ? s->unboundedpos : s->decl->pos,
                       "'%s' is '@bounded' and cannot contain a 'while' or 'repeat' loop", fname);
            if (s->effects & SUMMARY_RECURSIVE)
                kerror(k, E1178, s->recursivepos ? s->recursivepos : s->decl->pos,
                       "'%s' is '@bounded' and cannot be recursive", fname);
            if (s->effects & SUMMARY_CALLS_UNBOUNDED) {
                if (s->unboundedname)
                    kerror(k, E1178, s->unboundedcallpos ? s->unboundedcallpos : s->decl->pos,
                           "'%s' is '@bounded' and cannot call non-'@bounded' function '%s'", fname, s->unboundedname->s);
                else
                    kerror(k, E1178, s->unboundedcallpos ? s->unboundedcallpos : s->decl->pos,
                           "'%s' is '@bounded' and cannot call a non-'@bounded' function", fname);
            }
        }
        for (i = 0; i < fn->forbids.n; i++) {
            Atom *ef = fn->forbids.v[i];
            uint32_t hi;
            for (hi = 0; hi < s->hosteffects.n; hi++) {
                if (s->hosteffects.v[hi] == ef) {
                    File *evf = s->hosteffectfile ? s->hosteffectfile[hi] : s->file;
                    uint32_t evp = s->hosteffectpos ? s->hosteffectpos[hi] : s->decl->pos;
                    uint32_t pos = s->hosteffecthere && s->hosteffecthere[hi] ? s->hosteffecthere[hi] : s->decl->pos;
                    int indirect = (evf != f || evp != pos);
                    kerrorrel(k, E1179, pos, evf, evp, TKT_RELATED_CAUSE,
                              "'%s' forbids effect '%s', which is performed %s",
                              fname, ef->s, indirect ? "transitively here" : "here");
                    break;
                }
            }
        }
    }
}

void checkfile(K *k, File *f)
{
    File *saved = k->cur;
    FnCtx *savedfn = k->fn;
    Pending *savedp = k->pending;
    Mutation *savedmutations = k->mutations, *savedall = k->allmutations;
    Alias *savedaliases = k->aliases;
    ObjectView *savedviews = k->objectviews;
    const void *savedobject = k->lastobject;
    const Mutation *savedread = k->readmutation, *savederror = k->errorwrite;
    uint32_t savednar = k->nnar, savedg = k->ngscope, sscope = k->scopeto;
    FnCtx top;
    TList inferred;
    Ty *returned = NULL;
    if (f->checked || f->checking || !f->parsed)
        return;
    if (++k->importdepth > TKC_MAXDEPTH) kabort(k, TKT_OP_DEPENDENCIES);
    f->checking = 1;
    k->cur = f;
    k->fn = NULL;
    k->pending = NULL;
    k->mutations = k->allmutations = NULL;
    k->aliases = NULL;
    k->objectviews = NULL;
    k->lastobject = NULL;
    k->readmutation = k->errorwrite = NULL;
    k->nnar = 0;
    k->ngscope = 0;
    k->scopeto = (uint32_t)f->len;
    /* Its environment's members are also its globals
       (docs/toolchain/check.md#modules-and-globals). */
    f->env = NULL;
    if (f->environment) {
        Ty *env = tresolve(k, importname(k, f->environment));
        if (env->k == K_TABLE)
            f->env = env->u.tab;
    }
    declare_file(k, f);
    publishinterface(k, f);
    if (f->S.main) ksummary(k, f, f->S.main);
    memset(&top, 0, sizeof top);
    memset(&inferred, 0, sizeof inferred);
    top.f = f->S.main;
    top.inferredall = &inferred;
    top.async = 1; /* the main chunk runs in a task under tork run */
    top.async = 0;
    k->fn = &top;
    if (f->S.main && f->S.main->body) {
        stmts(k, f->S.main->body);
        kdefinite(k, f->S.main->body);
    }
    if (top.returns && inferred.n)
        returned = inferred.v[0];
    k->fn = NULL;
    /* Bodies of module functions and methods, now that the module's
       declarations have their types. */
    while (k->pending) {
        Pending *p = k->pending, *list = NULL;
        k->pending = NULL;
        /* in source order */
        while (p) {
            Pending *nx = p->next;
            p->next = list;
            list = p;
            p = nx;
        }
        for (p = list; p; p = p->next) {
            int annotated = ann(f, TKC_ANN_RET, p->f->pos) != NULL;
            FnCtx host;
            memset(&host, 0, sizeof host);
            host.f = NULL;
            k->fn = &host;
            k->nnar = 0;
            checkbody(k, p->f, p->sig, p->cls, p->init,
                      annotated && !(p->f->flags & TKC_FF_INIT) ? &p->sig->ret : NULL);
            k->fn = NULL;
        }
    }
    f->module = exports(k, f, returned);
    ksolvesummaries(k, f);
    kpropagatehosteffects(k, f);
    checkfnattrs(k, f);
    f->checked = 1;
    f->checking = 0;
    k->importdepth--;
    if (f->nerr > 1) qsort(f->errs, f->nerr, sizeof *f->errs, byerrpos);
    k->cur = saved;
    k->fn = savedfn;
    k->pending = savedp;
    k->mutations = savedmutations;
    k->allmutations = savedall;
    k->aliases = savedaliases;
    k->objectviews = savedviews;
    k->lastobject = savedobject;
    k->readmutation = savedread;
    k->errorwrite = savederror;
    k->nnar = savednar;
    k->ngscope = savedg;
    k->scopeto = sscope;
}

static void emiterr(File *f, const Err *e, tkt_Report each, void *ud)
{
    tkt_Diagnostic d;
    memset(&d, 0, sizeof d);
    d.chunk = f->chunk;
    d.src = f->src;
    d.len = f->len;
    d.message = e->msg;
    d.start = e->pos;
    d.end = e->end;
    tkt_where(&f->S, d.start, &d.line, &d.col);
    d.id = e->code;
    d.severity = e->severity;
    d.completeness = e->completeness;
    d.related = e->related;
    d.nrelated = e->nrelated;
    if (e->fixtitle && e->nedits) {
        d.fixtitle = e->fixtitle;
        d.edits = e->edits;
        d.nedits = e->nedits;
        d.fixsafe = 1;
    }
    each(ud, &d);
}

static void reportfile(K *k, File *f)
{
    uint32_t i;
    for (i = 0; i < f->nserr + f->nerr; i++) {
        const Err *e = i < f->nserr ? &f->serrs[i] : &f->errs[i - f->nserr];
        if (k->host.diagnostic && e->severity == TKT_ERROR)
            emiterr(f, e, k->host.diagnostic, k->host.ud);
    }
}

/* Parsing used to forward imported syntax findings immediately. Retain that
   reporting scope, but publish only after the complete operation commits. */
static void reportcompleted(K *k, File *root)
{
    File *f, *pending = NULL;
    uint32_t i;
    root->reported = 0; /* an explicitly requested cached file reports again */
    for (f = k->files; f; f = f->next)
        if (!f->dead && !f->reported && f->nserr) {
            f->worknext = pending;
            pending = f;
        }
    while (pending) {
        f = pending;
        pending = f->worknext;
        for (i = 0; k->host.diagnostic && i < f->nserr; i++)
            emiterr(f, &f->serrs[i], k->host.diagnostic, k->host.ud);
        f->reported = 1;
    }
    for (i = 0; k->host.diagnostic && i < root->nerr; i++)
        if (root->errs[i].severity == TKT_ERROR)
            emiterr(root, &root->errs[i], k->host.diagnostic, k->host.ud);
    root->reported = 1;
}

/* ---- The API. ---- */

tkt_Checker *tkt_checker(const tkt_CheckHost *host)
{
    K *volatile k = (K *)calloc(1, sizeof *k); /* kept across the longjmp */
    jmp_buf jb;
    if (k == NULL)
        return NULL;
    k->usage.current = sizeof *k;
    k->failafter = SIZE_MAX;
    tkt_limits(k, NULL);
    k->host = *host;
    k->record = host->record;
    k->operationerror = 0;
    k->usage.work = 0;
    k->recdepth = 0;
    k->jmp = &jb;
    if (TKC_SETJMP(jb) != 0) {
        k->jmp = NULL;
        k->host.freeud = NULL;
        tkt_checkerfree(k);
        return NULL;
    }
    k->a_self = ATOM(k, "self");
    k->a_init = ATOM(k, "init");
    k->a_string = ATOM(k, "__stringmethods");
    k->a_vector = ATOM(k, "vector");
    k->a_buffer = ATOM(k, "__buffermethods");
    k->a_void = ATOM(k, "Void");
    k->a_tablemethods = ATOM(k, "__tablemethods");
    k->a_alloc = ATOM(k, "Alloc");
    loadstd(k);
    k->jmp = NULL;
    return k;
}

#if defined(__GNUC__) && !defined(__clang__)
__attribute__((noinline))
#endif
static File *findfile(K *k, const char *chunk)
{
    File *f;
    for (f = k->files; f; f = f->next)
        if (f->chunk && strcmp(f->chunk, chunk) == 0 && (!f->isdefs || f->requested) && !f->dead)
            return f;
    return NULL;
}

static int lintcoverage(void *ud, const tkc_Node *node)
{
    File *f = (File *)ud;
    uint32_t i;
    for (i = f->nfact; i-- > 0;)
        if (f->facts[i].node == node && f->facts[i].kind == FACT_COVERAGE)
            return f->facts[i].termination;
    return 0;
}

/* 1 when a switch's cases cover its subject (E1003's coverage). */
int kswitchcovered(K *k, const tkc_Node *node)
{
    return k->cur ? lintcoverage(k->cur, node) : 0;
}

/* A `var` with a nonoptional, non-Any annotation and no value
   (docs/toolchain/check.md#definite-initialization). */
int kneedsinit(K *k, const tkc_SLocal *s)
{
    const tkc_Bind *b;
    Ty *want;
    if (s->nv != 0 || s->nt != 1 || (s->h.op & (TKC_BIND_LET | TKC_BIND_ASYNC))) return 0;
    b = &s->targets[0];
    if (!b->local || !(want = annot(k, k->cur, TKC_ANN_BIND, b->pos))) return 0;
    want = tresolve(k, want);
    return !tisany(want) && !tmaynil(k, want) && want->k != K_GENERIC && want->k != K_UNKNOWN;
}

/* An unannotated `var` with no value that is assigned somewhere: a read on an
   unassigned path is W1018 (docs/toolchain/lint.md). */
int ksoftinit(K *k, const tkc_SLocal *s)
{
    const tkc_Bind *b;
    if (s->nv != 0 || s->nt != 1 || (s->h.op & (TKC_BIND_LET | TKC_BIND_ASYNC))) return 0;
    b = &s->targets[0];
    return b->local && b->name && (b->local->flags & TKC_LF_ASSIGNED) && !annot(k, k->cur, TKC_ANN_BIND, b->pos);
}

/* W1018 is not repeated for a local that E1004 already reports. */
typedef struct LintFilter { const tkt_Lint *opt; File *f; } LintFilter;
static void lintfiltered(void *ud, const tkt_Diagnostic *d)
{
    LintFilter *lf = (LintFilter *)ud;
    uint32_t i;
    if (d->id == W1018)
        for (i = 0; i < lf->f->nfact; i++)
            if (lf->f->facts[i].kind == FACT_UNINIT && lf->f->facts[i].pos == d->start) return;
    lf->opt->diagnostic(lf->opt->ud, d);
}
static int lintknown(void *ud, const char *name)
{
    const LintFilter *lf = (const LintFilter *)ud;
    return lf->opt->known(lf->opt->ud, name);
}

static void lintwork(void *ud)
{
    kwork((K *)ud, KWORK_AST, 1);
}

int tkt_lintchecked(tkt_Checker *k, const char *chunkname, const tkt_Lint *opt, char *err, size_t errcap)
{
    File *f = findfile(k, chunkname);
    jmp_buf jb;
    jmp_buf *volatile saved = k->jmp;
    void *volatile boundary = kscope(k);
    int ok;
    if (f == NULL) return 0;
    if (f->syntax || f->isdefs) return 1; /* standalone lint also suppresses findings after syntax failure */
    if (!f->parsed) return 0;
    k->operationerror = 0;
    k->usage.work = 0;
    k->recdepth = 0;
    k->jmp = &jb;
    if (TKC_SETJMP(jb)) {
        kdiscard(k, boundary);
        k->jmp = saved;
        f->S.work = NULL;
        snprintf(err, errcap, "%s", tkt_operationmessage(k->operationerror));
        return 0;
    }
    f->S.work = lintwork;
    f->S.workud = k;
    f->S.coverage = lintcoverage;
    f->S.flowud = f;
    {
        tkt_Lint filtered = *opt;
        LintFilter lf;
        lf.opt = opt; lf.f = f;
        if (opt->diagnostic) {
            filtered.diagnostic = lintfiltered;
            filtered.known = opt->known ? lintknown : NULL;
            filtered.ud = &lf;
        }
        ok = tkt_lintsource(&f->S, &filtered, err, errcap);
    }
    if (ok && opt->diagnostic) {
        uint32_t i;
        for (i = 0; i < f->nerr; i++) {
            const Err *e = &f->errs[i];
            const tkt_DiagnosticRule *r = tkt_diagnosticrule(e->code);
            if (e->severity == TKT_WARNING && r && r->rule >= 0 && opt->on[r->rule]) {
                Err configured = *e;
                if (opt->severity[r->rule]) configured.severity = opt->severity[r->rule];
                emiterr(f, &configured, opt->diagnostic, opt->ud);
            }
        }
    }
    f->S.work = NULL;
    k->jmp = saved;
    if (!ok && !k->operationerror) k->operationerror = TKT_OP_ALLOCATION;
    return ok;
}

int tkt_diagnostics(tkt_Checker *k, const char *chunkname, tkt_Report each, void *ud)
{
    File *f = findfile(k, chunkname);
    uint32_t i;
    if (f == NULL || !f->checked)
        return 0;
    for (i = 0; i < f->nserr; i++)
        emiterr(f, &f->serrs[i], each, ud);
    for (i = 0; i < f->nerr; i++)
        if (f->errs[i].severity == TKT_ERROR)
            emiterr(f, &f->errs[i], each, ud);
    return 1;
}

int tkt_evidencesource(tkt_Checker *k, const tkt_Evidence *e, const char **src, size_t *len)
{
    File *f;
    for (f = k->files; f; f = f->next)
        if (f->generation == e->generation && strcmp(f->chunk, e->chunk) == 0) {
            *src = f->src;
            *len = f->len;
            return 1;
        }
    return 0;
}

static int depends(K *k, File *from, const char *dep)
{
    File *f, *work;
    uint64_t visit = ++k->traversal;
    if (from == NULL) return 0;
    from->visit = visit;
    from->worknext = NULL;
    work = from;
    while (work) {
        Import *im;
        f = work;
        work = f->worknext;
        for (im = f->imports; im; im = im->next) {
            File *next;
            kwork(k, KWORK_DEPENDENCY, 1);
            if (!im->chunk) continue;
            if (strcmp(im->chunk, dep) == 0) return 1;
            next = findfile(k, im->chunk);
            if (next && next->visit != visit) {
                next->visit = visit;
                next->worknext = work;
                work = next;
            }
        }
    }
    return 0;
}

int tkt_sources(tkt_Checker *k, const char *const *roots, int n,
                 void (*each)(void *, const char *, const char *, size_t), void *ud)
{
    File *f, *work = NULL;
    uint64_t visit = ++k->traversal;
    int i;
    jmp_buf jb;
    jmp_buf *volatile saved = k->jmp;
    k->jmp = &jb;
    if (TKC_SETJMP(jb)) { k->jmp = saved; return -1; }
    if (!saved) {
        k->operationerror = TKT_OP_OK;
        k->recdepth = 0;
        k->usage.work = k->usage.types = k->usage.dependencies = k->usage.instructions = 0;
    }
    if (k->cancelled && k->cancelled(k->cancelud)) kabort(k, TKT_OP_CANCELLED);
    if (k->usage.current > k->limits.memory) kabort(k, TKT_OP_MEMORY);
    for (i = 0; i < n; i++) {
        f = findfile(k, roots[i]);
        if (f && f->visit != visit) {
            f->visit = visit;
            f->worknext = work;
            work = f;
        }
    }
    while (work) {
        Import *im;
        f = work;
        work = f->worknext;
        kwork(k, KWORK_DEPENDENCY, 1);
        if (f->chunk[0] == '@') {
            if (!f->checked) kabort(k, TKT_OP_INVARIANT);
            each(ud, f->chunk, f->src, f->len);
        }
        for (im = f->imports; im; im = im->next) {
            File *next;
            kwork(k, KWORK_DEPENDENCY, 1);
            if (!im->chunk) continue;
            if (k->host.load && im->decl && im->decl->path) {
                char *name = NULL;
                size_t len = 0;
                int same;
                if (k->host.load(k->host.ud, f->chunk, im->decl->path->data, NULL, &len, &name) != TKT_LOAD_SOURCE)
                    kabort(k, TKT_OP_INPUT);
                if (!name) kabort(k, TKT_OP_INVARIANT);
                same = strcmp(name, im->chunk) == 0;
                free(name);
                if (!same) kabort(k, TKT_OP_INPUT);
            }
            next = findfile(k, im->chunk);
            if (!next) kabort(k, TKT_OP_INVARIANT);
            if (next && next->visit != visit) {
                next->visit = visit;
                next->worknext = work;
                work = next;
            }
        }
    }
    k->jmp = saved;
    return 1;
}

int tkt_unknowncall(tkt_Checker *k, const char *chunkname, uint32_t *start, uint32_t *end)
{
    File *f = findfile(k, chunkname);
    if (!f || !f->checked || !f->unknowneffects) return 0;
    *start = f->effectstart;
    *end = f->effectend;
    return 1;
}

int tkt_depends(tkt_Checker *k, const char *chunkname, const char *dep)
{
    jmp_buf jb;
    jmp_buf *volatile saved = k->jmp;
    int r;
    k->jmp = &jb;
    if (TKC_SETJMP(jb)) { k->jmp = saved; return -1; }
    r = depends(k, findfile(k, chunkname), dep);
    k->jmp = saved;
    return r;
}

/* Invalidate through a worklist, visiting every affected file once even in
   import cycles. Source findings remain staged until the full closure is done. */
static int replacefiles(K *k, const char *src, size_t len, const char *chunkname)
{
    File *old = findfile(k, chunkname), *f, *work = NULL;
    File **staged;
    uint32_t count = 0, nstage = 0, i;
    int all = k->revisionsdirty;
    for (f = k->files; f; f = f->next) {
        kwork(k, KWORK_DEPENDENCY, 1);
        if (!f->dead && f->sharedwrite) { all = k->revisionsdirty = 1; break; }
    }
    for (f = k->files; f; f = f->next) {
        kwork(k, KWORK_DEPENDENCY, 1);
        f->invalid = !f->dead && (all || f == old);
        if (f->invalid && !all) { f->worknext = work; work = f; }
    }
    while (work) {
        File *changed = work;
        work = changed->worknext;
        for (f = k->files; f; f = f->next) {
            Import *im;
            kwork(k, KWORK_DEPENDENCY, 1);
            if (f->dead || f->invalid || f->isdefs) continue;
            for (im = f->imports; im; im = im->next) {
                kwork(k, KWORK_DEPENDENCY, 1);
                if (im->chunk && strcmp(im->chunk, changed->chunk) == 0) {
                    f->invalid = 1;
                    f->worknext = work;
                    work = f;
                    break;
                }
            }
        }
    }
    for (f = k->files; f; f = f->next)
        if (f->invalid) count++;
    staged = (File **)kalloc(k, (count + 1) * sizeof *staged);
    kowner(k, staged, NULL, 0);
    /* Retire only inside the rollback boundary. Existing source/type pointers
       stay valid until the completed replacement no longer references them. */
    for (f = k->files; f; f = f->next)
        if (f->invalid) {
            f->dead = 1;
            pprune(k, &k->vars, f);
            pprune(k, &k->fns, f);
            pprune(k, &k->summaries, f);
            pprune(k, &k->summarycalls, f);
            pprune(k, &k->classes, f);
            pprune(k, &k->fieldpos, f);
            pprune(k, &k->immediates, f);
        }
    modinvalidate(k);
    if (all) {
        k->std = NULL;
        k->globals = NULL;
        k->stdtypes = NULL;
        k->stdmask = 0;
        memset(k->primext, 0, sizeof k->primext);
        loadstd(k);
    }
    k->revisionsdirty = 0;
    /* The oldest root first matches fresh-session traversal order. */
    for (f = k->files; f; f = f->next)
        if (f->invalid && (!f->isdefs || f->requested) && (!all || f->requested || f == old))
            staged[nstage++] = f;
    for (i = 0; i < nstage / 2; i++) {
        File *swap = staged[i];
        staged[i] = staged[nstage - 1 - i];
        staged[nstage - 1 - i] = swap;
    }
    for (i = 0; i < nstage; i++) {
        File *prior = staged[i];
        int changed = strcmp(prior->chunk, chunkname) == 0;
        size_t n = changed ? len : prior->len;
        char *copy = (char *)kalloc(k, n + 1);
        memcpy(copy, changed ? src : prior->src, n);
        copy[n] = 0;
        f = kopen(k, prior->chunk, copy, n, prior->isdefs);
        f->requested = prior->requested || changed;
        staged[i] = f;
        if (f->isdefs) f->checked = 1;
        else modreplace(k, f->chunk, f);
    }
    for (i = 0; i < nstage; i++) {
        checkfile(k, staged[i]);
        if (!staged[i]->isdefs) modreplace(k, staged[i]->chunk, staged[i]);
    }
    kfree(k, staged);
    k->dependencyrevision++;
    f = findfile(k, chunkname);
    return f ? (int)(f->nerrors + (uint32_t)f->syntax) : 0;
}

int tkt_recheck(tkt_Checker *k, const char *src, size_t len, const char *chunkname)
{
    jmp_buf jb;
    int result;
    File *f;
    if (findfile(k, chunkname) == NULL)
        return tkt_check(k, src, len, chunkname);
    if (!kbegin(k)) return -1;
    k->operationerror = 0;
    k->usage.work = 0;
    k->recdepth = 0;
    k->jmp = &jb;
    if (TKC_SETJMP(jb)) {
        krollback(k);
        k->jmp = NULL;
        return -1;
    }
    result = replacefiles(k, src, len, chunkname);
    if (k->oom || k->operationerror) kabort(k, k->operationerror ? k->operationerror : TKT_OP_ALLOCATION);
    tffree(k); /* compiled type functions never retain replaced definitions */
    if (k->operationerror) kabort(k, k->operationerror);
    if (k->capnar > k->nnar) memset(k->nar + k->nnar, 0, (k->capnar - k->nnar) * sizeof *k->nar);
    if (k->capgscope > k->ngscope) memset(k->gscope + k->ngscope, 0, (k->capgscope - k->ngscope) * sizeof *k->gscope);
    kcollect(k);
    kcommit(k);
    k->jmp = NULL;
    f = findfile(k, chunkname);
    reportcompleted(k, f);
    return result;
}

static File *replfile(K *k, const char *src, size_t len)
{
    char chunk[32], *copy = (char *)kalloc(k, len + 1);
    File *f;
    if (copy == NULL)
        return NULL;
    memcpy(copy, src, len);
    copy[len] = 0;
    snprintf(chunk, sizeof chunk, "=stdin %u", (unsigned)k->nrepl + 1);
    k->replmode = 1;
    f = kopen(k, chunk, copy, len, 0);
    k->replmode = 0;
    checkfile(k, f);
    return f;
}

void tkt_replentry(tkt_Checker *k, const char *src, size_t len)
{
    jmp_buf jb;
    File *f;
    const tkc_EList *b;
    uint32_t i, j;
    tkt_Report volatile report = k->host.diagnostic;
    k->operationerror = 0;
    k->usage.work = 0;
    k->recdepth = 0;
    k->jmp = &jb;
    if (TKC_SETJMP(jb) != 0) {
        k->jmp = NULL;
        k->host.diagnostic = report;
        return;
    }
    k->host.diagnostic = NULL; /* the REPL reported its errors when it ran */
    f = replfile(k, src, len);
    k->host.diagnostic = report;
    if (f && f->parsed) {
        if (k->nrepl == k->caprepl) {
            uint32_t cap = k->caprepl ? k->caprepl * 2 : 16;
            File **p = (File **)karena(k, cap * sizeof *p);
            if (k->nrepl)
                if (k->nrepl) memcpy(p, k->replfiles, k->nrepl * sizeof *p);
            k->replfiles = p;
            k->caprepl = cap;
        }
        k->replfiles[k->nrepl++] = f;
        if (k->replglobals == NULL)
            k->replglobals = ttable(k, 0)->u.tab;
        /* Top-level declarations: globals of later entries (docs/toolchain/repl.md). */
        b = CAS(tkc_EList, f->S.main->body);
        for (i = 0; i < b->n; i++) {
            const tkc_Node *s = b->items[i];
            Field *fl;
            if (s->kind == TKC_SLOCAL) {
                const tkc_SLocal *x = CAS(tkc_SLocal, s);
                for (j = 0; j < x->nt; j++)
                    if (x->targets[j].local) {
                        fl = saddfield(k, k->replglobals, natom(k, x->targets[j].name), TY_ANY);
                        fl->t = localdecl(k, x->targets[j].local);
                    }
            } else if (s->kind == TKC_SFUNC && CAS(tkc_SFunc, s)->npath == 1) {
                fl = saddfield(k, k->replglobals, natom(k, CAS(tkc_SFunc, s)->b.name), TY_ANY);
                fl->t = tfunc(k, sigof(k, f, CAS(tkc_SFunc, s)->f, NULL));
            } else if (s->kind == TKC_STYPE && CAS(tkc_SType, s)->h.op != TKC_TEXTENSION &&
                       CAS(tkc_SType, s)->h.op != TKC_TPROTOCOL) {
                Class *c = classfor(k, s);
                if (c) {
                    fl = saddfield(k, k->replglobals, c->name, TY_ANY);
                    fl->t = c->typeobj;
                }
            } else if (s->kind == TKC_SIMPORT && CAS(tkc_SImport, s)->b.local) {
                fl = saddfield(k, k->replglobals, natom(k, CAS(tkc_SImport, s)->b.name), TY_ANY);
                fl->t = localdecl(k, CAS(tkc_SImport, s)->b.local);
            }
        }
    }
    k->jmp = NULL;
}

int tkt_repltype(tkt_Checker *k, const char *expr, size_t len, char *out, size_t cap)
{
    jmp_buf jb;
    File *f;
    char *src = (char *)kalloc(k, len + 16);
    int n;
    out[0] = 0;
    if (src == NULL)
        return -1;
    memcpy(src, "return (", 8);
    memcpy(src + 8, expr, len);
    memcpy(src + 8 + len, ")", 2);
    k->operationerror = 0;
    k->usage.work = 0;
    k->recdepth = 0;
    k->jmp = &jb;
    if (TKC_SETJMP(jb) != 0) {
        k->jmp = NULL;
        kfree(k, src);
        return -1;
    }
    f = replfile(k, src, len + 9);
    kfree(k, src);
    reportfile(k, f);
    tstr(k, f->module ? f->module : TY_ANY, out, cap);
    n = (int)(f->nerrors + (uint32_t)f->syntax);
    k->jmp = NULL;
    return n;
}

size_t tkt_checkerbytes(tkt_Checker *k)
{
    return k->usage.current;
}

int tkt_check(tkt_Checker *k, const char *src, size_t len, const char *chunkname)
{
    jmp_buf jb;
    File *volatile f = findfile(k, chunkname);
    char *copy;
    int defs, result;
    volatile int invalidated = 0;
    volatile size_t cl = strlen(chunkname);
    if (f && (k->revisionsdirty || f->len != len || memcmp(f->src, src, len) != 0))
        return tkt_recheck(k, src, len, chunkname);
    if (f && f->checked) {
        k->operationerror = TKT_OP_OK;
        k->usage.work = k->usage.types = k->usage.dependencies = k->usage.instructions = 0;
        if (k->cancelled && k->cancelled(k->cancelud)) k->operationerror = TKT_OP_CANCELLED;
        else if (k->usage.current > k->limits.memory) k->operationerror = TKT_OP_MEMORY;
        if (k->operationerror) return -1;
        f->requested = 1;
        reportcompleted(k, f);
        return (int)(f->nerrors + (uint32_t)f->syntax);
    }
    if (!kbegin(k)) return -1;
    k->operationerror = 0;
    k->usage.work = 0;
    k->recdepth = 0;
    k->jmp = &jb;
    if (TKC_SETJMP(jb)) {
        krollback(k);
        k->jmp = NULL;
        return -1;
    }
    if (!f && k->revisionsdirty) {
        /* A configuration or definition revision also invalidates the
           summaries and types a new file would consume (docs/toolchain/check.md). */
        replacefiles(k, NULL, 0, chunkname);
        invalidated = 1;
    }
    if (!f) {
        copy = (char *)kalloc(k, len + 1);
        memcpy(copy, src, len);
        copy[len] = 0;
        defs = cl >= 10 && strcmp(chunkname + cl - 10, "types.tork") == 0 &&
               (cl == 10 || chunkname[cl - 11] == '/' || chunkname[cl - 11] == '@');
        f = kopen(k, chunkname, copy, len, defs);
        if (!f->isdefs) modreplace(k, chunkname, f);
    }
    f->requested = 1;
    if (!f->isdefs) { checkfile(k, f); modreplace(k, chunkname, f); }
    else f->checked = 1;
    if (k->oom || k->operationerror) kabort(k, k->operationerror ? k->operationerror : TKT_OP_ALLOCATION);
    result = (int)(f->nerrors + (uint32_t)f->syntax);
    if (invalidated) {
        tffree(k); /* compiled type functions never retain replaced definitions */
        if (k->operationerror) kabort(k, k->operationerror);
        kcollect(k);
    }
    kcommit(k);
    k->jmp = NULL;
    reportcompleted(k, f);
    return result;
}

void tkt_checkerfree(tkt_Checker *k)
{
    if (k == NULL) return;
    tffree(k);
    kfreeall(k);
    if (k->host.freeud) k->host.freeud(k->host.ud);
    free(k);
}

/* ---- Queries. ---- */

static char *dupstr(const char *s)
{
    char *p = (char *)malloc(strlen(s) + 1);
    if (p)
        strcpy(p, s);
    return p;
}

/* The /// lines just above the declaration at pos. */
static char *doccomment(File *f, uint32_t pos)
{
    uint32_t i = tkt_find(&f->S, pos), start, n = 0;
    char *out;
    size_t len = 0, cap = 256;
    unsigned dline, dcol;
    if (!f->parsed || f->S.n == 0)
        return NULL;
    tkt_where(&f->S, pos, &dline, &dcol);
    /* Back over the declaration's keywords to its first token on the line. */
    while (i > 0) {
        unsigned l2, c2;
        tkt_where(&f->S, f->S.items[i - 1].pos, &l2, &c2);
        if (l2 != dline || f->S.items[i - 1].t == TKC_COMMENT)
            break;
        i--;
    }
    /* and over stacked attribute lines (@pure, @requires(...), @effect(...), ...) */
    while (i > 0) {
        if (f->S.items[i - 1].t == TKC_ATTR) {
            i--;
        } else if (f->S.items[i - 1].t == TKC_RPAREN) {
            uint32_t j = i - 1;
            int d = 1;
            while (j > 0 && d > 0) {
                j--;
                if (f->S.items[j].t == TKC_RPAREN) d++;
                else if (f->S.items[j].t == TKC_LPAREN) d--;
            }
            if (d == 0 && j > 0 && f->S.items[j - 1].t == TKC_ATTR)
                i = j - 1;
            else
                break;
        } else {
            break;
        }
    }
    start = i;
    while (start > 0 && f->S.items[start - 1].t == TKC_COMMENT &&
           f->S.items[start - 1].end - f->S.items[start - 1].pos >= 3 &&
           memcmp(f->src + f->S.items[start - 1].pos, "///", 3) == 0) {
        start--;
        n++;
    }
    if (n == 0)
        return NULL;
    out = (char *)malloc(cap);
    if (out == NULL)
        return NULL;
    for (; start < i; start++) {
        const tkt_Item *it = &f->S.items[start];
        const char *s = f->src + it->pos + 3;
        size_t l = it->end - it->pos - 3;
        if (l && *s == ' ')
            s++, l--;
        if (len + l + 2 > cap) {
            char *p;
            cap = (len + l + 2) * 2;
            p = (char *)realloc(out, cap);
            if (p == NULL) {
                free(out);
                return NULL;
            }
            out = p;
        }
        memcpy(out + len, s, l);
        len += l;
        out[len++] = '\n';
    }
    if (len)
        len--;
    out[len] = 0;
    return out;
}

/* A recorded name's type as hover writes it, or NULL when that fails or,
   with known set, when it is Any or Unknown. */
static const char *reftype(K *k, const Ref *r, int known, char *buf, size_t cap)
{
    jmp_buf jb;
    const char *s = NULL;
    Ty *t;
    k->operationerror = 0;
    k->usage.work = 0;
    k->recdepth = 0;
    k->jmp = &jb;
    if (TKC_SETJMP(jb) != 0) {
        k->jmp = NULL;
        return NULL;
    }
    t = r->t ? r->t : TY_ANY;
    if (!known || (!tisany(tresolve(k, t)) && tresolve(k, t)->k != K_UNKNOWN))
        s = tstr(k, t, buf, cap);
    k->jmp = NULL;
    return s;
}

static void struct_size_align(K *k, const Class *c, int depth, uint32_t *out_sz, uint32_t *out_al)
{
    uint32_t off = 0, maxal = 1, i;
    if (!c || depth > 16) {
        *out_sz = 8;
        *out_al = 8;
        return;
    }
    for (i = 0; i < c->nmem; i++) {
        const Mem *m = &c->mems[i];
        Ty *mt;
        uint32_t fsz = 8, fal = 8;
        if (m->kind != M_PROP)
            continue;
        mt = tresolve(k, m->t);
        if (mt->k == K_NUMBER) { fsz = 8; fal = 8; }
        else if (mt->k == K_INT) { fsz = 8; fal = 8; }
        else if (mt->k == K_BOOL) { fsz = 4; fal = 4; }
        else if (mt->k == K_VECTOR) { fsz = 12; fal = 4; }
        else if (mt->k == K_CLASS && mt->u.cls.c && mt->u.cls.c->is_value)
            struct_size_align(k, mt->u.cls.c, depth + 1, &fsz, &fal);
        if (fal > 1)
            off = (off + fal - 1u) & ~(fal - 1u);
        off += fsz;
        if (fal > maxal)
            maxal = fal;
    }
    if (off == 0)
        off = 4;
    if (maxal > 1)
        off = (off + maxal - 1u) & ~(maxal - 1u);
    *out_sz = off;
    *out_al = maxal;
}

static int hover_class_subclassed(K *k, const Class *target)
{
    File *f;
    for (f = k->files; f; f = f->next) {
        uint32_t i;
        if (f->dead || !f->types)
            continue;
        for (i = 0; i <= f->tmask; i++) {
            TypeDef *td;
            for (td = f->types[i]; td; td = td->next) {
                if (td->cls && td->cls != target && td->cls->parent == target)
                    return 1;
            }
        }
    }
    return 0;
}

static int hover_class_struct_eligible(K *k, const Class *c)
{
    uint32_t i, nprops = 0;
    if (!c || c->kind != C_CLASS || c->is_value || c->native || c->parent || c->openparent ||
        c->hassub || c->ngen > 0 || !c->filled)
        return 0;
    if (c->decl) {
        for (i = 0; i < c->decl->nmem; i++) {
            if (c->decl->mems[i].kind == TKC_MDEINIT || c->decl->mems[i].kind == TKC_MSUBSCRIPT)
                return 0;
        }
    }
    if (hover_class_subclassed(k, c))
        return 0;
    for (i = 0; i < c->nmem; i++) {
        const Mem *m = &c->mems[i];
        Ty *mt;
        if (m->kind != M_PROP)
            continue;
        nprops++;
        mt = tresolve(k, m->t);
        if (!(mt->k == K_NUMBER || mt->k == K_INT || mt->k == K_BOOL || mt->k == K_VECTOR ||
              (mt->k == K_CLASS && mt->u.cls.c && mt->u.cls.c->is_value)))
            return 0;
    }
    return nprops > 0;
}

static char *hover_detail(K *k, const Ref *r)
{
    Ty *rt = tresolve(k, r->t ? r->t : TY_ANY);
    char dbuf[256];
    if ((rt->k == K_CLASS || rt->k == K_TYPEOBJ) && rt->u.cls.c && rt->u.cls.c->kind == C_CLASS) {
        const Class *c = rt->u.cls.c;
        if (c->is_value) {
            uint32_t sz = 0, al = 1;
            struct_size_align(k, c, 0, &sz, &al);
            if (sz > 64)
                snprintf(dbuf, sizeof dbuf, "struct (value type, %u B — large; copied by value on assign/call)", (unsigned)sz);
            else
                snprintf(dbuf, sizeof dbuf, "struct (value type, %u B, stack-allocated in AOT)", (unsigned)sz);
            return dupstr(dbuf);
        }
        if (!c->native) {
            if (hover_class_struct_eligible(k, c))
                return dupstr("class (heap reference — all fields are scalar; consider `struct`)");
            return dupstr("class (heap reference)");
        }
    } else if (rt->k == K_FUNC && rt->u.fn && rt->u.fn->declfunc) {
        const Summary *s = (const Summary *)pget(&k->summaries, rt->u.fn->declfunc);
        if (s && s->solved) {
            uint32_t hi;
            int has_alloc = 0;
            for (hi = 0; hi < s->hosteffects.n; hi++) {
                if (s->hosteffects.v[hi] == k->a_alloc) {
                    has_alloc = 1;
                    break;
                }
            }
            if (has_alloc)
                return dupstr("inferred: allocates (Alloc)");
            if (!s->bodyunknown && (s->effects & SUMMARY_UNKNOWN_CALL) == 0)
                return dupstr("inferred: zero-alloc");
        }
    }
    return NULL;
}

int tkt_infoat(tkt_Checker *k, const char *chunkname, uint32_t pos, tkt_Info *out)
{
    File *f = findfile(k, chunkname);
    uint32_t i;
    const Ref *best = NULL;
    char buf[1000];
    const char *type;
    memset(out, 0, sizeof *out);
    if (f == NULL)
        return 0;
    for (i = 0; i < f->nref; i++) {
        const Ref *r = &f->refs[i];
        if (r->pos <= pos && pos < r->end && (best == NULL || r->end - r->pos <= best->end - best->pos))
            best = r;
    }
    if (best == NULL || (type = reftype(k, best, 0, buf, sizeof buf)) == NULL)
        return 0;
    out->type = dupstr(type);
    out->detail = hover_detail(k, best);
    out->start = best->pos;
    out->end = best->end;
    if (best->deffile) {
        out->defchunk = best->deffile->chunk;
        out->defpos = best->defpos;
        if (best->deffile->parsed)
            tkt_where(&best->deffile->S, best->defpos, &out->defline, &out->defcol);
        out->doc = doccomment(best->deffile, best->defpos);
    }
    return 1;
}

/* ---- Inlay hints and semantic tokens (docs/toolchain/lsp.md). ---- */

typedef struct RefAt {
    uint32_t pos, i;
} RefAt;

static int byrefat(const void *a, const void *b)
{
    const RefAt *x = (const RefAt *)a, *y = (const RefAt *)b;
    if (x->pos != y->pos)
        return x->pos < y->pos ? -1 : 1;
    return x->i < y->i ? -1 : x->i > y->i;
}

/* The names of f starting in [start, end), one per position: hover's choice
   among those there (the shortest, then the last recorded). Returns their
   count, or -1 when memory runs out; free *out. */
static long refsin(const File *f, uint32_t start, uint32_t end, RefAt **out)
{
    RefAt *v;
    uint32_t i, n = 0, m = 0;
    *out = NULL;
    for (i = 0; i < f->nref; i++)
        n += f->refs[i].pos >= start && f->refs[i].pos < end && f->refs[i].end > f->refs[i].pos;
    if (n == 0)
        return 0;
    v = (RefAt *)malloc(n * sizeof *v);
    if (v == NULL)
        return -1;
    for (i = 0, n = 0; i < f->nref; i++)
        if (f->refs[i].pos >= start && f->refs[i].pos < end && f->refs[i].end > f->refs[i].pos) {
            v[n].pos = f->refs[i].pos;
            v[n++].i = i;
        }
    if (n > 1) qsort(v, n, sizeof *v, byrefat);
    for (i = 0; i < n; i++) {
        const Ref *r = &f->refs[v[i].i];
        if (m > 0 && v[m - 1].pos == v[i].pos) {
            const Ref *b = &f->refs[v[m - 1].i];
            if (r->end - r->pos <= b->end - b->pos)
                v[m - 1] = v[i];
        } else {
            v[m++] = v[i];
        }
    }
    *out = v;
    return (long)m;
}

int tkt_hints(tkt_Checker *k, const char *chunkname, uint32_t start, uint32_t end,
              void (*each)(void *ud, uint32_t at, const char *type), void *ud)
{
    File *f = findfile(k, chunkname);
    RefAt *v;
    long n, i;
    char buf[1000];
    if (f == NULL || !f->parsed || (n = refsin(f, start, end, &v)) < 0)
        return 0;
    for (i = 0; i < n; i++) {
        const Ref *r = &f->refs[v[i].i];
        const char *type;
        if ((r->flags & RF_INFER) && (type = reftype(k, r, 1, buf, sizeof buf)) != NULL)
            each(ud, r->end, type);
    }
    free(v);
    return 1;
}

typedef struct LocalAt {
    uint32_t pos;
    uint16_t flags;
} LocalAt;

static int bylocalat(const void *a, const void *b)
{
    const LocalAt *x = (const LocalAt *)a, *y = (const LocalAt *)b;
    return x->pos < y->pos ? -1 : x->pos > y->pos;
}

static int classtoken(Ty *t)
{
    if (t->k != K_CLASS && t->k != K_TYPEOBJ)
        return TKT_TOKTYPE;
    switch (t->u.cls.c->kind) {
    case C_ENUM: return TKT_TOKENUM;
    case C_PROTOCOL: return TKT_TOKINTERFACE;
    default: return t->u.cls.c->is_value ? TKT_TOKSTRUCT : TKT_TOKCLASS;
    }
}

/* The token type of a name of type t that a module, an import or a
   selected import binds. */
static int importtoken(K *k, Ty *t)
{
    t = tresolve(k, t);
    if (t->k == K_TYPEOBJ)
        return classtoken(t);
    return t->k == K_FUNC ? TKT_TOKFUNCTION : TKT_TOKNAMESPACE;
}

/* A ref's token type and modifiers; -1 for none. */
static int reftoken(K *k, const File *f, const Ref *r, const LocalAt *locals, uint32_t nlocal, int *mods)
{
    Ty *t = tresolve(k, r->t ? r->t : TY_ANY);
    *mods = (r->flags & RF_DECL) ? TKT_TOKDECLARATION : 0;
    if (r->deffile && r->deffile != f && (r->deffile->isdefs || r->deffile->chunk[0] != '@'))
        *mods |= TKT_TOKLIBRARY;
    switch (r->kind) {
    case RK_LOCAL: {
        uint16_t flags = 0;
        uint32_t lo = 0, hi = nlocal;
        if (r->deffile == f) {
            while (lo < hi) {
                uint32_t mid = lo + (hi - lo) / 2;
                if (locals[mid].pos < r->defpos)
                    lo = mid + 1;
                else
                    hi = mid;
            }
            if (lo < nlocal && locals[lo].pos == r->defpos)
                flags = locals[lo].flags;
        }
        if (flags & TKC_LF_SELF)
            return -1;
        if (flags & TKC_LF_IMPORT)
            return importtoken(k, t);
        if (flags & TKC_LF_PROTOCOL)
            return TKT_TOKINTERFACE;
        if (flags & TKC_LF_TYPE)
            return t->k == K_CLASS || t->k == K_TYPEOBJ ? classtoken(t) : TKT_TOKCLASS;
        if (flags & TKC_LF_PARAM)
            return TKT_TOKPARAMETER;
        if (flags & TKC_LF_FUNC)
            return TKT_TOKFUNCTION;
        if (flags & TKC_LF_LET)
            *mods |= TKT_TOKREADONLY;
        return TKT_TOKVARIABLE;
    }
    case RK_TYPE:
        return classtoken(t);
    case RK_MODULE:
        return importtoken(k, t);
    case RK_FIELD:
        if (r->flags & RF_CASE)
            return TKT_TOKENUMMEMBER;
        if (t->k == K_FUNC)
            return t->u.fn->method ? TKT_TOKMETHOD : TKT_TOKFUNCTION;
        if (t->k == K_TYPEOBJ)
            return classtoken(t);
        return TKT_TOKPROPERTY;
    case RK_GLOBAL:
        if (r->deffile == NULL)
            return -1;
        return t->k == K_FUNC ? TKT_TOKFUNCTION : TKT_TOKVARIABLE;
    default:
        return -1;
    }
}

int tkt_tokens(tkt_Checker *k, const char *chunkname, uint32_t start, uint32_t end,
               void (*each)(void *ud, uint32_t start, uint32_t end, int type, int mods), void *ud)
{
    File *volatile f = findfile(k, chunkname);
    RefAt *v = NULL;
    LocalAt *volatile locals = NULL;
    long n, i;
    volatile uint32_t nlocal = 0, last = 0;
    jmp_buf jb;
    if (f == NULL || !f->parsed || (n = refsin(f, start, end, &v)) < 0)
        return 0;
    if (f->nscope > 0) {
        locals = (LocalAt *)malloc(f->nscope * sizeof *locals);
        if (locals == NULL) {
            free(v);
            return 0;
        }
        for (; nlocal < f->nscope; nlocal++) {
            locals[nlocal].pos = f->scopes[nlocal].l->pos;
            locals[nlocal].flags = f->scopes[nlocal].l->flags;
        }
        qsort(locals, nlocal, sizeof *locals, bylocalat);
    }
    k->operationerror = 0;
    k->usage.work = 0;
    k->recdepth = 0;
    k->jmp = &jb;
    if (TKC_SETJMP(jb) != 0) {
        k->jmp = NULL;
        free(v);
        free(locals);
        return 0;
    }
    for (i = 0; i < n; i++) {
        const Ref *r = &f->refs[v[i].i];
        int mods, type;
        if (r->pos < last)
            continue;
        type = reftoken(k, f, r, locals, nlocal, &mods);
        if (type < 0)
            continue;
        each(ud, r->pos, r->end, type, mods);
        last = r->end;
    }
    k->jmp = NULL;
    free(v);
    free(locals);
    return 1;
}

/* ---- Explain (docs/toolchain/check.md#explaining-a-location). ---- */

/* The token containing pos, else the next one. */
static uint32_t tokenof(const tkt_Src *S, uint32_t pos)
{
    uint32_t i = tkt_find(S, pos);
    if ((i >= S->n || S->items[i].pos != pos) && i && S->items[i - 1].end > pos) i--;
    return i;
}

/* Whether pos lies in the token at offset token. */
static int tokenholds(const tkt_Src *S, uint32_t token, uint32_t pos)
{
    uint32_t i = tokenof(S, token);
    return i < S->n && S->items[i].pos <= pos && pos < S->items[i].end && i == tokenof(S, pos);
}

/* Whether the probe watches the current file: the newest analysis of its chunk. */
static int probing(K *k)
{
    Probe *p = k->probe;
    File *f = k->cur;
    if (!p || k->quiet || !f) return 0;
    if (!p->file && !f->dead && !f->isdefs && strcmp(f->chunk, p->chunk) == 0) p->file = f;
    return f == p->file;
}

static uint32_t nodeend(K *k, File *f, const tkc_Node *e, int depth);
static uint32_t nodestart(const tkc_Node *e);

static void probevalue(K *k, const tkc_Node *e, Ty *t, int provenance)
{
    Probe *p = k->probe;
    ProbeValue v;
    if (!probing(k)) return;
    memset(&v, 0, sizeof v);
    v.node = e;
    v.type = t;
    v.write = k->readmutation;
    v.provenance = (uint8_t)(k->readnarrowed && k->readprovenance == FACT_CONTRACT ? FACT_CONTRACT : provenance);
    v.narrowed = k->readnarrowed;
    v.presence = k->readpresence;
    v.causefile = k->readnarrowed ? k->readnarrowfile : NULL;
    v.cause = k->readnarrowpos;
    if (p->haseffect && v.narrowed && v.causefile == p->file && p->effect > v.cause && p->effect < e->pos) {
        v.haseffect = 1;
        v.effect = p->effect;
    }
    p->last = v;
    /* The smallest expression whose extent holds the selection start; of
       equal extents, the innermost (first completed). */
    if (e->pos <= p->start || nodestart(e) <= p->start) {
        uint32_t start = nodestart(e), end = nodeend(k, p->file, e, 0);
        if (start > e->pos) start = e->pos;
        if (start <= p->start && (p->start < end || (start == end && start == p->start)) &&
            (!p->hasexpr || end - start < p->exprend - p->exprstart)) {
            p->expr = v;
            p->exprstart = start;
            p->exprend = end;
            p->hasexpr = 1;
        }
    }
}

static void probemismatch(K *k, uint32_t pos, Ty *got, Ty *want)
{
    Probe *p = k->probe;
    if (!probing(k)) return;
    p->got = got;
    p->want = want;
    p->wantpos = pos;
}

/* The first diagnostic overlapping the selection; its subject is the value
   the rule examined, the last one evaluated. */
static void probeerror(K *k, File *f, unsigned code, uint32_t pos, uint32_t end, const char *msg)
{
    Probe *p = k->probe;
    uint32_t selend = p->end > p->start ? p->end : p->start + 1;
    if (k->quiet || !p->file || f != p->file || p->hassubject || (p->code && code != p->code)) return;
    if (!(pos < selend && (end > p->start || (end == pos && pos == p->start)))) return;
    p->subject = p->last;
    p->hassubject = 1;
    p->diag = code;
    p->diagmsg = msg;
    p->diagstart = pos;
    p->diagend = end;
    if (p->want && p->wantpos == pos) {
        p->expected = p->want;
        p->subject.type = p->got;
    }
}

/* An expression's source extent: postfix nodes start where their whole
   expression starts; brackets and parentheses are matched by token. */
static uint32_t closeof(const tkt_Src *S, uint32_t i, int open, int close)
{
    int depth = 0;
    for (; i < S->n; i++) {
        if (S->items[i].t == open) depth++;
        else if (S->items[i].t == close && --depth == 0) return S->items[i].end;
    }
    return S->items[S->n ? S->n - 1 : 0].end;
}

static uint32_t nodeend(K *k, File *f, const tkc_Node *e, int depth)
{
    const tkt_Src *S = &f->S;
    uint32_t end, i;
    kwork(k, KWORK_AST, 1);
    if (depth > 64 || !e) return e ? tkt_spanend(S, e->pos) : 0;
    switch (e->kind) {
    case TKC_EINDEX: case TKC_ECALL: {
        const tkc_Node *inner = e->kind == TKC_EINDEX ? CAS(tkc_EIndex, e)->obj : CAS(tkc_ECall, e)->fn;
        int open = e->kind == TKC_EINDEX ? TKC_LBRACKET : TKC_LPAREN;
        end = inner ? nodeend(k, f, inner, depth + 1) : tkt_spanend(S, e->pos);
        i = tokenof(S, end);
        if (i < S->n && S->items[i].t == open)
            return closeof(S, i, open, e->kind == TKC_EINDEX ? TKC_RBRACKET : TKC_RPAREN);
        return end;
    }
    case TKC_EFIELD:
        end = nodeend(k, f, CAS(tkc_EField, e)->obj, depth + 1);
        i = tokenof(S, end);
        return i + 1 < S->n ? S->items[i + 1].end : end;
    case TKC_EBINARY:
        return nodeend(k, f, CAS(tkc_EBinary, e)->r, depth + 1);
    case TKC_EUNARY:
        end = CAS(tkc_EUnary, e)->e ? nodeend(k, f, CAS(tkc_EUnary, e)->e, depth + 1) : 0;
        return end > e->pos ? end : tkt_spanend(S, e->pos);
    default:
        return tkt_spanend(S, e->pos);
    }
}

static uint32_t nodestart(const tkc_Node *e)
{
    uint32_t n = 0;
    while (e && e->kind == TKC_EBINARY && CAS(tkc_EBinary, e)->l && n++ < 64) e = CAS(tkc_EBinary, e)->l;
    return e ? e->pos : 0;
}

typedef struct Explaining {
    K *k;
    Probe *p;
    tkt_Explain *out;
} Explaining;

static char *xdup(Explaining *x, const char *s, size_t n)
{
    char *c = (char *)malloc(n + 1);
    if (!c) kabort(x->k, TKT_OP_ALLOCATION);
    memcpy(c, s, n);
    c[n] = 0;
    return c;
}

static void xitem(Explaining *x, int limitation, File *f, uint32_t start, uint32_t end, const char *fmt, ...)
{
    tkt_ExplainItem **items = limitation ? &x->out->limitations : &x->out->facts;
    uint32_t *n = limitation ? &x->out->nlimitations : &x->out->nfacts;
    char msg[700];
    va_list ap;
    if (*n >= 32) { x->out->truncated = 1; return; }
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (!*items) {
        *items = (tkt_ExplainItem *)calloc(32, sizeof **items);
        if (!*items) kabort(x->k, TKT_OP_ALLOCATION);
    }
    (*items)[*n].message = xdup(x, msg, strlen(msg));
    if (f) {
        (*items)[*n].chunk = xdup(x, f->chunk, strlen(f->chunk));
        (*items)[*n].start = start;
        (*items)[*n].end = end > start ? end : tkt_spanend(&f->S, start);
    }
    (*n)++;
}

static void xstring(Explaining *x, char ***list, uint32_t *n, const char *s)
{
    uint32_t i;
    for (i = 0; i < *n; i++) if (strcmp((*list)[i], s) == 0) return;
    if (*n >= 64) { x->out->truncated = 1; return; }
    if (!*list) {
        *list = (char **)calloc(64, sizeof **list);
        if (!*list) kabort(x->k, TKT_OP_ALLOCATION);
    }
    (*list)[(*n)++] = xdup(x, s, strlen(s));
}

static void xassume(Explaining *x, const char *fmt, ...)
{
    char msg[700];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    xstring(x, &x->out->assumptions, &x->out->nassumptions, msg);
}

/* A source excerpt for messages, shortened when long. */
static const char *excerpt(File *f, uint32_t start, uint32_t end, char *buf, size_t cap)
{
    size_t n = end > start && end <= f->len ? end - start : 0, i, o = 0;
    for (i = 0; i < n && o + 4 < cap; i++) buf[o++] = f->src[start + i] == '\n' ? ' ' : f->src[start + i];
    if (i < n) { o = o > 3 ? o - 3 : 0; memcpy(buf + o, "...", 3); o += 3; }
    buf[o] = 0;
    return buf;
}

/* A write path in docs/toolchain/check.md's notation; NULL for locals and rebinding. */
static const char *writepath(K *k, const Summary *s, const EffectPath *p, char *buf, size_t cap)
{
    const EffectPath *parts[64];
    uint32_t n = 0, i;
    size_t o = 0;
    unsigned index;
    if (!p || p->depth == 0 || p->rootkind == ROOT_LOCAL) return NULL;
    for (; p && n < 64; p = p->parent) parts[n++] = p;
    if (p) return NULL;
    p = parts[n - 1];
    switch (p->rootkind) {
    case ROOT_PARAM:
        index = p->parameter;
        if (s->decl->nparams && s->decl->params[0].b.local && (s->decl->params[0].b.local->flags & TKC_LF_SELF) && index)
            index--;
        o = (size_t)snprintf(buf, cap, "parameter[%u]", index);
        break;
    case ROOT_RECEIVER: o = (size_t)snprintf(buf, cap, "self"); break;
    case ROOT_CAPTURE: case ROOT_MODULE:
        o = (size_t)snprintf(buf, cap, "%s(%s)", p->rootkind == ROOT_CAPTURE ? "capture" : "module",
                             p->root && p->root->name ? natom(k, p->root->name)->s : "?");
        break;
    default: return NULL;
    }
    for (i = n - 1; i-- > 0 && o < cap;) {
        const EffectPath *q = parts[i];
        const char *key = q->key ? q->key->s : "";
        int ident = q->key && q->key->len && !(key[0] >= '0' && key[0] <= '9');
        size_t j;
        for (j = 0; ident && j < q->key->len; j++)
            ident = key[j] == '_' || (key[j] >= 'a' && key[j] <= 'z') || (key[j] >= 'A' && key[j] <= 'Z') ||
                    (key[j] >= '0' && key[j] <= '9');
        switch (q->kind) {
        case KEY_STRING:
            o += (size_t)snprintf(buf + o, cap - o, ident ? ".%s" : "[\"%s\"]", key);
            break;
        case KEY_NUMBER: o += (size_t)snprintf(buf + o, cap - o, "[%.17g]", q->keyvalue.number); break;
        case KEY_INTEGER: o += (size_t)snprintf(buf + o, cap - o, "[%lldi]", (long long)q->keyvalue.integer); break;
        case KEY_BOOL: o += (size_t)snprintf(buf + o, cap - o, "[%s]", q->keyvalue.integer ? "true" : "false"); break;
        default: o += (size_t)snprintf(buf + o, cap - o, "[*]"); break;
        }
    }
    return o < cap ? buf : NULL;
}

/* A declared function whose `func name` header holds the selection. */
static Summary *selecteddecl(K *k, Probe *p)
{
    Summary *s;
    const tkt_Src *S = &p->file->S;
    uint32_t at = tokenof(S, p->start);
    if (at >= S->n || S->items[at].pos > p->start || p->start >= S->items[at].end) return NULL;
    for (s = p->file->summaries; s; s = s->next) {
        uint32_t i = tokenof(S, s->decl->pos);
        kwork(k, KWORK_AST, 1);
        if (!s->decl->name || (s->decl->flags & TKC_FF_CLOSURE) || at < i) continue;
        for (; i < S->n && S->items[i].t != TKC_LPAREN && S->items[i].t != TKC_LBRACE && S->items[i].t != TKC_LT; i++)
            if (i == at) return s;
    }
    return NULL;
}

static void explainwrites(Explaining *x, Summary *s)
{
    K *k = x->k;
    SummaryWrite *w;
    char buf[400];
    const char *name = s->decl->name ? natom(k, s->decl->name)->s : "the function";
    uint32_t before = x->out->nwrites;
    if (s->file && !s->file->isdefs) ksolvesummaries(k, s->file);
    if (s->bodyunknown || (s->effects & (SUMMARY_UNKNOWN_CALL | SUMMARY_UNKNOWN_DISPATCH | SUMMARY_UNKNOWN_WRITE))) {
        xitem(x, 1, NULL, 0, 0, "%s's writes and suspension effects are not fully known: %s.", name,
              s->bodyunknown ? "its body is not checked source" : "its body has unresolved calls or dispatch");
        return;
    }
    for (w = s->writes; w; w = w->next) {
        const char *path = writepath(k, s, w->path, buf, sizeof buf);
        kwork(k, KWORK_AST, 1);
        if (path) xstring(x, &x->out->writes, &x->out->nwrites, path);
    }
    if (x->out->nwrites == before)
        xitem(x, 0, NULL, 0, 0, "No writes through parameters, the receiver, captures or module bindings in %s's checked body.", name);
    if (s->effects & SUMMARY_SUSPENDS) xitem(x, 0, NULL, 0, 0, "%s may suspend.", name);
    if (s->effects & SUMMARY_THROWS) xitem(x, 0, NULL, 0, 0, "%s may throw.", name);
}

static const tkc_Node *unparenthesized(const tkc_Node *e)
{
    uint32_t n = 0;
    while (e && e->kind == TKC_EPAREN && !(e->flags & TKC_NF_CAST) && n++ < 64) e = CAS(tkc_EUnary, e)->e;
    return e;
}

static void explainvalue(Explaining *x, const ProbeValue *v, int diagnostic)
{
    K *k = x->k;
    Probe *p = x->p;
    File *f = p->file;
    char text[160], type[200], init[160];
    const tkc_Node *e = v->node;
    uint32_t start = nodestart(e), end = nodeend(k, f, e, 0);
    if (start > e->pos) start = e->pos;
    excerpt(f, start, end, text, sizeof text);
    x->out->subject = xdup(x, text, strlen(text));
    x->out->start = start;
    x->out->end = end;
    tstr(k, v->type ? v->type : TY_ANY, type, sizeof type);
    x->out->inferred = xdup(x, type, strlen(type));
    if (v->narrowed) {
        if (v->presence)
            xitem(x, 0, v->causefile, v->cause, 0, "The key is proven present by this store or literal, so the read is not optional.");
        else if (v->causefile)
            xitem(x, 0, v->causefile, v->cause, 0, "%s is narrowed to %s by this condition.", text, type);
        else if (!v->write)
            xitem(x, 0, NULL, 0, 0, "%s is narrowed to %s here.", text, type);
    }
    if (v->write && v->write->write && v->write->write->origin && v->write->write->file) {
        const SummaryWrite *w = v->write->write;
        if (v->narrowed)
            xitem(x, 0, w->file, w->origin->pos, w->origin->end, "This known write establishes the value of %s.", text);
        else
            xitem(x, 0, w->file, w->origin->pos, w->origin->end,
                  "This known write may change %s, so an earlier narrowing no longer applies.", text);
    }
    if (v->haseffect)
        xitem(x, 1, f, v->effect, 0, "An unresolved call or dispatch after the narrowing has no checked effect contract; the fact is gradual, not a proof.");
    e = unparenthesized(e);
    if (e->kind == TKC_EINDEX && pget(&p->dictreads, e) && !v->narrowed)
        xitem(x, 0, f, start, end, "%s may return nil for a missing key.", text);
    if (e->kind == TKC_ENAME && CAS(tkc_EName, e)->local && e->res != TKC_RGLOBAL && !v->narrowed) {
        const tkc_Local *l = CAS(tkc_EName, e)->local;
        Var *var = (Var *)pget(&k->vars, l);
        const tkc_Node *value = (const tkc_Node *)pget(&p->inits, l);
        if (var && var->decl && !tisany(var->decl)) {
            tstr(k, var->decl, type, sizeof type);
            xassume(x, "%s satisfies its declared type %s.", text, type);
        } else if (var && var->decl) {
            /* Any: there is no contract to assume; the Any fact below says so. */
        } else if (value) {
            const tkc_Node *u = unparenthesized(value);
            uint32_t vs = nodestart(value), ve = nodeend(k, f, value, 0);
            if (vs > value->pos) vs = value->pos;
            excerpt(f, vs, ve, init, sizeof init);
            if (u->kind == TKC_EINDEX && pget(&p->dictreads, u)) {
                const tkc_Node *o = unparenthesized(CAS(tkc_EIndex, u)->obj);
                Var *ov = o->kind == TKC_ENAME && CAS(tkc_EName, o)->local ? (Var *)pget(&k->vars, CAS(tkc_EName, o)->local) : NULL;
                xitem(x, 0, f, vs, ve, "%s may return nil for a missing key.", init);
                if (ov && ov->decl) {
                    char owner[160];
                    tstr(k, ov->decl, type, sizeof type);
                    xassume(x, "%s satisfies its declared type %s.",
                            excerpt(f, o->pos, tkt_spanend(&f->S, o->pos), owner, sizeof owner), type);
                }
            } else
                xitem(x, 0, f, vs, ve, "%s takes its type from the initializer %s.", text, init);
        }
    } else if (!v->narrowed && v->provenance == FACT_CONTRACT && (e->kind == TKC_ECALL || e->kind == TKC_EFIELD)) {
        xassume(x, e->kind == TKC_ECALL ? "The callee satisfies its declared signature." :
                                          "The field satisfies its declared type.");
    }
    if (tisany(v->type) && e->kind != TKC_ECALL)
        xitem(x, 0, NULL, 0, 0, "Any is compatible with every type: the gradual rules check nothing about %s.", text);
    (void)diagnostic;
}

static void explainbuild(K *k, Probe *p, tkt_Explain *out)
{
    Explaining x;
    Summary *s = NULL;
    x.k = k;
    x.p = p;
    x.out = out;
    if (!p->file) {
        out->start = out->end = p->start;
        xitem(&x, 0, NULL, 0, 0, p->syntax ? "The file has a syntax error, so semantic analysis stopped; fix it and check again." :
                                            "No checked expression or declaration contains this location.");
        return;
    }
    if (p->hassubject) {
        char want[200];
        out->code = p->diag;
        out->finding = xdup(&x, p->diagmsg, strlen(p->diagmsg));
        out->findstart = p->diagstart;
        out->findend = p->diagend;
        if (p->subject.node) explainvalue(&x, &p->subject, 1);
        if (p->expected) {
            tstr(k, p->expected, want, sizeof want);
            out->expected = xdup(&x, want, strlen(want));
        }
    } else if (p->hasexpr)
        explainvalue(&x, &p->expr, 0);
    if (!p->hassubject && p->code) {
        const tkt_DiagnosticRule *rule = tkt_diagnosticrule(p->code);
        xitem(&x, 0, NULL, 0, 0, "No %s finding overlaps this location; the selected expression is explained instead.",
              rule ? rule->code : "matching");
    }
    if (!p->hassubject) {
        const tkc_Node *e = p->hasexpr ? unparenthesized(p->expr.node) : NULL;
        if (e && e->kind == TKC_ECALL) p->call = CAS(tkc_ECall, e);
        s = p->hasexpr ? NULL : selecteddecl(k, p);
        if (!s && p->call) {
            SummaryEdge *edge = (SummaryEdge *)pget(&k->summarycalls, p->call);
            s = edge ? edge->callee : NULL;
        }
        if (s) {
            if (!out->subject && s->decl->name) {
                const char *name = natom(k, s->decl->name)->s;
                out->subject = xdup(&x, name, strlen(name));
                out->start = out->end = p->start;
            }
            explainwrites(&x, s);
        } else if (p->call && !pget(&k->summarycalls, p->call))
            xitem(&x, 1, p->file, p->call->h.pos, 0, "The callee is not resolved to a checked source body; its writes and suspension effects are unknown.");
    }
    if (!out->subject) out->start = out->end = p->start;
    if (!out->subject && !out->nfacts && !out->nlimitations)
        xitem(&x, 0, NULL, 0, 0, "No checked expression or declaration contains this location.");
}

void tkt_explainfree(tkt_Explain *e)
{
    uint32_t i;
    if (!e) return;
    for (i = 0; i < e->nfacts; i++) { free(e->facts[i].message); free(e->facts[i].chunk); }
    for (i = 0; i < e->nlimitations; i++) { free(e->limitations[i].message); free(e->limitations[i].chunk); }
    for (i = 0; i < e->nassumptions; i++) free(e->assumptions[i]);
    for (i = 0; i < e->nwrites; i++) free(e->writes[i]);
    free(e->facts); free(e->limitations); free(e->assumptions); free(e->writes);
    free(e->subject); free(e->inferred); free(e->expected); free(e->finding);
    memset(e, 0, sizeof *e);
}

/* Recheck the file with the probe inside a rollback boundary: the retained
   analysis, its generations and the host's snapshot stay as they were. */
int tkt_explain(tkt_Checker *k, const char *chunkname, uint32_t start, uint32_t end, unsigned code,
                tkt_Explain *out)
{
    File *volatile f = findfile(k, chunkname);
    Probe probe;
    jmp_buf jb;
    memset(out, 0, sizeof *out);
    if (!f || !f->checked || f->dead || f->isdefs || !f->parsed || end < start || end > f->len) return 0;
    if (!kbegin(k)) return -1;
    k->operationerror = 0;
    k->usage.work = 0;
    k->recdepth = 0;
    k->jmp = &jb;
    if (TKC_SETJMP(jb)) {
        krollback(k);
        k->jmp = NULL;
        tkt_explainfree(out);
        return -1;
    }
    memset(&probe, 0, sizeof probe);
    probe.chunk = f->chunk;
    probe.start = start;
    probe.end = end;
    probe.code = code;
    probe.syntax = f->syntax;
    k->probe = &probe;
    k->record = 1;
    replacefiles(k, f->src, f->len, chunkname);
    if (k->oom || k->operationerror) kabort(k, k->operationerror ? k->operationerror : TKT_OP_ALLOCATION);
    explainbuild(k, &probe, out);
    if (k->oom || k->operationerror) kabort(k, k->operationerror ? k->operationerror : TKT_OP_ALLOCATION);
    krollback(k);
    k->operationerror = TKT_OP_OK;
    k->jmp = NULL;
    return 1;
}

int tkt_overlay(tkt_Checker *k, const char *const *chunks, const char *const *srcs, const size_t *lens, int n,
                void (*visit)(void *ud), void *ud)
{
    jmp_buf jb;
    int i;
    if (!kbegin(k)) return -1;
    k->operationerror = 0;
    k->usage.work = 0;
    k->recdepth = 0;
    k->jmp = &jb;
    if (TKC_SETJMP(jb)) {
        krollback(k);
        k->jmp = NULL;
        return -1;
    }
    for (i = 0; i < n; i++) {
        replacefiles(k, srcs[i], lens[i], chunks[i]);
        if (k->oom || k->operationerror) kabort(k, k->operationerror ? k->operationerror : TKT_OP_ALLOCATION);
    }
    visit(ud);
    if (k->oom || k->operationerror) kabort(k, k->operationerror ? k->operationerror : TKT_OP_ALLOCATION);
    krollback(k);
    k->operationerror = TKT_OP_OK;
    k->jmp = NULL;
    return 1;
}

/* The E1001 nil-default fix (docs/toolchain/check.md#explaining-a-location),
   offered only when its candidate file loses this finding without a new error. */
typedef struct FixCheck {
    tkt_Checker *k;
    const char *chunk;
    uint32_t at;
    unsigned before, after;
    int still;
} FixCheck;

static void fixafter(void *ud, const tkt_Diagnostic *d)
{
    FixCheck *c = (FixCheck *)ud;
    if (d->severity != TKT_ERROR) return;
    c->after++;
    if (d->id == 1001 && d->start == c->at) c->still = 1;
}

static void fixbefore(void *ud, const tkt_Diagnostic *d)
{
    if (d->severity == TKT_ERROR) ((FixCheck *)ud)->before++;
}

static void fixvisit(void *ud)
{
    FixCheck *c = (FixCheck *)ud;
    (void)tkt_diagnostics(c->k, c->chunk, fixafter, c);
}

void tkt_fixfree(tkt_Fix *f)
{
    free(f->text);
    f->text = NULL;
}

int tkt_fix(tkt_Checker *k, const char *chunk, const char *src, size_t len, const tkt_Explain *e, tkt_Fix *fix)
{
    static const char *const types[] = {"String?", "Double?", "Int?", "Bool?"};
    static const char *const defaults[] = {"\"\"", "0", "0i", "false"};
    size_t i, at, n, tn;
    FixCheck c;
    char *candidate;
    const char *chunks[1], *srcs[1];
    size_t lens[1];
    int ok;
    memset(fix, 0, sizeof *fix);
    if (e->code != 1001 || !e->inferred || !e->subject || e->end <= e->start || e->end > len) return 0;
    for (i = 0; i < 4 && strcmp(e->inferred, types[i]) != 0; i++) {}
    if (i == 4) return 0;
    for (at = e->start; at < e->end; at++) if (src[at] == '\n') return 0;
    if (e->findstart != e->start) {
        /* The finding's token is next to the subject: a prefix operator
           right before it (#name), or a binary operator right after it (s * 2). */
        if (e->findend <= e->start) {
            for (at = e->findend; at < e->start; at++) if (src[at] != ' ' && src[at] != '\t') return 0;
        } else if (e->findstart >= e->end && e->findstart <= len) {
            for (at = e->end; at < e->findstart; at++) if (src[at] != ' ' && src[at] != '\t') return 0;
        } else return 0;
    }
    n = e->end - e->start;
    tn = n + strlen(defaults[i]) + 6;
    fix->text = (char *)malloc(tn + 1);
    if (!fix->text) return 0;
    snprintf(fix->text, tn + 1, "(%.*s ?? %s)", (int)n, src + e->start, defaults[i]);
    candidate = (char *)malloc(len - n + tn + 1);
    if (!candidate) { tkt_fixfree(fix); return 0; }
    memcpy(candidate, src, e->start);
    memcpy(candidate + e->start, fix->text, tn);
    memcpy(candidate + e->start + tn, src + e->end, len - e->end);
    memset(&c, 0, sizeof c);
    c.k = k; c.chunk = chunk; c.at = e->findstart;
    (void)tkt_diagnostics(k, chunk, fixbefore, &c);
    chunks[0] = chunk; srcs[0] = candidate; lens[0] = len - n + tn;
    ok = tkt_overlay(k, chunks, srcs, lens, 1, fixvisit, &c) > 0 && !c.still && c.after < c.before;
    free(candidate);
    if (!ok) { tkt_fixfree(fix); return 0; }
    fix->dflt = defaults[i];
    fix->start = e->start;
    fix->end = e->end;
    return 1;
}

void tkt_references(tkt_Checker *k, const char *defchunk, uint32_t defpos,
                    void (*each)(void *ud, const char *chunkname, uint32_t start, uint32_t end), void *ud)
{
    File *f;
    for (f = k->files; f; f = f->next) {
        uint32_t i;
        if (f->isdefs || f->dead)
            continue;
        for (i = 0; i < f->nref; i++) {
            const Ref *r = &f->refs[i];
            if (r->deffile && r->defpos == defpos && strcmp(r->deffile->chunk, defchunk) == 0 &&
                r->end > r->pos) {
                uint32_t j;
                int dup = 0;
                for (j = 0; j < i && !dup; j++)
                    dup = f->refs[j].pos == r->pos && f->refs[j].deffile == r->deffile && f->refs[j].defpos == defpos;
                if (!dup)
                    each(ud, f->chunk, r->pos, r->end);
            }
        }
    }
}

static int isident(int c)
{
    return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c >= 0x80;
}

static void fieldsof(K *k, Ty *t, void (*each)(void *, const char *, const char *, const char *), void *ud,
                     int statics)
{
    char buf[300];
    uint32_t i;
    t = tnonnil(k, tresolve(k, t));
    switch (t->k) {
    case K_TABLE:
        for (i = 0; i < t->u.tab->n; i++) {
            Ty *ft = tresolve(k, t->u.tab->f[i].t);
            each(ud, t->u.tab->f[i].name->s, ft->k == K_FUNC ? "function" : "field", tstr(k, ft, buf, sizeof buf));
        }
        if (k->globals) {
            Field *lf = sfield(k->globals, k->a_tablemethods);
            if (lf && tresolve(k, lf->t) != t)
                fieldsof(k, lf->t, each, ud, 0);
        }
        break;
    case K_CLASS: case K_TYPEOBJ: {
        Class *c;
        for (c = t->u.cls.c; c; c = c->parent) {
            cfill(k, c);
            for (i = 0; i < c->nmem; i++) {
                Mem *m = &c->mems[i];
                int st = m->kind == M_STATIC || m->kind == M_CASE;
                if (m->kind == M_OP || m->kind == M_INIT || st != (t->k == K_TYPEOBJ) ||
                    (m->m && (m->m->flags & TKC_MF_PRIVATE)))
                    continue;
                each(ud, m->name->s, m->kind == M_PROP ? "field" : m->kind == M_CASE ? "field" : "method",
                     tstr(k, m->t, buf, sizeof buf));
            }
        }
        (void)statics;
        break;
    }
    case K_STRING: case K_SINGLE: case K_VECTOR: case K_BUFFER: {
        Ty *lib = methodlib(k, t);
        if (lib)
            fieldsof(k, lib, each, ud, 0);
        break;
    }
    default:
        break;
    }
}

/* The type of the chain of names a.b.c at pos (names[nn - 1] is the first,
   as byte ranges of src): a local in scope, a global or a module, then its
   members. Where the last one is declared into *deffile and *defpos (when
   known). NULL when the first name is unknown. */
static Ty *chain(K *k, File *f, const char *src, uint32_t (*names)[2], uint32_t nn, uint32_t pos,
                 File **deffile, uint32_t *defpos)
{
    Atom *a = atom(k, src + names[nn - 1][0], names[nn - 1][1] - names[nn - 1][0]);
    const Scope *best = NULL;
    Ty *t;
    uint32_t i;
    File *df = NULL;
    uint32_t dp = 0;
    for (i = 0; i < f->nscope; i++) {
        const Scope *s = &f->scopes[i];
        if (s->from <= pos && pos <= s->to && s->l->name && natom(k, s->l->name) == a &&
            (best == NULL || s->from >= best->from))
            best = s;
    }
    if (best) {
        Var *v = (Var *)pget(&k->vars, best->l);
        t = v ? v->t : TY_ANY;
        df = v ? v->file : f;
        dp = v ? v->defpos : best->l->pos;
    } else {
        Field *g = NULL;
        if (f->env)
            g = sfield(f->env, a);
        if (g == NULL && k->globals)
            g = sfield(k->globals, a);
        t = g ? g->t : NULL;
        if (g) {
            df = g->file;
            dp = g->pos;
        }
    }
    for (i = nn - 1; t && i-- > 0;) {
        int quiet = k->quiet;
        Mem *m = NULL;
        Field *fl = NULL;
        k->quiet = 1;
        t = member(k, t, atom(k, src + names[i][0], names[i][1] - names[i][0]), 0, 0, &m, &fl);
        k->quiet = quiet;
        df = m ? m->file : fl ? fl->file : NULL;
        dp = m ? m->pos : fl ? fl->pos : 0;
    }
    if (deffile) {
        *deffile = df;
        *defpos = dp;
    }
    return t;
}

static void complete(tkt_Checker *k, const char *chunkname, const char *src, uint32_t pos,
                     void (*each)(void *ud, const char *name, const char *kind, const char *type), void *ud);

void tkt_complete(tkt_Checker *k, const char *chunkname, const char *src, size_t len, uint32_t pos,
                  void (*each)(void *ud, const char *name, const char *kind, const char *type), void *ud)
{
    complete(k, chunkname, src, pos > len ? (uint32_t)len : pos, each, ud);
}

static void emiteffects(const File *g, int publiconly,
                        void (*each)(void *ud, const char *name, const char *kind, const char *type), void *ud)
{
    const EffectDecl *ed;
    if (!g) return;
    for (ed = g->edecls; ed; ed = ed->next)
        if (!publiconly || ed->ispublic || g->isdefs)
            each(ud, ed->name->s, "type", "effect");
}

/* Whether src[0..p) is inside an unclosed @effect(...) or @forbid(...) argument list. */
static int ineffectattr(const char *src, uint32_t p)
{
    uint32_t q = p;
    while (q > 0) {
        unsigned char c = (unsigned char)src[q - 1];
        if (c == '(') {
            uint32_t e = q - 1, s;
            while (e > 0 && (src[e - 1] == ' ' || src[e - 1] == '\t'))
                e--;
            s = e;
            while (s > 0 && isident((unsigned char)src[s - 1]))
                s--;
            if (s > 0 && src[s - 1] == '@') {
                size_t n = e - s;
                return (n == 6 && memcmp(src + s, "effect", 6) == 0) ||
                       (n == 6 && memcmp(src + s, "forbid", 6) == 0);
            }
            return 0;
        }
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ',' || isident(c))
            q--;
        else
            return 0;
    }
    return 0;
}

/* tkt_complete with pos within src. */
static void complete(tkt_Checker *k, const char *chunkname, const char *src, uint32_t pos,
                     void (*each)(void *ud, const char *name, const char *kind, const char *type), void *ud)
{
    static const char *const keywords[] = {
        "as", "async", "await", "break", "case", "catch", "class", "continue", "default", "deinit", "do",
        "effect", "else", "enum", "extension", "false", "for", "func", "guard", "if", "import", "in", "init", "is",
        "let", "nil", "override", "prefix", "private", "protocol", "public", "repeat", "return", "self",
        "static", "struct", "subscript", "super", "switch", "throw", "true", "try", "typealias", "var",
        "where", "while"
    };
    static const char *const attrs[][2] = {
        {"bounded", "Finite execution: no while/repeat loops or recursion"},
        {"discardableResult", "Allow callers to ignore the return value"},
        {"effect", "Declare host effects: @effect(Name, ...)"},
        {"ensures", "Postcondition: @ensures(expr)"},
        {"forbid", "Forbid host effects: @forbid(Name, ...)"},
        {"nothrow", "Promise no unhandled throws"},
        {"pure", "No outer/parameter mutation, throws, async, or host effects"},
        {"requires", "Precondition: @requires(expr)"}
    };
    File *f = findfile(k, chunkname);
    uint32_t p = pos, i;
    jmp_buf jb;
    char buf[300];
    k->operationerror = 0;
    k->usage.work = 0;
    k->recdepth = 0;
    k->jmp = &jb;
    if (TKC_SETJMP(jb) != 0) {
        k->jmp = NULL;
        return;
    }
    /* The identifier being typed. */
    while (p > 0 && isident((unsigned char)src[p - 1]))
        p--;
    if (p > 0 && src[p - 1] == '@') {
        for (i = 0; i < sizeof attrs / sizeof attrs[0]; i++)
            each(ud, attrs[i][0], "keyword", attrs[i][1]);
        k->jmp = NULL;
        return;
    }
    if (ineffectattr(src, p)) {
        emiteffects(f, 0, each, ud);
        emiteffects(k->std, 0, each, ud);
        if (f && f->env)
            emiteffects(f->env->owner, 0, each, ud);
        if (f) {
            const Import *im;
            for (im = f->imports; im; im = im->next) {
                Ty *mt = im->module ? tresolve(k, im->module) : NULL;
                if (mt && mt->k == K_TABLE && mt->u.tab->owner)
                    emiteffects(mt->u.tab->owner, 1, each, ud);
                if (im->chunk) {
                    File *g;
                    for (g = k->files; g; g = g->next)
                        if (!g->dead && strcmp(g->chunk, im->chunk) == 0) {
                            emiteffects(g, 1, each, ud);
                            break;
                        }
                }
            }
        }
        k->jmp = NULL;
        return;
    }
    if (p > 0 && src[p - 1] == '.') {
        /* a.b.c. : walk the chain from the first name. */
        uint32_t names[16][2], nn = 0, q = p - 1;
        Ty *t = NULL;
        while (nn < 16) {
            uint32_t e = q, s2 = q;
            while (s2 > 0 && isident((unsigned char)src[s2 - 1]))
                s2--;
            if (s2 == e)
                break;
            names[nn][0] = s2;
            names[nn][1] = e;
            nn++;
            if (s2 > 0 && src[s2 - 1] == '.')
                q = s2 - 1;
            else
                break;
        }
        if (nn == 0 || f == NULL) {
            k->jmp = NULL;
            return;
        }
        t = chain(k, f, src, names, nn, pos, NULL, NULL);
        if (t)
            fieldsof(k, t, each, ud, 0);
        k->jmp = NULL;
        return;
    }
    if (f) {
        for (i = 0; i < f->nscope; i++) {
            const Scope *s = &f->scopes[i];
            if (s->from <= pos && pos <= s->to && s->l->name && s->l->name->data[0] != '$') {
                Var *v = (Var *)pget(&k->vars, s->l);
                Ty *t = v ? tresolve(k, v->t) : TY_ANY;
                each(ud, s->l->name->data,
                     (s->l->flags & TKC_LF_IMPORT) ? "module" : (s->l->flags & TKC_LF_TYPE) ? "type"
                     : t->k == K_FUNC ? "function" : "local", tstr(k, t, buf, sizeof buf));
            }
        }
    }
    if (f && f->env)
        for (i = 0; i < f->env->n; i++)
            each(ud, f->env->f[i].name->s, "function", tstr(k, f->env->f[i].t, buf, sizeof buf));
    if (k->globals)
        for (i = 0; i < k->globals->n; i++)
            each(ud, k->globals->f[i].name->s, "global", tstr(k, k->globals->f[i].t, buf, sizeof buf));
    for (i = 0; i < sizeof keywords / sizeof keywords[0]; i++)
        each(ud, keywords[i], "keyword", "");
    k->jmp = NULL;
}

/* ---- Signature help (docs/toolchain/lsp.md). ---- */

typedef struct Label {
    char p[2048];
    size_t n;
} Label;

static void lput(Label *l, const char *s)
{
    size_t len = strlen(s);
    if (l->n + len >= sizeof l->p)
        len = sizeof l->p - 1 - l->n;
    memcpy(l->p + l->n, s, len);
    l->n += len;
    l->p[l->n] = 0;
}

int tkt_signature(tkt_Checker *k, const char *chunkname, uint32_t pos, tkt_Signature *out)
{
    File *volatile f = findfile(k, chunkname);
    File *df = NULL;
    uint32_t i, j, names[16][2], dp = 0, skip, argfrom = 0;
    volatile uint32_t nn = 0, commas = 0;
    int depth = 0, found = 0;
    const tkt_Item *it;
    const char *name;
    Ty *t;
    Fn *volatile fn = NULL;
    Label l;
    char buf[1000];
    jmp_buf jb;
    memset(out, 0, sizeof *out);
    if (f == NULL || !f->parsed || f->S.n == 0)
        return 0;
    /* Back from pos to the unclosed `(`, counting the commas at its depth;
       a `[`, `{` or interpolation left open first means pos is not an
       argument. */
    i = tkt_find(&f->S, pos);
    for (j = i; j-- > 0 && i - j < 4096;) {
        it = &f->S.items[j];
        if (it->t == TKC_RPAREN || it->t == TKC_RBRACKET || it->t == TKC_RBRACE || it->t == TKC_IEND) {
            depth++;
        } else if (it->t == TKC_LPAREN || it->t == TKC_LBRACKET || it->t == TKC_LBRACE || it->t == TKC_ISTART) {
            if (depth == 0) {
                found = it->t == TKC_LPAREN;
                break;
            }
            depth--;
        } else if (it->t == TKC_COMMA && depth == 0) {
            if (commas++ == 0)
                argfrom = j + 1;
        }
    }
    if (!found || j == 0)
        return 0;
    if (commas == 0)
        argfrom = j + 1;
    /* The callee: a.b.c before the `(`, not a declaration's name. */
    for (i = j; i > 0 && nn < 16;) {
        it = &f->S.items[i - 1];
        if (it->t != TKC_NAME && it->t != TKC_SELF)
            break;
        names[nn][0] = it->pos;
        names[nn][1] = it->end;
        nn++;
        i--;
        if (i > 0 && (f->S.items[i - 1].t == TKC_DOT || f->S.items[i - 1].t == TKC_QDOT))
            i--;
        else
            break;
    }
    if (nn == 0 || (i > 0 && (f->S.items[i - 1].t == TKC_FUNC || f->S.items[i - 1].t == TKC_DOT)))
        return 0;
    k->operationerror = 0;
    k->usage.work = 0;
    k->recdepth = 0;
    k->jmp = &jb;
    if (TKC_SETJMP(jb) != 0) {
        k->jmp = NULL;
        free(out->label);
        free(out->doc);
        memset(out, 0, sizeof *out);
        return 0;
    }
    t = chain(k, f, f->src, names, nn, f->S.items[j].pos, &df, &dp);
    if (t)
        t = tnonnil(k, tresolve(k, t));
    if (t && t->k == K_INTER) {
        /* A callable table, such as a constructor with its constants: the
           first function type (docs/toolchain/lsp.md). */
        Ty *callable = NULL;
        for (i = 0; i < t->u.set.n && !callable; i++) {
            Ty *member = tresolve(k, t->u.set.v[i]);
            if (member->k == K_FUNC) callable = member;
        }
        t = callable;
    }
    if (t && t->k == K_FUNC) {
        fn = t->u.fn;
    } else if (t && t->k == K_TYPEOBJ) {
        Class *c = t->u.cls.c;
        cfill(k, c);
        fn = c->ctor;
        df = c->file;
        dp = c->pos;
    }
    if (fn == NULL) {
        k->jmp = NULL;
        return 0;
    }
    l.n = 0;
    l.p[0] = 0;
    name = f->src + names[0][0];
    if (names[0][1] - names[0][0] < 200) {
        memcpy(buf, name, names[0][1] - names[0][0]);
        buf[names[0][1] - names[0][0]] = 0;
        lput(&l, buf);
    }
    lput(&l, "(");
    /* A method called on a value: self is given. */
    skip = fn->method && nn > 1 && fn->par.n > 0;
    for (i = skip; i < fn->par.n && out->nparams < TKT_MAXPARAMS; i++) {
        if (i > skip)
            lput(&l, ", ");
        out->params[out->nparams][0] = (uint32_t)l.n;
        if (fn->labels && fn->labels[i]) {
            lput(&l, fn->labels[i]->s);
            lput(&l, ": ");
        }
        lput(&l, tstr(k, fn->par.v[i], buf, sizeof buf));
        if (fn->skip && fn->skip[i] && fn->labels)
            lput(&l, " = nil");
        out->params[out->nparams++][1] = (uint32_t)l.n;
    }
    if (fn->par.tail && out->nparams < TKT_MAXPARAMS) {
        if (fn->par.n > skip)
            lput(&l, ", ");
        out->params[out->nparams][0] = (uint32_t)l.n;
        if (fn->par.tail->k == K_GPACK) {
            lput(&l, "each ");
            lput(&l, fn->par.tail->u.gen.name->s);
        } else {
            lput(&l, tstr(k, fn->par.tail, buf, sizeof buf));
            lput(&l, "...");
        }
        out->params[out->nparams++][1] = (uint32_t)l.n;
    }
    lput(&l, fn->async ? ") async -> " : ") -> ");
    lput(&l, tlstr(k, &fn->ret, buf, sizeof buf));
    out->active = commas;
    if (out->nparams > 0 && out->active >= out->nparams && fn->par.tail)
        out->active = out->nparams - 1;
    /* An argument written with a label is that parameter's
       (docs/language/functions.md#argument-labels). */
    if (fn->labels && argfrom + 1 < f->S.n && f->S.items[argfrom].t == TKC_NAME &&
        f->S.items[argfrom + 1].t == TKC_COLON && f->S.items[argfrom + 1].pos < pos) {
        const tkt_Item *li = &f->S.items[argfrom];
        Atom *want = atom(k, f->S.src + li->pos, li->end - li->pos);
        for (i = skip; i < fn->par.n; i++)
            if (fn->labels[i] == want)
                out->active = i - skip;
    }
    k->jmp = NULL;
    out->label = dupstr(l.p);
    out->doc = df && df->parsed ? doccomment(df, dp) : NULL;
    return out->label != NULL;
}
