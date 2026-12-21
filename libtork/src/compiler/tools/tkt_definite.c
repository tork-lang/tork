/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/* Definite initialization (docs/toolchain/check.md#definite-initialization):
   a typed nonoptional `var` without a value must be assigned on every path
   before a read or a capture. A bounded walk of one function body over a
   bit set of its candidate locals; it changes no type, fact or runtime code. */
#include "tkt_check.h"
#include "tkt_flow.h"

#define AS(T, n) ((const T *)(const void *)(n))
#define DEAD (~(uint64_t)0)    /* no continuing path: the identity of a join */
#define MAXLOCALS 64

typedef struct Definite {
    K *k;
    const tkc_Local *locals[MAXLOCALS];
    uint32_t n;
    uint64_t reported;
    uint64_t soft;              /* unannotated locals: a read is W1018, not E1004 */
    uint64_t *brk;             /* the innermost break target's join, or NULL */
    int closure;               /* inside a nested function: reads are captures */
} Definite;

static int indexof(const Definite *d, const tkc_Local *l)
{
    uint32_t i;
    if (l == NULL) return -1;
    for (i = 0; i < d->n; i++)
        if (d->locals[i] == l) return (int)i;
    return -1;
}

static void readname(Definite *d, const tkc_EName *n, uint64_t s)
{
    int i;
    if (n->h.res != TKC_RLOCAL && n->h.res != TKC_RUPVAL) return;
    i = indexof(d, n->local);
    if (i < 0 || (s >> i & 1) || (d->reported >> i & 1)) return;
    if (d->soft >> i & 1) {
        /* A capture may run after the assignment: only a read is reported. */
        if (d->closure) return;
        d->reported |= (uint64_t)1 << i;
        kerror(d->k, W1018, n->h.pos, "'%s' may be read before it is assigned (it is nil on this path)", n->name->data);
        return;
    }
    d->reported |= (uint64_t)1 << i;
    kfact(d->k, NULL, NULL, d->locals[i]->pos, FACT_UNINIT, FACT_PROVEN, 0);
    if (d->closure)
        kerror(d->k, E1004, n->h.pos, "'%s' is captured before it is assigned on every path; assign it before the closure",
               n->name->data);
    else
        kerror(d->k, E1004, n->h.pos, "'%s' is read before it is assigned on every path; give it a value first",
               n->name->data);
}

static uint64_t block(Definite *d, const tkc_Node *b, uint64_t s);
static uint64_t stmt(Definite *d, const tkc_Node *x, uint64_t s);
static void expr(Definite *d, const tkc_Node *e, uint64_t s);

/* A nested function reads the state where it is created; its own
   assignments never initialize the outer local. */
static void function(Definite *d, const tkc_Func *f, uint64_t s)
{
    uint64_t *brk = d->brk;
    uint32_t i;
    if (f == NULL) return;
    d->brk = NULL;
    d->closure++;
    for (i = 0; i < f->nparams; i++) expr(d, f->params[i].def, s);
    (void)block(d, f->body, s);
    d->closure--;
    d->brk = brk;
}

static void expr(Definite *d, const tkc_Node *e, uint64_t s)
{
    uint32_t i;
    if (e == NULL || s == DEAD) return;
    kwork(d->k, KWORK_AST, 1);
    switch (e->kind) {
    case TKC_ENAME:
        readname(d, AS(tkc_EName, e), s);
        break;
    case TKC_EFIELD: case TKC_ESUPER: case TKC_EMEMBER:
        if (!(e->kind == TKC_EFIELD && (e->flags & TKC_NF_SELECT))) expr(d, AS(tkc_EField, e)->obj, s);
        break;
    case TKC_EINDEX:
        expr(d, AS(tkc_EIndex, e)->obj, s);
        expr(d, AS(tkc_EIndex, e)->key, s);
        break;
    case TKC_ECALL: {
        const tkc_ECall *c = AS(tkc_ECall, e);
        expr(d, c->fn, s);
        for (i = 0; i < c->n; i++) expr(d, c->args[i], s);
        break;
    }
    case TKC_EUNARY: case TKC_EPAREN:
        expr(d, AS(tkc_EUnary, e)->e, s);
        break;
    case TKC_EBINARY:
        expr(d, AS(tkc_EBinary, e)->l, s);
        expr(d, AS(tkc_EBinary, e)->r, s);
        break;
    case TKC_EIS:
        expr(d, AS(tkc_EIs, e)->e, s);
        break;
    case TKC_ETERNARY:
        expr(d, AS(tkc_ETernary, e)->c, s);
        expr(d, AS(tkc_ETernary, e)->a, s);
        expr(d, AS(tkc_ETernary, e)->b, s);
        break;
    case TKC_EINTERP: case TKC_ETUPLE: case TKC_EARRAY:
        for (i = 0; i < AS(tkc_EList, e)->n; i++) expr(d, AS(tkc_EList, e)->items[i], s);
        break;
    case TKC_ETABLE: {
        const tkc_ETable *t = AS(tkc_ETable, e);
        for (i = 0; i < t->n; i++) {
            if (t->keys) expr(d, t->keys[i], s);
            expr(d, t->vals[i], s);
        }
        break;
    }
    case TKC_EFUNC:
        function(d, AS(tkc_EFunc, e)->f, s);
        break;
    default:
        break;
    }
}


static uint64_t conds(Definite *d, const tkc_Cond *c, uint32_t n, uint64_t s)
{
    uint32_t i;
    for (i = 0; i < n; i++) expr(d, c[i].e, s);
    return s;
}

static uint64_t ifchain(Definite *d, const tkc_SIf *x, uint64_t s)
{
    uint64_t body, other;
    s = conds(d, x->conds, x->n, s);
    body = block(d, x->body, s);
    other = x->orelse ? (x->orelse->kind == TKC_SIF ? ifchain(d, AS(tkc_SIf, x->orelse), s) : block(d, x->orelse, s)) : s;
    return body & other;
}

enum { ZERO, ONCE, FOREVER };

/* A loop body under its own break target; the result is the state after
   the loop, joined with every break: the entry state when the body may run
   zero times, the body's end when it runs at least once, and only the
   breaks when the loop never ends by its condition. */
static uint64_t loop(Definite *d, const tkc_Node *body, uint64_t entry, int mode, uint64_t *end)
{
    uint64_t *saved = d->brk, brk = DEAD, after;
    d->brk = &brk;
    after = block(d, body, entry);
    d->brk = saved;
    if (end) *end = after;
    return (mode == ZERO ? entry : mode == ONCE ? after : DEAD) & brk;
}

static uint64_t stmt(Definite *d, const tkc_Node *x, uint64_t s)
{
    uint32_t i;
    if (s == DEAD) return DEAD;
    kwork(d->k, KWORK_AST, 1);
    switch (x->kind) {
    case TKC_SLOCAL: {
        const tkc_SLocal *l = AS(tkc_SLocal, x);
        for (i = 0; i < l->nv; i++) expr(d, l->vals[i], s);
        if (!d->closure && (kneedsinit(d->k, l) || ksoftinit(d->k, l))) {
            int at = indexof(d, l->targets[0].local);
            if (at < 0 && d->n < MAXLOCALS) {
                at = (int)d->n;
                d->locals[d->n++] = l->targets[0].local;
                if (!kneedsinit(d->k, l)) d->soft |= (uint64_t)1 << at;
            }
            if (at >= 0) s &= ~((uint64_t)1 << at);
        }
        return s;
    }
    case TKC_SASSIGN: {
        const tkc_SAssign *a = AS(tkc_SAssign, x);
        for (i = 0; i < a->nv; i++) expr(d, a->vals[i], s);
        for (i = 0; i < a->nt; i++) {
            const tkc_Node *t = a->targets[i];
            if (t->kind == TKC_ENAME) {
                int at = indexof(d, AS(tkc_EName, t)->local);
                /* A compound assignment reads its target first. */
                if (a->h.op != TKC_BNONE) readname(d, AS(tkc_EName, t), s);
                if (at >= 0 && !d->closure) s |= (uint64_t)1 << at;
            } else expr(d, t, s);
        }
        return s;
    }
    case TKC_SEXPR: {
        const tkc_Node *e = AS(tkc_SExpr, x)->e;
        expr(d, e, s);
        return tkt_exitcall(e) ? DEAD : s;
    }
    case TKC_STHROW:
        expr(d, AS(tkc_SExpr, x)->e, s);
        return DEAD;
    case TKC_SRETURN:
        for (i = 0; i < AS(tkc_EList, x)->n; i++) expr(d, AS(tkc_EList, x)->items[i], s);
        return DEAD;
    case TKC_SBREAK:
        if (d->brk) *d->brk &= s;
        return DEAD;
    case TKC_SCONTINUE:
        return DEAD;
    case TKC_SIF:
        return ifchain(d, AS(tkc_SIf, x), s);
    case TKC_SGUARD: {
        const tkc_SIf *g = AS(tkc_SIf, x);
        s = conds(d, g->conds, g->n, s);
        (void)block(d, g->body, s);
        return s;
    }
    case TKC_SWHILE: {
        const tkc_SIf *w = AS(tkc_SIf, x);
        int forever = w->n == 1 && !w->conds[0].bind && w->conds[0].e->kind == TKC_ETRUE;
        s = conds(d, w->conds, w->n, s);
        return loop(d, w->body, s, forever ? FOREVER : ZERO, NULL);
    }
    case TKC_SREPEAT: {
        const tkc_SRepeat *r = AS(tkc_SRepeat, x);
        uint64_t end, after = loop(d, r->body, s, ONCE, &end);
        expr(d, r->cond, end);
        return after;
    }
    case TKC_SFOR: {
        const tkc_SFor *f = AS(tkc_SFor, x);
        expr(d, f->a, s);
        expr(d, f->b, s);
        expr(d, f->c, s);
        return loop(d, f->body, s, ZERO, NULL);
    }
    case TKC_SSWITCH: {
        const tkc_SSwitch *w = AS(tkc_SSwitch, x);
        uint64_t *saved = d->brk, brk = DEAD, after = DEAD;
        expr(d, w->subj, s);
        d->brk = &brk;
        for (i = 0; i < w->ncase; i++) {
            const tkc_Case *c = &w->cases[i];
            uint32_t j;
            for (j = 0; j < c->npat; j++) {
                expr(d, c->pats[j].a, s);
                expr(d, c->pats[j].b, s);
            }
            expr(d, c->where, s);
            after &= block(d, c->body, s);
        }
        if (w->dflt) after &= block(d, w->dflt, s);
        else if (kswitchcovered(d->k, x) != 1) after &= s;
        d->brk = saved;
        return after & brk;
    }
    case TKC_SDO: {
        const tkc_SDo *t = AS(tkc_SDo, x);
        /* The error may come before any assignment in the body. */
        uint64_t after = block(d, t->body, s);
        for (i = 0; i < t->ncatch; i++) after &= block(d, t->catches[i].body, s);
        return after;
    }
    case TKC_SBLOCK:
        return block(d, x, s);
    case TKC_SFUNC:
        function(d, AS(tkc_SFunc, x)->f, s);
        return s;
    default:
        return s;
    }
}

static uint64_t block(Definite *d, const tkc_Node *b, uint64_t s)
{
    uint32_t i;
    if (b == NULL) return s;
    if (b->kind != TKC_SBLOCK) return stmt(d, b, s);
    for (i = 0; i < AS(tkc_EList, b)->n && s != DEAD; i++)
        s = stmt(d, AS(tkc_EList, b)->items[i], s);
    return s;
}

void kdefinite(K *k, const tkc_Node *body)
{
    Definite d;
    if (body == NULL || k->quiet) return;
    memset(&d, 0, sizeof d);
    d.k = k;
    (void)block(&d, body, 0);
}
