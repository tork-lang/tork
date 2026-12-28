/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/* Checker-only function facts. Source bodies are collected once per generation;
   neither callable type equality nor runtime prototypes own these records. */
#include <stdlib.h>
#include "tkt_check.h"

#define AS(T, p) ((const T *)(const void *)(p))

static const tkc_Node *unparen(K *k, const tkc_Node *e)
{
    while (e && e->kind == TKC_EPAREN) {
        kwork(k, KWORK_AST, 1);
        e = AS(tkc_EUnary, e)->e;
    }
    return e;
}

#define PATHSCAN 16             /* paths a summary scans before it indexes them */

/* A path's identity for s->pathindex. A number key hashes by value, so 0 and
   -0, which are equal, hash alike; NaN equals no key and is never found. */
static uint32_t pathhash(const EffectPath *parent, const tkc_Local *root, int kind, const Atom *key,
                         double number, int64_t integer)
{
    uint64_t h = (uint64_t)(uintptr_t)parent * UINT64_C(0x9E3779B97F4A7C15);
    uint64_t bits;
    h ^= (uint64_t)(uintptr_t)root + UINT64_C(0x632BE59BD9B4E019) + (h << 6) + (h >> 2);
    h ^= (uint64_t)(uintptr_t)key + (uint64_t)kind + (h << 6) + (h >> 2);
    if (kind == KEY_INTEGER) bits = (uint64_t)integer;
    else if (number == 0) bits = 0;
    else memcpy(&bits, &number, sizeof bits);
    h ^= bits + (h << 6) + (h >> 2);
    return (uint32_t)(h ^ (h >> 32));
}

/* Rehashes s->paths into an index twice the size, or the first one. */
static void pathgrow(K *k, Summary *s)
{
    uint32_t mask = s->pathmask ? s->pathmask * 2 + 1 : 4 * PATHSCAN - 1, i;
    EffectPath **index = (EffectPath **)kfilealloc(s->file, NULL, ((size_t)mask + 1) * sizeof *index);
    EffectPath *p;
    memset(index, 0, ((size_t)mask + 1) * sizeof *index);
    for (p = s->paths; p; p = p->next) {
        kwork(k, KWORK_AST, 1);
        for (i = pathhash(p->parent, p->root, p->kind, p->key, p->keyvalue.number, p->keyvalue.integer) & mask;
             index[i]; i = (i + 1) & mask)
            ;
        index[i] = p;
    }
    kfilealloc(s->file, s->pathindex, 0);
    s->pathindex = index;
    s->pathmask = mask;
}

static int samepath(const EffectPath *p, const EffectPath *parent, const tkc_Local *root, int kind,
                    const Atom *key, double number, int64_t integer)
{
    return p->parent == parent && p->root == root && p->kind == kind && p->key == key &&
           (kind == KEY_INTEGER ? p->keyvalue.integer == integer : p->keyvalue.number == number);
}

static EffectPath *pathpart(K *k, Summary *s, EffectPath *parent,
                            const tkc_Local *root, int kind, Atom *key, double number, int64_t integer)
{
    EffectPath *p;
    uint32_t i, slot = 0;
    if (s->npath < PATHSCAN) {
        for (p = s->paths; p; p = p->next) {
            kwork(k, KWORK_AST, 1);
            if (samepath(p, parent, root, kind, key, number, integer)) {
                if (!s->collected || s->preparing) p->observed = 1;
                return p;
            }
        }
    } else {
        if ((s->npath + 1) * 2 > s->pathmask) pathgrow(k, s);
        for (slot = pathhash(parent, root, kind, key, number, integer) & s->pathmask; (p = s->pathindex[slot]) != NULL;
             slot = (slot + 1) & s->pathmask) {
            kwork(k, KWORK_AST, 1);
            if (samepath(p, parent, root, kind, key, number, integer)) {
                if (!s->collected || s->preparing) p->observed = 1;
                return p;
            }
        }
    }
    p = KNEW(k, EffectPath);
    p->parent = parent;
    p->root = root;
    p->kind = (uint8_t)kind;
    p->observed = !s->collected || s->preparing;
    p->key = key;
    if (kind == KEY_INTEGER) p->keyvalue.integer = integer;
    else p->keyvalue.number = number;
    p->parameter = UINT32_MAX;
    if (parent) {
        p->depth = parent->depth + 1;
        p->rootkind = parent->rootkind;
        p->parameter = parent->parameter;
    } else {
        p->rootkind = (root->flags & TKC_LF_MODULE) ? ROOT_MODULE :
                      root->func == s->decl ? ROOT_LOCAL : ROOT_CAPTURE;
        for (i = 0; i < s->decl->nparams; i++) {
            kwork(k, KWORK_AST, 1);
            if (s->decl->params[i].b.local == root) {
                p->rootkind = (root->flags & TKC_LF_SELF) ? ROOT_RECEIVER : ROOT_PARAM;
                p->parameter = i;
                break;
            }
        }
    }
    p->next = s->paths;
    s->paths = p;
    s->npath++;
    if (s->pathindex) s->pathindex[slot] = p;
    return p;
}

EffectPath *keffectlocal(K *k, Summary *s, const tkc_Local *local, Atom *field)
{
    EffectPath *root = pathpart(k, s, NULL, local, KEY_ROOT, NULL, 0, 0);
    return field ? pathpart(k, s, root, local, KEY_STRING, field, 0, 0) : root;
}

static EffectPath *path(K *k, Summary *s, const tkc_Node *node, unsigned depth)
{
    const tkc_Node *e = unparen(k, node), *key;
    EffectPath *parent;
    if (!e) return NULL;
    kwork(k, KWORK_AST, 1);
    if (depth >= TKC_MAXDEPTH) kabort(k, TKT_OP_WORK);
    switch (e->kind) {
    case TKC_ENAME: {
        const tkc_EName *n = AS(tkc_EName, e);
        if (e->res == TKC_RGLOBAL || !n->local) return NULL;
        return pathpart(k, s, NULL, n->local, KEY_ROOT, NULL, 0, 0);
    }
    case TKC_EFIELD:
        parent = path(k, s, AS(tkc_EField, e)->obj, depth + 1);
        return parent ? pathpart(k, s, parent, parent->root, KEY_STRING,
                                 natom(k, AS(tkc_EField, e)->name), 0, 0) : NULL;
    case TKC_EINDEX:
        parent = path(k, s, AS(tkc_EIndex, e)->obj, depth + 1);
        if (!parent) return NULL;
        key = unparen(k, AS(tkc_EIndex, e)->key);
        if (key && key->kind == TKC_ESTRING)
            return pathpart(k, s, parent, parent->root, KEY_STRING,
                            natom(k, AS(tkc_EString, key)->s), 0, 0);
        if (key && key->kind == TKC_EINTEGER)
            return pathpart(k, s, parent, parent->root, KEY_INTEGER, NULL, 0, AS(tkc_EInteger, key)->i);
        if (key && key->kind == TKC_ENUMBER) {
            double n = AS(tkc_ENumber, key)->n;
            /* Normalize equal numeric keys without rounding large Int keys. */
            if (n >= -9223372036854775808.0 && n < 9223372036854775808.0 && (double)(int64_t)n == n)
                return pathpart(k, s, parent, parent->root, KEY_INTEGER, NULL, 0, (int64_t)n);
            return pathpart(k, s, parent, parent->root, KEY_NUMBER, NULL, n, 0);
        }
        if (key && (key->kind == TKC_ETRUE || key->kind == TKC_EFALSE))
            return pathpart(k, s, parent, parent->root, KEY_BOOL, NULL, key->kind == TKC_ETRUE, 0);
        return pathpart(k, s, parent, parent->root, KEY_WILD, NULL, 0, 0);
    default:
        return NULL;
    }
}

EffectPath *keffectpath(K *k, Summary *s, const tkc_Node *node)
{
    return path(k, s, node, 0);
}

static const tkc_Func *sourcefunc(K *k, const tkc_Node *node)
{
    const tkc_Node *e = unparen(k, node);
    if (!e) return NULL;
    if (e->kind == TKC_EFUNC) return AS(tkc_EFunc, e)->f;
    if (e->kind == TKC_ENAME && e->res != TKC_RGLOBAL) {
        const tkc_Local *l = AS(tkc_EName, e)->local;
        if (l && (l->flags & TKC_LF_FUNC) && !(l->flags & TKC_LF_ASSIGNED)) return l->decl;
    }
    return NULL;
}

static Effect *effect(K *k, Summary *s, int kind, const tkc_Node *node,
                      const tkc_Node *target, const tkc_Node *value, unsigned context)
{
    Effect *e = KNEW(k, Effect);
    kwork(k, KWORK_AST, 1);
    e->kind = (uint8_t)kind;
    e->context = (uint8_t)context;
    e->node = node;
    e->value = value;
    e->order = s->neffect;
    e->pos = node->pos;
    e->end = tkt_spanend(&s->file->S, e->pos);
    e->path = keffectpath(k, s, target);
    e->valuepath = target == value ? e->path : keffectpath(k, s, value);
    if (s->last) s->last->next = e;
    else s->first = e;
    s->last = e;
    s->neffect++;
    return e;
}

static void collect(K *k, Summary *s, const tkc_Node *node, unsigned context, unsigned depth)
{
    uint32_t i, j, b;
    Effect *e;
    if (!node) return;
    kwork(k, KWORK_AST, 1);
    if (depth >= TKC_MAXDEPTH) kabort(k, TKT_OP_WORK);
#define WALK(n) collect(k, s, (n), context, depth + 1)
#define BRANCH(n) collect(k, s, (n), context | EFFECT_CONDITIONAL, depth + 1)
    switch (node->kind) {
    case TKC_SBLOCK: case TKC_EINTERP: case TKC_ETUPLE: case TKC_EARRAY: {
        const tkc_EList *l = AS(tkc_EList, node);
        if ((node->kind == TKC_EINTERP || node->kind == TKC_EARRAY) && k->a_alloc)
            kaddsummaryeffect(k, s, k->a_alloc, s->file, node->pos, node->pos);
        for (i = 0; i < l->n; i++) {
            WALK(l->items[i]);
            if (node->kind == TKC_SBLOCK &&
                (l->items[i]->kind == TKC_SRETURN || l->items[i]->kind == TKC_STHROW ||
                 l->items[i]->kind == TKC_SBREAK || l->items[i]->kind == TKC_SCONTINUE)) break;
        }
        break;
    }
    case TKC_SLOCAL: {
        const tkc_SLocal *l = AS(tkc_SLocal, node);
        for (i = 0; i < l->nv; i++) WALK(l->vals[i]);
        for (i = 0; i < l->nt; i++) {
            e = effect(k, s, EFFECT_BIND, node, NULL, i < l->nv ? l->vals[i] : NULL,
                       context | (l->nt > 1 ? EFFECT_PARALLEL : 0));
            if (l->targets[i].local)
                e->path = pathpart(k, s, NULL, l->targets[i].local, KEY_ROOT, NULL, 0, 0);
        }
        break;
    }
    case TKC_SASSIGN: {
        const tkc_SAssign *a = AS(tkc_SAssign, node);
        if (a->h.op == TKC_BCONCAT && k->a_alloc)
            kaddsummaryeffect(k, s, k->a_alloc, s->file, node->pos, node->pos);
        if (a->h.op != TKC_BNONE && a->nt == 1 && a->nv == 1) {
            const tkc_Node *target = unparen(k, a->targets[0]);
            unsigned assignmentcontext = context | EFFECT_COMPOUND;
            WALK(target);
            if (a->h.op == TKC_BCOALESCE) {
                BRANCH(a->vals[0]);
                assignmentcontext |= EFFECT_CONDITIONAL;
            } else WALK(a->vals[0]);
            effect(k, s, EFFECT_DISPATCH, node, NULL, NULL, assignmentcontext);
            effect(k, s, target->kind == TKC_ENAME ? EFFECT_BIND : EFFECT_WRITE,
                   target, target, a->vals[0], assignmentcontext);
            break;
        }
        for (i = 0; i < a->nv; i++) WALK(a->vals[i]);
        for (i = 0; i < a->nt; i++) {
            const tkc_Node *target = unparen(k, a->targets[i]);
            if (target->kind == TKC_EFIELD) WALK(AS(tkc_EField, target)->obj);
            else if (target->kind == TKC_EINDEX) {
                WALK(AS(tkc_EIndex, target)->obj);
                WALK(AS(tkc_EIndex, target)->key);
            } else WALK(target);
            if (a->h.op != TKC_BNONE) effect(k, s, EFFECT_DISPATCH, node, NULL, NULL, context);
            effect(k, s, target->kind == TKC_ENAME ? EFFECT_BIND : EFFECT_WRITE,
                   target, target, i < a->nv ? a->vals[i] : NULL,
                   context | (a->nt > 1 ? EFFECT_PARALLEL : 0) |
                   (a->h.op != TKC_BNONE ? EFFECT_COMPOUND : 0));
        }
        break;
    }
    case TKC_SRETURN: {
        const tkc_EList *l = AS(tkc_EList, node);
        for (i = 0; i < l->n; i++) WALK(l->items[i]);
        e = effect(k, s, EFFECT_RETURN, node, l->n == 1 ? l->items[0] : NULL,
                   l->n == 1 ? l->items[0] : NULL, context);
        e->callback = CALLBACK_ESCAPING;
        break;
    }
    case TKC_ECALL: {
        const tkc_ECall *c = AS(tkc_ECall, node);
        WALK(c->fn);
        if (c->h.res == TKC_CCTOR && k->a_alloc &&
            (!c->type || !c->type->decl || !c->type->decl->is_value))
            kaddsummaryeffect(k, s, k->a_alloc, s->file, node->pos, node->pos);
        if (c->h.res == TKC_CCTOR && c->type && c->type->decl && c->type->decl->fill) {
            e = effect(k, s, EFFECT_DEFAULTS, node, NULL, NULL, context);
            e->callee = c->type->decl->fill;
        }
        for (i = 0; i < c->n; i++) {
            WALK(c->args[i]);
            /* Actual argument prefixes bound later path composition. */
            (void)keffectpath(k, s, c->args[i]);
        }
        e = effect(k, s, EFFECT_CALL, node, c->fn, NULL, context);
        e->callee = sourcefunc(k, c->fn);
        e->callback = (context & EFFECT_DEFERRED) ? CALLBACK_DEFERRED : CALLBACK_IMMEDIATE;
        break;
    }
    case TKC_EFIELD: case TKC_ESUPER: case TKC_EMEMBER:
        WALK(AS(tkc_EField, node)->obj);
        effect(k, s, EFFECT_DISPATCH, node, node, NULL, context);
        break;
    case TKC_EINDEX:
        WALK(AS(tkc_EIndex, node)->obj);
        WALK(AS(tkc_EIndex, node)->key);
        effect(k, s, EFFECT_DISPATCH, node, node, NULL, context);
        break;
    case TKC_EPAREN:
        WALK(AS(tkc_EUnary, node)->e);
        break;
    case TKC_EUNARY:
        if (node->op == TKC_UTRYQ)
            collect(k, s, AS(tkc_EUnary, node)->e, context | EFFECT_PROTECTED, depth + 1);
        else WALK(AS(tkc_EUnary, node)->e);
        if (node->op == TKC_UAWAIT)
            effect(k, s, EFFECT_SUSPEND, node, NULL, AS(tkc_EUnary, node)->e, context);
        else if (node->op == TKC_UNEG || node->op == TKC_ULEN)
            effect(k, s, EFFECT_DISPATCH, node, NULL, NULL, context);
        break;
    case TKC_EBINARY: {
        const tkc_EBinary *v = AS(tkc_EBinary, node);
        if (node->op == TKC_BCONCAT && k->a_alloc)
            kaddsummaryeffect(k, s, k->a_alloc, s->file, node->pos, node->pos);
        WALK(v->l);
        if (node->op == TKC_BAND || node->op == TKC_BOR || node->op == TKC_BCOALESCE) BRANCH(v->r);
        else {
            WALK(v->r);
            effect(k, s, EFFECT_DISPATCH, node, NULL, NULL, context);
        }
        break;
    }
    case TKC_EIS:
        WALK(AS(tkc_EIs, node)->e);
        WALK(AS(tkc_EIs, node)->type);
        effect(k, s, EFFECT_DISPATCH, node, NULL, NULL, context);
        break;
    case TKC_ETYPE: WALK(AS(tkc_EType, node)->path); break;
    case TKC_ETERNARY:
        WALK(AS(tkc_ETernary, node)->c);
        BRANCH(AS(tkc_ETernary, node)->a);
        BRANCH(AS(tkc_ETernary, node)->b);
        break;
    case TKC_ETABLE: {
        const tkc_ETable *t = AS(tkc_ETable, node);
        if (k->a_alloc)
            kaddsummaryeffect(k, s, k->a_alloc, s->file, node->pos, node->pos);
        for (i = 0; i < t->n; i++) { WALK(t->keys[i]); WALK(t->vals[i]); }
        break;
    }
    case TKC_SEXPR: case TKC_STHROW:
        WALK(AS(tkc_SExpr, node)->e);
        if (node->kind == TKC_STHROW)
            effect(k, s, EFFECT_THROW, node, NULL, AS(tkc_SExpr, node)->e, context);
        break;
    case TKC_SIF: case TKC_SGUARD: case TKC_SWHILE: {
        const tkc_SIf *v = AS(tkc_SIf, node);
        if (node->kind == TKC_SWHILE) {
            s->effects |= SUMMARY_UNBOUNDED;
            if (!s->unboundedpos) s->unboundedpos = node->pos;
        }
        for (i = 0; i < v->n; i++) {
            collect(k, s, v->conds[i].e, context | (i ? EFFECT_CONDITIONAL : 0), depth + 1);
        }
        BRANCH(v->body);
        BRANCH(v->orelse);
        break;
    }
    case TKC_SREPEAT:
        s->effects |= SUMMARY_UNBOUNDED;
        if (!s->unboundedpos) s->unboundedpos = node->pos;
        WALK(AS(tkc_SRepeat, node)->body);
        WALK(AS(tkc_SRepeat, node)->cond);
        break;
    case TKC_SFOR: {
        const tkc_SFor *v = AS(tkc_SFor, node);
        WALK(v->a); WALK(v->b); WALK(v->c);
        if (node->op != TKC_FNUM && node->op != TKC_FSTRIDE)
            effect(k, s, EFFECT_DISPATCH, node, v->a, NULL, context);
        BRANCH(v->body);
        break;
    }
    case TKC_SSWITCH: {
        const tkc_SSwitch *v = AS(tkc_SSwitch, node);
        WALK(v->subj);
        for (i = 0; i < v->ncase; i++) {
            const tkc_Case *c = &v->cases[i];
            for (j = 0; j < c->npat; j++) {
                BRANCH(c->pats[j].a); BRANCH(c->pats[j].b);
                for (b = 0; b < c->pats[j].nbind; b++) BRANCH(c->pats[j].binds[b].e);
            }
            BRANCH(c->where); BRANCH(c->body);
        }
        BRANCH(v->dflt);
        break;
    }
    case TKC_SDO: {
        const tkc_SDo *v = AS(tkc_SDo, node);
        unsigned bodycontext = context;
        for (i = 0; i < v->ncatch; i++)
            if (!v->catches[i].type) bodycontext |= EFFECT_PROTECTED;
        collect(k, s, v->body, bodycontext, depth + 1);
        for (i = 0; i < v->ncatch; i++) {
            BRANCH(v->catches[i].type); BRANCH(v->catches[i].body);
        }
        break;
    }
    case TKC_SFUNC: {
        const tkc_SFunc *v = AS(tkc_SFunc, node);
        /* A dotted function declaration stores a closure, but does not run it. */
        if (v->target) {
            if (v->target->kind == TKC_EFIELD) WALK(AS(tkc_EField, v->target)->obj);
            else if (v->target->kind == TKC_EINDEX) {
                WALK(AS(tkc_EIndex, v->target)->obj);
                WALK(AS(tkc_EIndex, v->target)->key);
            } else WALK(v->target);
            e = effect(k, s, EFFECT_WRITE, v->target, v->target, NULL, context);
            e->callee = v->f;
        }
        break;
    }
    case TKC_STYPE: {
        const tkc_SType *v = AS(tkc_SType, node);
        for (i = 0; i < v->ninh; i++) WALK(v->inherits[i]);
        WALK(v->target);
        for (i = 0; i < v->nmem; i++) {
            kwork(k, KWORK_AST, 1);
            if (v->mems[i].kind == TKC_MPROP && (v->mems[i].flags & TKC_MF_STATIC))
                WALK(v->mems[i].value);
        }
        break;
    }
    case TKC_EOBJ:
        if (k->a_alloc)
            kaddsummaryeffect(k, s, k->a_alloc, s->file, node->pos, node->pos);
        WALK(AS(tkc_EObj, node)->meta);
        break;
    case TKC_EFUNC:
        if (k->a_alloc)
            kaddsummaryeffect(k, s, k->a_alloc, s->file, node->pos, node->pos);
        break;
    /* Other literals and declarations do not invoke user code. */
    default: break;
    }
#undef WALK
#undef BRANCH
}

Summary *ksummary(K *k, File *file, const tkc_Func *decl)
{
    Summary *s = (Summary *)pget(&k->summaries, decl);
    File *saved = k->cur;
    uint32_t i;
    if (s) {
        if (s->file != file || s->generation != file->generation)
            kabort(k, TKT_OP_INVARIANT);
        return s;
    }
    k->cur = file;
    ktouchfile(k, file, file);
    s = KNEW(k, Summary);
    s->file = file;
    s->decl = decl;
    s->generation = file->generation;
    s->configuration = k->configuration;
    s->definitions = k->definitions;
    s->declaredthrows = (decl->flags & TKC_FF_THROWS) != 0;
    s->declaredasync = (decl->flags & TKC_FF_ASYNC) != 0;
    s->bodyunknown = file->isdefs || !decl->body;
    s->next = file->summaries;
    file->summaries = s;
    pset(k, &k->summaries, decl, s);
    if (!s->bodyunknown) {
        for (i = 0; i < decl->nparams; i++)
            collect(k, s, decl->params[i].def, EFFECT_CONDITIONAL, 0);
        collect(k, s, decl->body, 0, 0);
    }
    s->collected = 1;
    k->cur = saved;
    return s;
}

/* ---- Symbolic inputs and resolved call edges. ---- */

typedef struct Binding {
    const tkc_Local *local;
    EffectPath *path;
    const tkc_Func *function;
    Ty *type;                  /* source-declared/constructed receiver type */
    SummaryValue value;
    SummaryEdge *fromcall, *task;
    EffectPath *snapshot;
    uint32_t snapshotorder;
    SummaryWrite *snapshotparent;
} Binding;

static Binding *binding(K *k, Binding *bindings, uint32_t n, const tkc_Local *local)
{
    uint32_t i;
    for (i = n; i-- > 0;) {
        kwork(k, KWORK_AST, 1);
        if (bindings[i].local == local) return &bindings[i];
    }
    return NULL;
}

static EffectPath *rootpath(K *k, Summary *s, const tkc_Local *root)
{
    return pathpart(k, s, NULL, root, KEY_ROOT, NULL, 0, 0);
}

/* Appending is iterative: a source path can be long without consuming the C
   stack. Growth across recursive calls is bounded separately below. */
static EffectPath *append(K *k, Summary *s, EffectPath *base, const EffectPath *suffix)
{
    const EffectPath **parts, *p;
    const EffectPath *single = suffix;
    uint32_t n = suffix ? suffix->depth : 0, i;
    if (!base || !suffix || !n || base->kind == KEY_TAIL) return base;
    if (!base->depth && base->root == suffix->root) return (EffectPath *)(void *)suffix;
    parts = n == 1 ? &single : (const EffectPath **)kalloc(k, n * sizeof *parts);
    for (p = suffix, i = n; i; p = p->parent) parts[--i] = p;
    for (i = 0; i < n && base->kind != KEY_TAIL; i++) {
        kwork(k, KWORK_AST, 1);
        p = parts[i];
        base = pathpart(k, s, base, base->root, p->kind, p->key,
                        p->kind == KEY_INTEGER ? 0 : p->keyvalue.number,
                        p->kind == KEY_INTEGER ? p->keyvalue.integer : 0);
    }
    if (n != 1) kfree(k, parts);
    return base;
}

EffectPath *keffectappend(K *k, Summary *s, EffectPath *base, const EffectPath *suffix)
{
    return append(k, s, base, suffix);
}

EffectPath *keffectsuffix(K *k, Summary *s, const EffectPath *path, uint32_t skip)
{
    const EffectPath **parts, *part;
    EffectPath *result = rootpath(k, s, path->root);
    uint32_t n, i;
    if (skip > path->depth) kabort(k, TKT_OP_INVARIANT);
    n = path->depth - skip;
    if (!n) return result;
    parts = (const EffectPath **)kalloc(k, n * sizeof *parts);
    for (part = path, i = n; i; part = part->parent) {
        kwork(k, KWORK_AST, 1);
        parts[--i] = part;
    }
    for (i = 0; i < n; i++) {
        part = parts[i];
        kwork(k, KWORK_AST, 1);
        result = pathpart(k, s, result, result->root, part->kind, part->key,
                         part->kind == KEY_INTEGER ? 0 : part->keyvalue.number,
                         part->kind == KEY_INTEGER ? part->keyvalue.integer : 0);
    }
    kfree(k, parts);
    return result;
}

static EffectPath *resolvepath(K *k, Summary *s, Binding *bindings, uint32_t n, EffectPath *p)
{
    Binding *b;
    EffectPath *base;
    if (!p) return NULL;
    b = binding(k, bindings, n, p->root);
    if (b) base = b->path;
    else base = p->rootkind == ROOT_LOCAL ? NULL : rootpath(k, s, p->root);
    return append(k, s, base, p);
}

static const tkc_Func *resolvefunction(K *k, Binding *bindings, uint32_t n, const tkc_Node *node)
{
    const tkc_Node *e = unparen(k, node);
    if (e && e->kind == TKC_ENAME && e->res != TKC_RGLOBAL) {
        Binding *b = binding(k, bindings, n, AS(tkc_EName, e)->local);
        if (b) return b->function;
    }
    return sourcefunc(k, e);
}

/* Declaration types are available before bodies are checked. Do not use a
   transient flow-narrowed type to select a summary for all callers. */
static Ty *pathtype(K *k, Summary *s, EffectPath *path, Ty *type)
{
    Fn *signature;
    const EffectPath **parts, *p;
    uint32_t i;
    if (!path) return NULL;
    signature = (Fn *)pget(&k->fns, path->root->func);
    if (!type && signature) {
        for (i = 0; i < path->root->func->nparams && i < signature->par.n; i++) {
            kwork(k, KWORK_AST, 1);
            if (path->root->func->params[i].b.local == path->root) { type = signature->par.v[i]; break; }
        }
    }
    if (!type && ann(s->file, TKC_ANN_BIND, path->root->pos)) {
        const tkc_Func *scope, **scopes;
        uint32_t count = 0, mark = k->ngscope;
        int quiet = k->quiet;
        for (scope = path->root->func; scope; scope = scope->parent) {
            kwork(k, KWORK_AST, 1);
            count++;
        }
        scopes = (const tkc_Func **)kalloc(k, (count ? count : 1) * sizeof *scopes);
        for (scope = path->root->func, i = count; scope; scope = scope->parent) scopes[--i] = scope;
        k->quiet = 1;
        for (i = 0; i < count; i++) {
            uint32_t j;
            Class *cls = scopes[i]->type ? classfor(k, scopes[i]->type) : NULL;
            if (cls) for (j = 0; j < cls->ngen; j++) gpush(k, cls->gen[j]);
            signature = (Fn *)pget(&k->fns, scopes[i]);
            if (signature) for (j = 0; j < signature->ngen; j++) gpush(k, signature->gen[j]);
        }
        type = annot(k, s->file, TKC_ANN_BIND, path->root->pos);
        k->quiet = quiet;
        gpop(k, mark);
        kfree(k, scopes);
    }
    if (!type || !path->depth) return type;
    parts = (const EffectPath **)kalloc(k, path->depth * sizeof *parts);
    for (p = path, i = path->depth; i; p = p->parent) parts[--i] = p;
    for (i = 0; type && i < path->depth; i++) {
        kwork(k, KWORK_AST, 1);
        p = parts[i];
        type = tresolve(k, tnonnil(k, type));
        if (p->kind == KEY_STRING && type->k == K_CLASS) {
            Mem *member = cmember(k, type->u.cls.c, p->key, 0);
            type = member && member->kind == M_PROP ? member->t : NULL;
        } else if (p->kind == KEY_STRING && type->k == K_TABLE) {
            Field *field = sfield(type->u.tab, p->key);
            type = field ? field->t : NULL;
        } else type = NULL;
    }
    kfree(k, parts);
    return type;
}

/* f->roots indexed for importof: each root import under its declaration, its
   local and its root binding, sorted by (key, kind, order). order is the
   position in f->roots, so the first match of a list scan wins. */
enum { IK_DECL, IK_LOCAL, IK_ROOT };
typedef struct ImportKey {
    uintptr_t key;
    uint32_t kind, order;
    Import *import;
} ImportKey;

static int importkeycmp(const void *a, const void *b)
{
    const ImportKey *x = (const ImportKey *)a, *y = (const ImportKey *)b;
    if (x->key != y->key) return x->key < y->key ? -1 : 1;
    if (x->kind != y->kind) return x->kind < y->kind ? -1 : 1;
    return x->order < y->order ? -1 : x->order > y->order;
}

static void indeximports(K *k, File *f)
{
    Import *import;
    uint32_t n = 0, order = 0;
    ImportKey *keys = (ImportKey *)kfilealloc(f, f->importkeys, (size_t)f->nroots * 3 * sizeof *keys);
    kwork(k, KWORK_DEPENDENCY, f->nroots);
    for (import = f->roots; import; import = import->nextroot, order++) {
        const tkc_SImport *d = import->decl;
        keys[n++] = (ImportKey){(uintptr_t)d, IK_DECL, order, import};
        keys[n++] = (ImportKey){(uintptr_t)d->b.local, IK_LOCAL, order, import};
        if (d->root) keys[n++] = (ImportKey){(uintptr_t)d->root, IK_ROOT, order, import};
    }
    if (n > 1) qsort(keys, n, sizeof *keys, importkeycmp);
    f->importkeys = keys;
    f->nimportkeys = n;
    f->nimportroots = f->nroots;
}

/* The first entry for (key, kind), or NULL. */
static const ImportKey *findimport(const File *f, const void *key, uint32_t kind)
{
    uint32_t lo = 0, hi = f->nimportkeys;
    uintptr_t want = (uintptr_t)key;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        const ImportKey *e = &f->importkeys[mid];
        if (e->key < want || (e->key == want && e->kind < kind)) lo = mid + 1;
        else hi = mid;
    }
    return lo < f->nimportkeys && f->importkeys[lo].key == want && f->importkeys[lo].kind == kind
               ? &f->importkeys[lo] : NULL;
}

/* The import that binds local l in f, or NULL; *selected is its selective
   import when l is a selected name (docs/language/modules.md#selective-imports).
   Selections of one module share its root and module type, so one import per
   module binding (f->roots) is searched, not one per selected name, through
   an index of f->roots: each lookup is one dependency step. */
static Import *importof(K *k, File *f, const tkc_Local *l, const tkc_SImport **selected)
{
    const tkc_SImport *decl = l && (l->flags & TKC_LF_IMPORT) ? l->value.import : NULL;
    const ImportKey *a, *b;
    *selected = decl && decl->module && decl->b.local == l ? decl : NULL;
    if (f->roots == NULL) return NULL;
    if (f->importkeys == NULL || f->nimportroots != f->nroots) indeximports(k, f);
    kwork(k, KWORK_DEPENDENCY, 1);
    if (*selected) {
        a = (*selected)->root ? findimport(f, (*selected)->root, IK_ROOT) : findimport(f, *selected, IK_DECL);
        return a ? a->import : NULL;
    }
    a = findimport(f, l, IK_LOCAL);
    b = findimport(f, l, IK_ROOT);
    if (a && b) return a->order <= b->order ? a->import : b->import;
    return a ? a->import : b ? b->import : NULL;
}

static Ty *sourcetype(K *k, Summary *s, Binding *bindings, uint32_t n, const tkc_Node *node)
{
    const tkc_Node *e = unparen(k, node);
    EffectPath *raw, *resolved;
    Binding *b;
    Ty *type;
    if (!e) return NULL;
    switch (e->kind) {
    case TKC_ENUMBER: return TY_NUMBER;
    case TKC_EINTEGER: return TY_INT;
    case TKC_ESTRING: return TY_STRING;
    case TKC_ETRUE: case TKC_EFALSE: return TY_BOOL;
    case TKC_ENIL: return TY_NIL;
    default: break;
    }
    if (e->kind == TKC_ENAME && e->res != TKC_RGLOBAL) {
        const tkc_Local *local = AS(tkc_EName, e)->local;
        if (local && (local->flags & TKC_LF_TYPE) && !(local->flags & TKC_LF_ASSIGNED)) {
            Class *cls = classfor(k, local->type);
            if (cls) return cls->typeobj;
        }
    }
    if (e->kind == TKC_ECALL) {
        const tkc_ECall *call = AS(tkc_ECall, e);
        SummaryEdge *edge;
        Fn *signature;
        const tkc_Func *function;
        if (call->h.res == TKC_CCTOR && call->type) {
            Class *cls = classfor(k, call->type);
            return cls ? cls->self : NULL;
        }
        edge = (SummaryEdge *)pget(&k->summarycalls, e);
        function = edge ? edge->callee->decl : resolvefunction(k, bindings, n, call->fn);
        signature = function ? (Fn *)pget(&k->fns, function) : NULL;
        if (!signature && function && !edge) signature = sigof(k, s->file, function, NULL);
        return signature && signature->ret.n == 1 && !signature->ret.tail ? signature->ret.v[0] : NULL;
    }
    raw = keffectpath(k, s, e);
    if (!raw) return NULL;
    resolved = resolvepath(k, s, bindings, n, raw);
    b = binding(k, bindings, n, raw->root);
    type = b ? b->type : NULL;
    if (!type && !(raw->root->flags & TKC_LF_ASSIGNED)) {
        const tkc_SImport *selected;
        Import *import = importof(k, s->file, raw->root, &selected);
        if (import) {
            type = import->module;
            if (selected && type) {
                Field *field;
                type = tresolve(k, type);
                field = type->k == K_TABLE ? sfield(type->u.tab, natom(k, selected->b.name)) : NULL;
                type = field ? field->t : NULL;
            }
        }
    }
    type = pathtype(k, s, raw, type);
    if (!type && resolved && resolved != raw) {
        b = binding(k, bindings, n, resolved->root);
        type = pathtype(k, s, resolved, b ? b->type : NULL);
    }
    return type;
}

/* Import fields retain declaration provenance independently of callable types.
   Only immutable source exports can identify an executable body. */
static const tkc_Func *importfunction(K *k, Summary *s, Binding *bindings, uint32_t n,
                                     const tkc_Node *node, File **file)
{
    EffectPath *raw = keffectpath(k, s, node), *resolved;
    const tkc_Local *root;
    Import *import;
    Atom *name = NULL;
    Field *field = NULL;
    const tkc_EList *body;
    uint32_t i;
    if (!raw) return NULL;
    resolved = resolvepath(k, s, bindings, n, raw);
    if (!resolved) resolved = raw;
    if (resolved->depth > 1 || (resolved->depth && resolved->kind != KEY_STRING)) return NULL;
    root = resolved->root;
    if (!root || (root->flags & TKC_LF_ASSIGNED)) return NULL;
    if (resolved->depth) name = resolved->key;
    {
        const tkc_SImport *selected;
        Ty *module;
        import = importof(k, s->file, root, &selected);
        if (import) {
            if (!name && selected) name = natom(k, selected->b.name);
            if (!name || !import->module) return NULL;
            module = tresolve(k, import->module);
            if (module->k != K_TABLE) return NULL;
            field = sfield(module->u.tab, name);
        }
    }
    if (!field || field->acc != ACC_LET || !field->file || field->file->isdefs ||
        !field->file->S.main || !field->file->S.main->body) return NULL;
    body = AS(tkc_EList, field->file->S.main->body);
    for (i = 0; i < body->n; i++) {
        const tkc_Node *decl = body->items[i];
        kwork(k, KWORK_AST, 1);
        if (decl->kind == TKC_SFUNC) {
            const tkc_SFunc *function = AS(tkc_SFunc, decl);
            if (function->npath == 1 && function->b.pos == field->pos &&
                function->b.local && !(function->b.local->flags & TKC_LF_ASSIGNED)) {
                *file = field->file;
                return function->f;
            }
        }
    }
    return NULL;
}

static const tkc_Func *constructorfunction(K *k, Summary *s, Binding *bindings, uint32_t n,
                                          const tkc_ECall *call, File **file)
{
    Class *cls = call->h.res == TKC_CCTOR && call->type ? classfor(k, call->type) : NULL;
    if (!cls && call->h.res == TKC_CPLAIN) {
        Ty *type = sourcetype(k, s, bindings, n, call->fn);
        if (type) {
            type = tresolve(k, type);
            if (type->k == K_TYPEOBJ) cls = type->u.cls.c;
        }
    }
    for (; cls; cls = cls->parent) {
        uint32_t i;
        kwork(k, KWORK_DEPENDENCY, 1);
        if (cls->native || cls->kind != C_CLASS) return NULL;
        cfill(k, cls);
        for (i = 0; i < cls->nmem; i++) {
            Mem *member = &cls->mems[i];
            kwork(k, KWORK_AST, 1);
            if (member->kind == M_INIT) {
                if (!member->m || !member->m->f || !member->file || member->file->isdefs) return NULL;
                *file = member->file;
                return member->m->f;
            }
        }
    }
    return NULL;
}

static const tkc_Func *staticfunction(K *k, Summary *s, Binding *bindings, uint32_t n,
                                     const tkc_ECall *call, File **file)
{
    const tkc_Node *fn = unparen(k, call->fn);
    Ty *type;
    Mem *member;
    if (call->h.res != TKC_CPLAIN || !fn || fn->kind != TKC_EFIELD) return NULL;
    type = sourcetype(k, s, bindings, n, AS(tkc_EField, fn)->obj);
    if (!type) return NULL;
    type = tresolve(k, type);
    if (type->k != K_TYPEOBJ || type->u.cls.c->native || type->u.cls.c->kind == C_PROTOCOL) return NULL;
    if (type->u.cls.c->decl && type->u.cls.c->decl->fill &&
        strcmp(AS(tkc_EField, fn)->name->data, "__fill") == 0) {
        *file = type->u.cls.c->file;
        return type->u.cls.c->decl->fill;
    }
    member = cmember(k, type->u.cls.c, natom(k, AS(tkc_EField, fn)->name), 1);
    if (!member || member->kind != M_STATIC || !member->m || !member->m->f ||
        !member->file || member->file->isdefs) return NULL;
    *file = member->file;
    return member->m->f;
}

static const tkc_Func *methodfunction(K *k, Summary *s, Binding *bindings, uint32_t n,
                                     const tkc_ECall *call, const tkc_Node **receiver, File **file)
{
    const tkc_Node *fn = unparen(k, call->fn), *object;
    Atom *name;
    Ty *type;
    Mem *member;
    if (call->h.res == TKC_CSUPER && fn && fn->kind == TKC_ESUPER) {
        const tkc_Func *scope = s->decl;
        Class *parent = call->type ? classfor(k, call->type) : NULL;
        while (!parent && scope) {
            kwork(k, KWORK_AST, 1);
            if (scope->type) {
                Class *owner = classfor(k, scope->type);
                if (owner) { cfill(k, owner); parent = owner->parent; }
                break;
            }
            scope = scope->parent;
        }
        if (!parent || parent->native || parent->kind == C_PROTOCOL) return NULL;
        name = natom(k, AS(tkc_EField, fn)->name);
        cfill(k, parent);
        member = NULL;
        if (!strcmp(name->s, "__init")) {
            uint32_t i;
            for (i = 0; i < parent->nmem; i++) {
                kwork(k, KWORK_AST, 1);
                if (parent->mems[i].kind == M_INIT) { member = &parent->mems[i]; break; }
            }
        } else if (strcmp(name->s, "__deinit")) {
            member = cmember(k, parent, name, 0);
            if (!member) member = cmember(k, parent, name, 1);
        }
        if (!member || !member->m || !member->m->f || !member->file || member->file->isdefs) return NULL;
        *file = member->file;
        return member->m->f;
    }
    if (call->h.res == TKC_CMETHOD && fn && fn->kind == TKC_EFIELD) {
        object = AS(tkc_EField, fn)->obj;
        name = natom(k, AS(tkc_EField, fn)->name);
    } else if (call->h.res == TKC_CPLAIN) {
        object = call->fn;
        name = ATOM(k, "callAsFunction");
    } else return NULL;
    type = sourcetype(k, s, bindings, n, object);
    if (!type) return NULL;
    type = tresolve(k, tnonnil(k, type));
    if (type->k != K_CLASS || type->u.cls.c->kind == C_PROTOCOL || type->u.cls.c->native) return NULL;
    member = cmember(k, type->u.cls.c, name, 0);
    if (!member && call->h.res == TKC_CPLAIN) member = kmetamember(k, type, "__call");
    if (!member || (member->kind != M_METHOD &&
        !(call->h.res == TKC_CPLAIN && (member->kind == M_OP || member->kind == M_STATIC))) ||
        !member->m || !member->m->f || !member->file || member->file->isdefs) return NULL;
    *receiver = object;
    *file = member->file;
    return member->m->f;
}

static SummaryValue valuekind(int kind)
{
    SummaryValue value;
    memset(&value, 0, sizeof value);
    value.kind = (uint8_t)kind;
    return value;
}

static int samevalue(const SummaryValue *a, const SummaryValue *b)
{
    const tkc_Node *x = a->literal, *y = b->literal;
    if (a->kind != b->kind) return 0;
    if (a->kind == RESULT_ALIAS) return a->path == b->path;
    if (a->kind != RESULT_LITERAL) return 1;
    if (!x || !y || x->kind != y->kind) return 0;
    switch (x->kind) {
    case TKC_ENUMBER: return AS(tkc_ENumber, x)->n == AS(tkc_ENumber, y)->n;
    case TKC_EINTEGER: return AS(tkc_EInteger, x)->i == AS(tkc_EInteger, y)->i;
    case TKC_ESTRING: {
        const tkc_Name *xs = AS(tkc_EString, x)->s, *ys = AS(tkc_EString, y)->s;
        return xs->len == ys->len && !memcmp(xs->data, ys->data, xs->len);
    }
    default: return 1; /* nil and Boolean literals */
    }
}

static SummaryValue joinvalue(SummaryValue a, SummaryValue b)
{
    if (a.kind == RESULT_PENDING) return b;
    if (b.kind == RESULT_PENDING) return a;
    if (!samevalue(&a, &b)) return valuekind(RESULT_UNKNOWN);
    a.unresolved |= b.unresolved;
    return a;
}

static int returnpathknown(K *k, Summary *s, EffectPath *path)
{
    const EffectPath *part;
    Ty *type;
    if (!path || !path->depth) return 1;
    for (part = path; part; part = part->parent) {
        kwork(k, KWORK_AST, 1);
        if (part->kind == KEY_WILD || part->kind == KEY_TAIL) return 0;
        type = pathtype(k, s, (EffectPath *)(void *)part, NULL);
        if (!type || tmaynil(k, type)) return 0;
        type = tresolve(k, type);
        if (type->k != K_CLASS && type->k != K_TABLE) return 0;
    }
    return 1;
}

/* This is a value relation, not a proof that a call returns or terminates.
   try? and await are deliberately not stripped: they can change the value. */
static SummaryValue valueof(K *k, Summary *s, Binding *bindings, uint32_t n,
                             const tkc_Node *node, EffectPath *path, SummaryEdge **fromcall)
{
    const tkc_Node *e = unparen(k, node);
    SummaryValue value = valuekind(RESULT_UNKNOWN);
    SummaryEdge *edge;
    *fromcall = NULL;
    while (e && e->kind == TKC_EUNARY && (e->op == TKC_UTRY || e->op == TKC_UFORCE)) {
        kwork(k, KWORK_AST, 1);
        e = unparen(k, AS(tkc_EUnary, e)->e);
    }
    if (!e) return value;
    if (e->kind == TKC_ECALL) {
        kwork(k, KWORK_DEPENDENCY, 1);
        edge = (SummaryEdge *)pget(&k->summarycalls, e);
        if (edge && edge->constructor) return valuekind(RESULT_FRESH);
        if (edge && !edge->dependencyonly && !edge->taskusage) {
            *fromcall = edge;
            return valuekind(RESULT_PENDING);
        }
        return value;
    }
    if (e->kind == TKC_ENAME && e->res != TKC_RGLOBAL) {
        const tkc_Local *local = AS(tkc_EName, e)->local;
        Binding *b = binding(k, bindings, n, local);
        if (b) { *fromcall = b->fromcall; return b->value; }
        if (local && (local->flags & TKC_LF_CONST)) e = local->value.konst;
    }
    if (!e || (e->flags & TKC_NF_CASEVAL)) return value;
    switch (e->kind) {
    case TKC_ENIL: case TKC_ETRUE: case TKC_EFALSE:
    case TKC_ENUMBER: case TKC_EINTEGER: case TKC_ESTRING:
        value.kind = RESULT_LITERAL;
        value.literal = e;
        break;
    case TKC_ETABLE: case TKC_EARRAY: case TKC_EOBJ: case TKC_EFUNC:
        value.kind = RESULT_FRESH;
        break;
    default:
        path = resolvepath(k, s, bindings, n, path ? path : keffectpath(k, s, e));
        if (path) {
            value.kind = RESULT_ALIAS;
            value.path = path;
            /* Until ordinary field dispatch and path mutation are resolved,
               retaining a symbolic field path is not an alias proof. */
            value.unresolved = path->depth != 0 ||
                ((path->rootkind == ROOT_CAPTURE || path->rootkind == ROOT_MODULE) &&
                 (path->root->flags & TKC_LF_ASSIGNED));
        }
        break;
    }
    value.file = s->file;
    return value;
}

/* Sufficient normal-exit coverage, independent of termination or predicates.
   A final return/throw, two exiting branches or exiting protected bodies and
   handlers exclude implicit nil. Loops and switches without a default remain
   conservative until shared coverage/flow is connected. */
static int nofallthrough(K *k, const tkc_Node *node, unsigned depth)
{
    uint32_t i;
    if (!node) return 0;
    kwork(k, KWORK_AST, 1);
    if (depth >= TKC_MAXDEPTH) kabort(k, TKT_OP_WORK);
    switch (node->kind) {
    case TKC_SRETURN: case TKC_STHROW: return 1;
    case TKC_SBLOCK: {
        const tkc_EList *body = AS(tkc_EList, node);
        for (i = 0; i < body->n; i++)
            if (nofallthrough(k, body->items[i], depth + 1)) return 1;
        return 0;
    }
    case TKC_SIF: {
        const tkc_SIf *branch = AS(tkc_SIf, node);
        return nofallthrough(k, branch->body, depth + 1) && nofallthrough(k, branch->orelse, depth + 1);
    }
    case TKC_SDO: {
        const tkc_SDo *block = AS(tkc_SDo, node);
        if (!nofallthrough(k, block->body, depth + 1)) return 0;
        for (i = 0; i < block->ncatch; i++)
            if (!nofallthrough(k, block->catches[i].body, depth + 1)) return 0;
        return 1;
    }
    case TKC_SSWITCH: {
        const tkc_SSwitch *sw = AS(tkc_SSwitch, node);
        if (!nofallthrough(k, sw->dflt, depth + 1)) return 0;
        for (i = 0; i < sw->ncase; i++)
            if (!nofallthrough(k, sw->cases[i].body, depth + 1)) return 0;
        return 1;
    }
    default: return 0;
    }
}

static SummaryWrite *savedreference(K *k, Summary *s, EffectPath *path, uint32_t order,
                                     SummaryOrder *suborder, SummaryWrite *parent)
{
    SummaryWrite *saved;
    for (saved = s->snapshots; saved; saved = saved->next) {
        kwork(k, KWORK_AST, 1);
        if (saved->snapshot == path && saved->snapshotorder == order &&
            saved->snapshotsuborder == suborder && saved->snapshotparent == parent) return saved;
    }
    ktouchfile(k, s->file, s);
    saved = KNEW(k, SummaryWrite);
    saved->snapshot = saved->path = path;
    saved->snapshotorder = order;
    saved->snapshotsuborder = suborder;
    saved->snapshotparent = parent;
    saved->prefix = 1;
    saved->next = s->snapshots;
    s->snapshots = saved;
    return saved;
}

static int addwrite(K *k, Summary *s, EffectPath *path, File *file, const Effect *origin, unsigned context, int prefix, uint32_t order, EffectPath *snapshot, uint32_t snapshotorder,
                    SummaryOrder *suborder, SummaryOrder *snapshotsuborder, SummaryWrite *snapshotparent, EffectPath *valuepath)
{
    SummaryWrite *w;
    if (!path) {
        unsigned before = s->effects;
        s->effects |= SUMMARY_UNKNOWN_WRITE;
        return before != s->effects;
    }
    if (path->rootkind == ROOT_LOCAL) return 0;
    for (w = s->writes; w; w = w->next) {
        kwork(k, KWORK_AST, 1);
        if (w->path == path && w->origin == origin && w->file == file && w->context == context && w->order == order &&
            w->snapshot == snapshot && w->snapshotorder == snapshotorder &&
            w->suborder == suborder && w->snapshotsuborder == snapshotsuborder && w->snapshotparent == snapshotparent && w->valuepath == valuepath) {
            int changed = prefix && !w->prefix;
            w->prefix |= prefix != 0;
            return changed;
        }
    }
    w = KNEW(k, SummaryWrite);
    w->path = path;
    w->valuepath = valuepath;
    w->file = file;
    w->origin = origin;
    w->context = (uint8_t)context;
    w->prefix = prefix != 0;
    w->order = order;
    w->snapshot = snapshot;
    w->snapshotorder = snapshotorder;
    w->suborder = suborder;
    w->snapshotsuborder = snapshotsuborder;
    w->snapshotparent = snapshotparent;
    w->next = s->writes;
    s->writes = w;
    s->events = NULL;
    s->nwrite++;
    return 1;
}

/* Interned suffixes preserve nested call order without encoding it in a
   machine-sized integer. Recursive components collapse their internal order
   instead of growing an unbounded sequence. */
SummaryOrder *korderpart(K *k, Summary *s, uint32_t order, SummaryOrder *tail)
{
    SummaryOrder *part;
    File *saved;
    for (part = s->orders; part; part = part->next) {
        kwork(k, KWORK_AST, 1);
        if (part->order == order && part->tail == tail) return part;
    }
    ktouchfile(k, s->file, s);
    saved = k->cur;
    k->cur = s->file;
    part = KNEW(k, SummaryOrder);
    part->order = order;
    part->tail = tail;
    part->next = s->orders;
    s->orders = part;
    k->cur = saved;
    return part;
}

SummaryOrder *korderconcat(K *k, Summary *s, SummaryOrder *prefix, SummaryOrder *tail)
{
    SummaryOrder *part, **parts;
    size_t n = 0, i;
    if (!prefix) return tail;
    for (part = prefix; part; part = part->tail) { kwork(k, KWORK_AST, 1); n++; }
    if (n > SIZE_MAX / sizeof *parts) kabort(k, TKT_OP_WORK);
    parts = (SummaryOrder **)kalloc(k, n * sizeof *parts);
    for (part = prefix, i = 0; part; part = part->tail) {
        kwork(k, KWORK_AST, 1); parts[i++] = part;
    }
    while (i) { kwork(k, KWORK_AST, 1); tail = korderpart(k, s, parts[--i]->order, tail); }
    kfree(k, parts);
    return tail;
}

int kcompareevents(K *k, const SummaryEvent *a, const SummaryEvent *b)
{
    uint32_t x = a->snapshot ? a->write->snapshotorder : a->write->order;
    uint32_t y = b->snapshot ? b->write->snapshotorder : b->write->order;
    const SummaryOrder *xs = a->snapshot ? a->write->snapshotsuborder : a->write->suborder;
    const SummaryOrder *ys = b->snapshot ? b->write->snapshotsuborder : b->write->suborder;
    for (;;) {
        kwork(k, KWORK_AST, 1);
        if (x != y) return x < y ? -1 : 1;
        if (!xs || !ys) {
            if (xs != ys) return xs ? 1 : -1;
            return (int)b->snapshot - (int)a->snapshot;
        }
        x = xs->order; y = ys->order;
        xs = xs->tail; ys = ys->tail;
    }
}

/* Cache a single event timeline for writes and saved-reference reads. The
   bottom-up merge sort is iterative, stable and charged to existing budgets. */
SummaryEvent *ksummaryevents(K *k, Summary *s)
{
    File *saved = k->cur;
    SummaryWrite *write;
    SummaryEvent *events, *scratch, *source, *target;
    uint32_t count = 0, index = 0, i;
    size_t width, left;
    if (s->events || !s->nwrite) return s->events;
    ktouchfile(k, s->file, s);
    k->cur = s->file;
    for (write = s->writes; write; write = write->next) {
        kwork(k, KWORK_AST, 1);
        if (write->order >= s->neffect || (write->snapshot && write->snapshotorder >= s->neffect))
            kabort(k, TKT_OP_INVARIANT);
        if (count > UINT32_MAX - 2) kabort(k, TKT_OP_WORK);
        count += 1 + (write->snapshot != NULL);
        {
            const SummaryWrite *parent;
            for (parent = write->snapshotparent; parent; parent = parent->snapshotparent) {
                kwork(k, KWORK_AST, 1);
                if (count == UINT32_MAX) kabort(k, TKT_OP_WORK);
                count++;
            }
        }
    }
    if (count && sizeof *events > SIZE_MAX / (size_t)count) kabort(k, TKT_OP_WORK);
    events = (SummaryEvent *)karena(k, (size_t)count * sizeof *events);
    scratch = (SummaryEvent *)kalloc(k, (size_t)count * sizeof *scratch);
    for (write = s->writes, i = 0; write; write = write->next, index++) {
        SummaryEvent event;
        kwork(k, KWORK_AST, 1);
        event.write = write; event.index = index; event.snapshot = 0;
        events[i++] = event;
        if (write->snapshot) {
            SummaryWrite *parent;
            event.snapshot = 1;
            events[i++] = event;
            for (parent = write->snapshotparent; parent; parent = parent->snapshotparent) {
                kwork(k, KWORK_AST, 1);
                event.write = parent;
                events[i++] = event;
            }
        }
    }
    if (index != s->nwrite || i != count) kabort(k, TKT_OP_INVARIANT);
    source = events; target = scratch;
    for (width = 1; width < count; width *= 2) {
        for (left = 0; left < count; left += width * 2) {
            size_t middle = left + width < count ? left + width : count;
            size_t end = middle + width < count ? middle + width : count;
            size_t a = left, b = middle, out = left;
            while (a < middle || b < end) {
                kwork(k, KWORK_AST, 1);
                target[out++] = b == end || (a < middle && kcompareevents(k, &source[a], &source[b]) <= 0)
                              ? source[a++] : source[b++];
            }
        }
        { SummaryEvent *swap = source; source = target; target = swap; }
    }
    if (source != events) {
        kwork(k, KWORK_AST, count);
        memcpy(events, source, (size_t)count * sizeof *events);
    }
    kfree(k, scratch);
    s->events = events;
    s->nevent = count;
    k->cur = saved;
    return events;
}

static int addcallback(K *k, Summary *s, EffectPath *path, File *file, const Effect *origin, unsigned usage)
{
    SummaryCallback *c;
    if (!path || path->rootkind == ROOT_LOCAL) return 0;
    for (c = s->callbacks; c; c = c->next) {
        kwork(k, KWORK_AST, 1);
        if (c->path == path && c->origin == origin && c->file == file) {
            unsigned before = c->usage;
            c->usage |= usage;
            return before != c->usage;
        }
    }
    c = KNEW(k, SummaryCallback);
    c->path = path;
    c->file = file;
    c->origin = origin;
    c->usage = (uint8_t)usage;
    c->next = s->callbacks;
    s->callbacks = c;
    return 1;
}

static SummaryInput invocationinput(K *k, Summary *s, Binding *bindings, uint32_t n,
                                    const Effect *call, const tkc_Node *actual, EffectPath **path)
{
    SummaryInput input;
    EffectPath *raw = keffectpath(k, s, actual);
    Binding *source = raw ? binding(k, bindings, n, raw->root) : NULL;
    memset(&input, 0, sizeof input);
    if (source && source->snapshot && !raw->depth) {
        input.snapshot = source->snapshot;
        input.order = source->snapshotorder;
        input.snapshotparent = source->snapshotparent;
    } else if (*path && (*path)->depth && returnpathknown(k, s, *path)) {
        const Effect *read;
        const tkc_Node *expression = unparen(k, actual);
        input.snapshot = *path;
        input.order = call->order;
        if (source && source->snapshot)
            input.snapshotparent = savedreference(k, s, source->snapshot, source->snapshotorder,
                                                   NULL, source->snapshotparent);
        for (read = s->first; read && read->order < call->order; read = read->next) {
            kwork(k, KWORK_AST, 1);
            if (read->node == expression && read->kind == EFFECT_DISPATCH) { input.order = read->order; break; }
        }
    } else if (source && source->snapshot) {
        *path = NULL;
        s->effects |= SUMMARY_UNKNOWN_WRITE;
    }
    return input;
}

static int addinvocation(K *k, Summary *s, EffectPath *callback, EffectPath **arguments, SummaryInput *inputs,
                          uint32_t n, File *file, const Effect *origin, unsigned usage, unsigned context,
                          uint32_t order, SummaryOrder *suborder)
{
    SummaryInvocation *invocation;
    uint32_t i;
    if (!callback || callback->rootkind == ROOT_LOCAL) return 0;
    for (invocation = s->invocations; invocation; invocation = invocation->next) {
        kwork(k, KWORK_AST, 1);
        if (invocation->callback != callback || invocation->nargument != n || invocation->file != file ||
            invocation->origin != origin || invocation->context != context ||
            invocation->order != order || invocation->suborder != suborder) continue;
        for (i = 0; i < n; i++) {
            const SummaryInput *a = invocation->inputs ? &invocation->inputs[i] : NULL;
            const SummaryInput *b = inputs ? &inputs[i] : NULL;
            kwork(k, KWORK_AST, 1);
            if (invocation->arguments[i] != arguments[i]) break;
            if ((a ? a->snapshot : NULL) != (b ? b->snapshot : NULL)) break;
            if (a && a->snapshot && (a->order != b->order || a->suborder != b->suborder ||
                a->snapshotparent != b->snapshotparent)) break;
        }
        if (i == n) {
            unsigned before = invocation->usage;
            invocation->usage |= usage;
            return before != invocation->usage;
        }
    }
    invocation = KNEW(k, SummaryInvocation);
    invocation->callback = callback;
    invocation->nargument = n;
    invocation->arguments = (EffectPath **)karena(k, n * sizeof *arguments);
    if (n) memcpy(invocation->arguments, arguments, n * sizeof *arguments);
    if (inputs && n) {
        invocation->inputs = (SummaryInput *)karena(k, n * sizeof *inputs);
        memcpy(invocation->inputs, inputs, n * sizeof *inputs);
    }
    invocation->file = file;
    invocation->origin = origin;
    invocation->order = order;
    invocation->suborder = suborder;
    invocation->usage = (uint8_t)usage;
    invocation->context = (uint8_t)context;
    invocation->next = s->invocations;
    s->invocations = invocation;
    return 1;
}

static void captureinput(K *k, SummaryEdge *edge, uint32_t index, const Binding *binding)
{
    if (!binding || !binding->snapshot || (binding->local->flags & TKC_LF_ASSIGNED)) return;
    if (!edge->captureinputs)
        edge->captureinputs = (SummaryInput *)karena(k, edge->ncapture * sizeof *edge->captureinputs);
    edge->captureinputs[index].snapshot = binding->snapshot;
    edge->captureinputs[index].order = binding->snapshotorder;
    edge->captureinputs[index].snapshotparent = binding->snapshotparent;
}

static SummaryEdge *bodydependency(K *k, Summary *s, const tkc_Func *function, File *file, const Effect *origin,
                                   Binding *bindings, uint32_t n)
{
    SummaryEdge *edge;
    Summary *body;
    uint32_t i;
    if (!function) return NULL;
    body = (Summary *)pget(&k->summaries, function);
    if (!body) body = ksummary(k, file, function);
    for (edge = s->edges; edge; edge = edge->next) {
        kwork(k, KWORK_DEPENDENCY, 1);
        if (edge->dependencyonly && edge->callee == body && edge->call == origin) return edge;
    }
    edge = KNEW(k, SummaryEdge);
    edge->callee = body;
    edge->call = origin;
    edge->dependencyonly = 1;
    edge->ncapture = function->nupvals;
    edge->captures = (EffectPath **)karena(k, edge->ncapture * sizeof *edge->captures);
    edge->capturecalls = (SummaryEdge **)karena(k, edge->ncapture * sizeof *edge->capturecalls);
    for (i = 0; i < edge->ncapture; i++) {
        const tkc_Local *local = function->upvals[i];
        Binding *captured = binding(k, bindings, n, local);
        captureinput(k, edge, i, captured);
        edge->captures[i] = resolvepath(k, s, bindings, n, rootpath(k, s, local));
        if (!edge->captures[i]) {
            if (captured) edge->capturecalls[i] = captured->fromcall;
        }
    }
    edge->next = s->edges;
    s->edges = edge;
    return edge;
}

/* Recognize standard contracts only after resolving their declaration identity.
   A lexical name, even one spelled Task, never selects this table. */
enum { TASK_NONE, TASK_QUEUE, TASK_DELAY, TASK_SPAWN, TASK_WAIT, TASK_SUSPEND };

static int taskcontract(K *k, const tkc_Node *node)
{
    const tkc_Node *base = unparen(k, node);
    Field *binding, *standard;
    Ty *type;
    Atom *member = NULL;
    if (!k->std || !k->globals || !base) return TASK_NONE;
    if (base->kind == TKC_EFIELD) {
        member = natom(k, AS(tkc_EField, base)->name);
        base = unparen(k, AS(tkc_EField, base)->obj);
    }
    if (!base || base->kind != TKC_ENAME || base->res != TKC_RGLOBAL) return TASK_NONE;
    binding = sfield(k->globals, natom(k, AS(tkc_EName, base)->name));
    if (!binding || binding->file != k->std || binding->acc != ACC_LET) return TASK_NONE;
    standard = sfield(k->globals, atom(k, "Task", 4));
    if (binding != standard) return TASK_NONE;
    type = tresolve(k, binding->t);
    if (type->k == K_INTER) {
        Ty *group = type;
        uint32_t i;
        for (i = 0; i < group->u.set.n; i++) {
            Ty *form = tresolve(k, group->u.set.v[i]);
            if (!member && form->k == K_FUNC) return TASK_QUEUE;
            if (member && form->k == K_TABLE) type = form;
        }
    }
    if (!member) return type->k == K_FUNC ? TASK_QUEUE : TASK_NONE;
    if (type->k != K_TABLE) return TASK_NONE;
    binding = sfield(type->u.tab, member);
    if (!binding || binding->t->k != K_FUNC) return TASK_NONE;
    if (!strcmp(member->s, "delay")) return TASK_DELAY;
    if (!strcmp(member->s, "spawn")) return TASK_SPAWN;
    if (!strcmp(member->s, "await")) return TASK_WAIT;
    if (!strcmp(member->s, "sleep") || !strcmp(member->s, "yield")) return TASK_SUSPEND;
    return TASK_NONE;
}

static void prepareedge(K *k, Summary *s, const Effect *e, const tkc_Func *fn,
                        File *calleeFile, const tkc_Node *receiver, const tkc_Node *const *actuals,
                        uint32_t count, Binding *bindings, uint32_t n);

static SummaryEdge *taskhandle(K *k, Binding *bindings, uint32_t n, const tkc_Node *node)
{
    const tkc_Node *value = unparen(k, node);
    SummaryEdge *edge = NULL;
    if (value && value->kind == TKC_ENAME && value->res != TKC_RGLOBAL) {
        Binding *b = binding(k, bindings, n, AS(tkc_EName, value)->local);
        if (b) edge = b->task;
    } else if (value && value->kind == TKC_ECALL) edge = (SummaryEdge *)pget(&k->summarycalls, value);
    if (edge && edge->resulttask) edge = edge->resulttask;
    if (edge && edge->prefixonly && edge->deferred) edge = edge->deferred;
    return edge && edge->dependencyonly && edge->taskusage ? edge : NULL;
}

static void preparewait(K *k, Summary *s, const Effect *e, SummaryEdge *task)
{
    SummaryEdge *edge;
    if (!task) return;
    for (edge = (SummaryEdge *)pget(&k->summarycalls, e->node); edge; edge = edge->completion) {
        kwork(k, KWORK_DEPENDENCY, 1);
        if (edge->deferred == task && !edge->prefixonly) return;
    }
    edge = KNEW(k, SummaryEdge);
    *edge = *task;
    edge->call = e;
    edge->dependencyonly = 0;
    edge->taskstate = 0;
    edge->deferred = task;
    edge->next = s->edges;
    s->edges = edge;
    edge->completion = NULL;
    {
        SummaryEdge *prior = (SummaryEdge *)pget(&k->summarycalls, e->node);
        if (prior) {
            while (prior->completion) {
                kwork(k, KWORK_DEPENDENCY, 1);
                prior = prior->completion;
            }
            prior->completion = edge;
        } else pset(k, &k->summarycalls, e->node, edge);
    }
}

/* Only schedules already encountered in this body are eligible. Conditional
   completion loses definite pending state and stays a gradual limitation. */
static void prepareconcurrent(K *k, Summary *s, const Effect *e)
{
    SummaryEdge *task, *next;
    for (task = s->edges; task; task = next) {
        next = task->next;
        kwork(k, KWORK_DEPENDENCY, 1);
        if (!task->dependencyonly || !task->taskusage) continue;
        if (task->taskstate == 1) preparewait(k, s, e, task);
        else if (task->taskstate == 2) s->effects |= SUMMARY_UNKNOWN_WRITE;
    }
}

static int storedassignment(K *k, Summary *s, Binding *bindings, uint32_t n, const Effect *effect)
{
    const tkc_Node *object = effect->node->kind == TKC_EFIELD ? AS(tkc_EField, effect->node)->obj : NULL;
    Ty *type = object ? sourcetype(k, s, bindings, n, object) : NULL;
    Mem *member = NULL;
    if (type) {
        type = tresolve(k, tnonnil(k, type));
        if (type->k == K_CLASS)
            member = cmember(k, type->u.cls.c, natom(k, AS(tkc_EField, effect->node)->name), 0);
    }
    return member && member->kind == M_PROP;
}

/* If spawn returns, a body with no possible suspension has completed, even
   when its stored result is an error. Fixed callees are visited iteratively;
   dynamic calls and implicit dispatch remain unresolved. */
static int directtaskcomplete(K *k, Summary *body)
{
    File *saved = k->cur;
    Summary **pending;
    uint32_t n = 1, cap = 8, i, j;
    int complete = 1;
    if (body->completionproof) return body->completionproof == 1;
    pending = (Summary **)kalloc(k, 8 * sizeof *pending);
    pending[0] = body;
    for (i = 0; i < n && complete; i++) {
        const Effect *effect;
        Summary *current = pending[i];
        k->cur = current->file;
        if (current->completionproof == 1) continue;
        if (current->completionproof == 2) { complete = 0; break; }
        if (current->bodyunknown) { complete = 0; break; }
        for (effect = current->first; effect && complete; effect = effect->next) {
            kwork(k, KWORK_AST, 1);
            switch (effect->kind) {
            case EFFECT_BIND: case EFFECT_RETURN: case EFFECT_THROW: break;
            case EFFECT_WRITE:
                if (!storedassignment(k, current, NULL, 0, effect)) complete = 0;
                break;
            case EFFECT_CALL: {
                const tkc_ECall *call = AS(tkc_ECall, effect->node);
                const tkc_Func *function = sourcefunc(k, call->fn);
                File *file = current->file;
                Summary *callee;
                if (!function) function = importfunction(k, current, NULL, 0, call->fn, &file);
                if (!function) { complete = 0; break; }
                callee = (Summary *)pget(&k->summaries, function);
                if (!callee) callee = ksummary(k, file, function);
                if (!current->solved) {
                    ktouchfile(k, current->file, current);
                    (void)bodydependency(k, current, function, callee->file, effect, NULL, 0);
                }
                for (j = 0; j < n; j++) {
                    kwork(k, KWORK_DEPENDENCY, 1);
                    if (pending[j] == callee) break;
                }
                if (j != n) break;
                if (n == cap) {
                    cap *= 2;
                    pending = (Summary **)krealloc(k, pending, cap * sizeof *pending);
                }
                pending[n++] = callee;
                break;
            }
            default: complete = 0; break;
            }
        }
    }
    if (complete) for (i = 0; i < n; i++) {
        kwork(k, KWORK_DEPENDENCY, 1);
        ktouchfile(k, pending[i]->file, pending[i]);
        pending[i]->completionproof = 1;
    }
    else {
        ktouchfile(k, body->file, body);
        body->completionproof = 2;
    }
    kfree(k, pending);
    k->cur = saved;
    return complete;
}

static int preparetask(K *k, Summary *s, const Effect *e, Binding *bindings, uint32_t n)
{
    const tkc_ECall *call = AS(tkc_ECall, e->node);
    int contract = taskcontract(k, call->fn);
    uint32_t first, i, count;
    unsigned usage;
    EffectPath *callback, **arguments;
    const tkc_Func *function;
    SummaryEdge *body;
    if (!contract) return 0;
    if (contract == TASK_WAIT || contract == TASK_SUSPEND) {
        s->effects |= SUMMARY_SUSPENDS | SUMMARY_UNKNOWN_WRITE;
        if (contract == TASK_WAIT) {
            int suspends = 0;
            if (!(e->context & EFFECT_PROTECTED)) s->effects |= SUMMARY_THROWS;
            for (i = 0; i < call->n; i++) {
                SummaryEdge *task = taskhandle(k, bindings, n, call->args[i]);
                kwork(k, KWORK_DEPENDENCY, 1);
                if (!task || task->taskstate) suspends = 1;
            }
            if (suspends) prepareconcurrent(k, s, e);
            for (i = 0; i < call->n; i++) {
                SummaryEdge *task = taskhandle(k, bindings, n, call->args[i]);
                kwork(k, KWORK_DEPENDENCY, 1);
                if (task && task->taskstate) {
                    if (task->taskstate == 1) preparewait(k, s, e, task);
                    task->taskstate = e->context & EFFECT_CONDITIONAL ? 2 : 0;
                }
            }
        } else prepareconcurrent(k, s, e);
        return 1;
    }
    first = contract == TASK_DELAY ? 1 : 0;
    if (call->n <= first) { s->effects |= SUMMARY_UNKNOWN_CALL; return 1; }
    usage = CALLBACK_DEFERRED | (contract == TASK_SPAWN ? CALLBACK_IMMEDIATE : 0);
    if (contract == TASK_SPAWN) s->effects |= SUMMARY_UNKNOWN_WRITE;
    count = call->n - first - 1;
    arguments = (EffectPath **)kalloc(k, (count ? count : 1) * sizeof *arguments);
    for (i = 0; i < count; i++) {
        kwork(k, KWORK_AST, 1);
        arguments[i] = resolvepath(k, s, bindings, n, keffectpath(k, s, call->args[first + 1 + i]));
    }
    callback = resolvepath(k, s, bindings, n, keffectpath(k, s, call->args[first]));
    addcallback(k, s, callback, s->file, e, usage);
    addinvocation(k, s, callback, arguments, NULL, count, s->file, e, usage, e->context | EFFECT_DEFERRED, e->order, NULL);
    function = resolvefunction(k, bindings, n, call->args[first]);
    {
        File *bodyfile = s->file;
        Summary *known = function ? (Summary *)pget(&k->summaries, function) : NULL;
        if (known) bodyfile = known->file;
        if (!function) function = importfunction(k, s, bindings, n, call->args[first], &bodyfile);
        if (function) {
            const tkc_Node **actuals = (const tkc_Node **)kalloc(k, (count ? count : 1) * sizeof *actuals);
            for (i = 0; i < count; i++) actuals[i] = call->args[first + 1 + i];
            prepareedge(k, s, e, function, bodyfile, NULL, actuals, count, bindings, n);
            kfree(k, actuals);
            body = (SummaryEdge *)pget(&k->summarycalls, e->node);
            body->dependencyonly = 1;
            body->taskusage = (uint8_t)usage;
            body->taskstate = 1;
            if (contract == TASK_SPAWN) {
                SummaryEdge *immediate = KNEW(k, SummaryEdge);
                if (directtaskcomplete(k, body->callee)) body->taskstate = 0;
                *immediate = *body;
                immediate->dependencyonly = 0;
                immediate->prefixonly = 1;
                immediate->deferred = body;
                immediate->next = s->edges;
                s->edges = immediate;
                pset(k, &k->summarycalls, e->node, immediate);
            }
        }
    }
    kfree(k, arguments);
    return 1;
}

static void prepareedge(K *k, Summary *s, const Effect *e, const tkc_Func *fn,
                        File *calleeFile, const tkc_Node *receiver, const tkc_Node *const *actuals,
                        uint32_t count, Binding *bindings, uint32_t n)
{
    uint32_t i;
    SummaryEdge *edge = KNEW(k, SummaryEdge);
    edge->callee = ksummary(k, calleeFile, fn);
    edge->call = e;
    edge->receiver = receiver;
    edge->nargument = count;
    edge->actuals = (const tkc_Node **)karena(k, count * sizeof *edge->actuals);
    if (count) memcpy(edge->actuals, actuals, count * sizeof *actuals);
    edge->arguments = (EffectPath **)karena(k, edge->nargument * sizeof *edge->arguments);
    edge->argumentcalls = (SummaryEdge **)karena(k, edge->nargument * sizeof *edge->argumentcalls);
    edge->argumentfunctions = (const tkc_Func **)karena(k, edge->nargument * sizeof *edge->argumentfunctions);
    edge->argumentbodies = (SummaryEdge **)karena(k, edge->nargument * sizeof *edge->argumentbodies);
    for (i = 0; i < edge->nargument; i++) {
        const tkc_Node *actual = actuals[i];
        EffectPath *argument = keffectpath(k, s, actual);
        SummaryInput input;
        File *argumentfile = s->file;
        edge->argumentfunctions[i] = resolvefunction(k, bindings, n, actual);
        if (!edge->argumentfunctions[i])
            edge->argumentfunctions[i] = importfunction(k, s, bindings, n, actual, &argumentfile);
        edge->argumentbodies[i] = bodydependency(k, s, edge->argumentfunctions[i], argumentfile, e, bindings, n);
        edge->arguments[i] = resolvepath(k, s, bindings, n, argument);
        input = invocationinput(k, s, bindings, n, e, actual, &edge->arguments[i]);
        if (input.snapshot) {
            if (!edge->argumentinputs)
                edge->argumentinputs = (SummaryInput *)karena(k, edge->nargument * sizeof *edge->argumentinputs);
            edge->argumentinputs[i] = input;
        }
        if (!edge->arguments[i])
            (void)valueof(k, s, bindings, n, actual, argument, &edge->argumentcalls[i]);
    }
    edge->ncapture = fn->nupvals;
    edge->captures = (EffectPath **)karena(k, fn->nupvals * sizeof *edge->captures);
    edge->capturecalls = (SummaryEdge **)karena(k, fn->nupvals * sizeof *edge->capturecalls);
    edge->capturefunctions = (const tkc_Func **)karena(k, fn->nupvals * sizeof *edge->capturefunctions);
    edge->capturebodies = (SummaryEdge **)karena(k, fn->nupvals * sizeof *edge->capturebodies);
    for (i = 0; i < fn->nupvals; i++) {
        Binding *captured = binding(k, bindings, n, fn->upvals[i]);
        captureinput(k, edge, i, captured);
        edge->capturefunctions[i] = captured ? captured->function :
            ((fn->upvals[i]->flags & (TKC_LF_FUNC | TKC_LF_ASSIGNED)) == TKC_LF_FUNC ? fn->upvals[i]->decl : NULL);
        edge->capturebodies[i] = bodydependency(k, s, edge->capturefunctions[i], captured ? s->file : calleeFile, e, bindings, n);
        edge->captures[i] = resolvepath(k, s, bindings, n, rootpath(k, s, fn->upvals[i]));
        if (!edge->captures[i]) {
            if (captured) edge->capturecalls[i] = captured->fromcall;
        }
    }
    edge->next = s->edges;
    s->edges = edge;
    {
        SummaryEdge *existing = (SummaryEdge *)pget(&k->summarycalls, e->node);
        if (existing && existing->defaults) edge->initializers = existing;
        edge->issetter = e->kind == EFFECT_WRITE;
        if (edge->issetter && existing && !existing->issetter) existing->setter = edge;
        else {
            if (existing && existing->issetter && !edge->issetter) edge->setter = existing;
            pset(k, &k->summarycalls, e->node, edge);
        }
    }
}

static int preparesubscript(K *k, Summary *s, const Effect *e, Binding *bindings, uint32_t n)
{
    const tkc_Node *actuals[3];
    Atom *key = NULL;
    Ty *type;
    Class *owner = NULL;
    File *file = NULL;
    const tkc_Func *function;
    uint32_t i;
    int write = e->kind == EFFECT_WRITE;
    if (e->node->kind == TKC_EFIELD) {
        const tkc_EField *field = AS(tkc_EField, e->node);
        actuals[0] = field->obj; actuals[1] = NULL;
        key = natom(k, field->name);
    } else if (e->node->kind == TKC_EINDEX) {
        const tkc_EIndex *index = AS(tkc_EIndex, e->node);
        const tkc_Node *literal = unparen(k, index->key);
        actuals[0] = index->obj; actuals[1] = index->key;
        if (literal && literal->kind == TKC_ESTRING) key = natom(k, AS(tkc_EString, literal)->s);
    } else return 0;
    type = sourcetype(k, s, bindings, n, actuals[0]);
    if (!type) return 0;
    type = tresolve(k, tnonnil(k, type));
    if (type->k != K_CLASS) return 0;
    if (key) {
        Mem *member = cmember(k, type->u.cls.c, key, 0);
        if (!member) member = cmember(k, type->u.cls.c, key, 1);
        if (member && (write ? member->kind == M_PROP :
                       member->kind != M_PROP || !tmaynil(k, member->t))) return 0;
    }
    function = ksubscript(k, type->u.cls.c, write, &file, &owner);
    if (!function || !file || file->isdefs) return 0;
    (void)sigof(k, file, function, owner);
    actuals[2] = (e->context & EFFECT_COMPOUND) ? NULL : e->value;
    prepareedge(k, s, e, function, file, NULL, actuals, write ? 3 : 2, bindings, n);
    for (i = 0; i < n; i++) {
        const tkc_Local *local = bindings[i].local;
        if ((local->flags & (TKC_LF_CAPTURED | TKC_LF_ASSIGNED)) == (TKC_LF_CAPTURED | TKC_LF_ASSIGNED)) {
            bindings[i].path = NULL; bindings[i].function = NULL; bindings[i].type = NULL;
            bindings[i].value = valuekind(RESULT_UNKNOWN);
            bindings[i].fromcall = NULL; bindings[i].task = NULL;
        }
    }
    return 1;
}

static int prepareoperator(K *k, Summary *s, const Effect *e, Binding *bindings, uint32_t n)
{
    static const char *const names[] = {NULL, "__add", "__sub", "__mul", "__div", "__idiv", "__mod", "__pow", "__concat", "__eq", "__eq", "__lt", "__le", "__lt", "__le"};
    const char *name;
    const tkc_Node *actuals[2];
    Ty *types[2];
    Mem *member;
    uint32_t i, count;
    int arithmetic, comparison = 0, reversed = 0;
    if (e->node->kind == TKC_EBINARY && e->node->op >= TKC_BADD && e->node->op <= TKC_BGE) {
        const tkc_EBinary *binary = AS(tkc_EBinary, e->node);
        actuals[0] = binary->l; actuals[1] = binary->r;
        count = 2;
        name = names[e->node->op];
        arithmetic = e->node->op <= TKC_BPOW;
        comparison = e->node->op >= TKC_BEQ;
        reversed = e->node->op == TKC_BGT || e->node->op == TKC_BGE;
    } else if (e->node->kind == TKC_SASSIGN && e->node->op >= TKC_BADD && e->node->op <= TKC_BCONCAT) {
        const tkc_SAssign *assignment = AS(tkc_SAssign, e->node);
        if (assignment->nt != 1 || assignment->nv != 1) return 0;
        actuals[0] = assignment->targets[0]; actuals[1] = assignment->vals[0];
        count = 2;
        name = names[e->node->op];
        arithmetic = e->node->op != TKC_BCONCAT;
    } else if (e->node->kind == TKC_EUNARY && (e->node->op == TKC_UNEG || e->node->op == TKC_ULEN)) {
        actuals[0] = AS(tkc_EUnary, e->node)->e;
        count = 1;
        name = e->node->op == TKC_UNEG ? "__unm" : "__len";
        arithmetic = 0;
    } else return 0;
    for (i = 0; i < count; i++) {
        types[i] = sourcetype(k, s, bindings, n, actuals[i]);
        if (!types[i]) return 0;
        types[i] = tresolve(k, types[i]);
        switch (types[i]->k) {
        case K_CLASS: case K_NUMBER: case K_INT: case K_STRING: case K_BOOL: case K_NIL: case K_VECTOR: break;
        default: return 0;
        }
    }
    if (comparison) {
        Mem *other;
        if (types[0]->k != K_CLASS || types[1]->k != K_CLASS) return 0;
        if (e->node->op == TKC_BEQ || e->node->op == TKC_BNE) {
            EffectPath *left = resolvepath(k, s, bindings, n, keffectpath(k, s, actuals[0]));
            EffectPath *right = resolvepath(k, s, bindings, n, keffectpath(k, s, actuals[1]));
            if (left && left == right && !left->depth) return 1;
        }
        member = kmetamember(k, types[0], name);
        other = kmetamember(k, types[1], name);
        if (!member || !other || !member->m || !other->m || !member->m->f || member->m->f != other->m->f) {
            if (e->node->op != TKC_BLE && e->node->op != TKC_BGE) return 0;
            member = kmetamember(k, types[0], "__lt");
            other = kmetamember(k, types[1], "__lt");
            if (!member || !other || !member->m || !other->m || !member->m->f || member->m->f != other->m->f) return 0;
            reversed = !reversed;
        }
    } else if (arithmetic) {
        member = kopmember(k, types[0], name, types[0], types[1]);
        if (!member) member = kopmember(k, types[1], name, types[0], types[1]);
    } else {
        member = kmetamember(k, types[0], name);
        if (!member && count == 2) member = kmetamember(k, types[1], name);
    }
    if (!member || !member->m || !member->m->f || !member->file || member->file->isdefs) return 0;
    if (reversed) {
        const tkc_Node *swap = actuals[0];
        actuals[0] = actuals[1]; actuals[1] = swap;
    }
    prepareedge(k, s, e, member->m->f, member->file, NULL, actuals, count, bindings, n);
    if (reversed) ((SummaryEdge *)pget(&k->summarycalls, e->node))->reversed = 1;
    for (i = 0; i < n; i++) {
        const tkc_Local *local = bindings[i].local;
        if ((local->flags & (TKC_LF_CAPTURED | TKC_LF_ASSIGNED)) == (TKC_LF_CAPTURED | TKC_LF_ASSIGNED)) {
            bindings[i].path = NULL; bindings[i].function = NULL; bindings[i].type = NULL;
            bindings[i].value = valuekind(RESULT_UNKNOWN);
            bindings[i].fromcall = NULL; bindings[i].task = NULL;
        }
    }
    return 1;
}

static const tkc_Node *factoryargument(K *k, SummaryEdge *factory, const tkc_Node *node)
{
    const tkc_Node *value = unparen(k, node);
    uint32_t i;
    if (!value || value->kind != TKC_ENAME || value->res == TKC_RGLOBAL) return NULL;
    for (i = 0; i < factory->nargument && i < factory->callee->decl->nparams; i++) {
        const tkc_Local *parameter = factory->callee->decl->params[i].b.local;
        kwork(k, KWORK_AST, 1);
        if (parameter == AS(tkc_EName, value)->local && !(parameter->flags & TKC_LF_ASSIGNED))
            return factory->actuals[i];
    }
    return NULL;
}

static const tkc_ECall *returnedtaskschedule(K *k, Summary *body)
{
    const Effect *effect;
    const tkc_Node *value = NULL;
    const tkc_ECall *schedule;
    int contract;
    if (!nofallthrough(k, body->decl->body, 0)) return NULL;
    for (effect = body->first; effect; effect = effect->next) {
        kwork(k, KWORK_AST, 1);
        if (effect->kind != EFFECT_RETURN) continue;
        if (!effect->value || (value && value != effect->value)) return NULL;
        value = effect->value;
    }
    value = unparen(k, value);
    while (value && value->kind == TKC_ENAME && value->res != TKC_RGLOBAL) {
        const tkc_Local *local = AS(tkc_EName, value)->local;
        const tkc_Node *bound = NULL;
        if (!local || local->func != body->decl || (local->flags & TKC_LF_ASSIGNED)) return NULL;
        for (effect = body->first; effect; effect = effect->next) {
            kwork(k, KWORK_AST, 1);
            if (effect->kind == EFFECT_BIND && effect->path && effect->path->root == local) {
                if (bound || (effect->context & EFFECT_PARALLEL)) return NULL;
                bound = effect->value;
            }
        }
        if (bound == value) return NULL;
        value = unparen(k, bound);
    }
    if (!value || value->kind != TKC_ECALL) return NULL;
    schedule = AS(tkc_ECall, value);
    contract = taskcontract(k, schedule->fn);
    if (contract != TASK_QUEUE && contract != TASK_DELAY) return NULL;
    /* A factory that can suspend or call other code may already have completed
       its handle. Until that ordering is composed, do not call it pending. */
    for (effect = body->first; effect; effect = effect->next) {
        kwork(k, KWORK_AST, 1);
        if (effect->kind == EFFECT_SUSPEND ||
            (effect->kind == EFFECT_DISPATCH && effect->node != unparen(k, schedule->fn)) ||
            (effect->kind == EFFECT_CALL && effect->node != value)) return NULL;
    }
    return schedule;
}

static void preparereturnedtask(K *k, Summary *s, SummaryEdge *factory, Binding *bindings, uint32_t n)
{
    const tkc_ECall *schedule;
    const tkc_Func *function;
    const tkc_Node **actuals;
    File *file = factory->callee->file;
    SummaryEdge *task;
    uint32_t first, count, i, j;
    int contract;
    if (factory->constructor) return;
    if (!factory->callee->taskreturnchecked) {
        const tkc_ECall *candidate = returnedtaskschedule(k, factory->callee);
        ktouchfile(k, factory->callee->file, factory->callee);
        factory->callee->taskschedule = candidate;
        factory->callee->taskreturnchecked = 1;
    }
    schedule = factory->callee->taskschedule;
    if (!schedule) return;
    contract = taskcontract(k, schedule->fn);
    first = contract == TASK_DELAY ? 1 : 0;
    if (schedule->n <= first) return;
    function = sourcefunc(k, schedule->args[first]);
    if (!function) {
        const tkc_Node *callback = factoryargument(k, factory, schedule->args[first]);
        function = resolvefunction(k, bindings, n, callback);
        file = s->file;
        if (!function) function = importfunction(k, s, bindings, n, callback, &file);
    }
    if (!function) return;
    {
        Summary *known = (Summary *)pget(&k->summaries, function);
        if (known) file = known->file;
    }
    count = schedule->n - first - 1;
    actuals = (const tkc_Node **)kalloc(k, (count ? count : 1) * sizeof *actuals);
    for (i = 0; i < count; i++) actuals[i] = factoryargument(k, factory, schedule->args[first + 1 + i]);
    prepareedge(k, s, factory->call, function, file, NULL, actuals, count, bindings, n);
    kfree(k, actuals);
    task = (SummaryEdge *)pget(&k->summarycalls, factory->call->node);
    task->dependencyonly = 1;
    task->taskusage = CALLBACK_DEFERRED;
    task->taskstate = 1;
    for (i = 0; i < task->ncapture; i++) {
        const tkc_Local *local = function->upvals[i];
        if (local->func != factory->callee->decl) continue;
        task->captures[i] = NULL;
        task->capturecalls[i] = NULL;
        if (local->flags & TKC_LF_ASSIGNED) continue;
        for (j = 0; j < factory->nargument && j < factory->callee->decl->nparams; j++) {
            kwork(k, KWORK_AST, 1);
            if (factory->callee->decl->params[j].b.local == local) {
                task->captures[i] = factory->arguments[j];
                task->capturecalls[i] = factory->argumentcalls[j];
                break;
            }
        }
    }
    factory->resulttask = task;
    pset(k, &k->summarycalls, factory->call->node, factory);
}

/* Discover source iterator bodies without treating construction as execution.
   Each return is a possible iterator; unknown returns retain gradual dispatch.
   Only immutable factory inputs have an environment mapping at this stage. */
static void prepareiterators(K *k, Summary *s, SummaryEdge *factory,
                            Binding *bindings, uint32_t n)
{
    const Effect *returned;
    SummaryEdge *tail = factory;
    for (returned = factory->callee->first; returned; returned = returned->next) {
        const tkc_EList *values;
        const tkc_Func *function;
        const tkc_Node *actuals[2] = {NULL, NULL};
        SummaryEdge *edge;
        uint32_t i, j;
        kwork(k, KWORK_AST, 1);
        if (returned->kind != EFFECT_RETURN) continue;
        values = AS(tkc_EList, returned->node);
        if (!values->n) continue;
        function = sourcefunc(k, values->items[0]);
        if (!function) continue;
        if (values->n > 1) {
            const tkc_Node *state = unparen(k, values->items[1]);
            if (state && state->kind == TKC_ENAME && state->res != TKC_RGLOBAL) {
                const tkc_Local *local = AS(tkc_EName, state)->local;
                for (j = 0; j < factory->nargument && j < factory->callee->decl->nparams; j++) {
                    kwork(k, KWORK_AST, 1);
                    if (factory->callee->decl->params[j].b.local == local && !(local->flags & TKC_LF_ASSIGNED))
                        actuals[0] = factory->actuals[j];
                }
            }
        }
        prepareedge(k, s, factory->call, function, factory->callee->file, NULL, actuals, 2, bindings, n);
        edge = (SummaryEdge *)pget(&k->summarycalls, factory->call->node);
        for (i = 0; i < edge->ncapture; i++) {
            const tkc_Local *local = function->upvals[i];
            if (local->func != factory->callee->decl) continue;
            edge->captures[i] = NULL;
            edge->capturecalls[i] = NULL;
            if (local->flags & TKC_LF_ASSIGNED) continue;
            for (j = 0; j < factory->nargument && j < factory->callee->decl->nparams; j++) {
                kwork(k, KWORK_AST, 1);
                if (factory->callee->decl->params[j].b.local == local) {
                    edge->captures[i] = factory->arguments[j];
                    edge->capturecalls[i] = factory->argumentcalls[j];
                    break;
                }
            }
        }
        tail->iteration = edge;
        tail = edge;
    }
    pset(k, &k->summarycalls, factory->call->node, factory);
}

/* A factory executes once; an iterator executes before each body entry.
   Their may-effects share the loop node. Returned iterator environments still
   need a separate relationship, so a resolved factory retains unknown dispatch. */
static int prepareiteration(K *k, Summary *s, const Effect *e, Binding *bindings, uint32_t n)
{
    const tkc_SFor *loop;
    const tkc_Func *function;
    const tkc_Node *actuals[2] = {NULL, NULL};
    File *file = s->file;
    Ty *type;
    uint32_t count = 2, i;
    if (e->node->kind != TKC_SFOR) return 0;
    loop = AS(tkc_SFor, e->node);
    function = resolvefunction(k, bindings, n, loop->a);
    if (!function) {
        Mem *member;
        type = sourcetype(k, s, bindings, n, loop->a);
        if (!type) return 0;
        type = tresolve(k, tnonnil(k, type));
        if (type->k != K_CLASS) return 0;
        member = cmember(k, type->u.cls.c, ATOM(k, "makeIterator"), 0);
        if (!member) member = kmetamember(k, type, "__iter");
        if (!member || !member->m || !member->m->f || !member->file || member->file->isdefs) return 0;
        function = member->m->f;
        file = member->file;
        actuals[0] = loop->a;
        count = 1;
        s->effects |= SUMMARY_UNKNOWN_DISPATCH;
    }
    prepareedge(k, s, e, function, file, NULL, actuals, count, bindings, n);
    if (count == 1) prepareiterators(k, s, (SummaryEdge *)pget(&k->summarycalls, e->node), bindings, n);
    for (i = 0; i < n; i++) {
        const tkc_Local *local = bindings[i].local;
        if ((local->flags & (TKC_LF_CAPTURED | TKC_LF_ASSIGNED)) == (TKC_LF_CAPTURED | TKC_LF_ASSIGNED)) {
            bindings[i].path = NULL; bindings[i].function = NULL; bindings[i].type = NULL;
            bindings[i].value = valuekind(RESULT_UNKNOWN);
            bindings[i].fromcall = NULL; bindings[i].task = NULL;
        }
    }
    return 1;
}

int kaddsummaryeffect(K *k, Summary *s, Atom *name, File *evfile, uint32_t evpos, uint32_t herepos)
{
    uint32_t i;
    File *saved;
    Atom **nv;
    File **nf;
    uint32_t *np, *nh;
    if (!s || !name) return 0;
    for (i = 0; i < s->hosteffects.n; i++)
        if (s->hosteffects.v[i] == name)
            return 0;
    saved = k->cur;
    k->cur = s->file;
    ktouchfile(k, s->file, s);
    nv = (Atom **)karena(k, (s->hosteffects.n + 1) * sizeof(Atom *));
    nf = (File **)karena(k, (s->hosteffects.n + 1) * sizeof(File *));
    np = (uint32_t *)karena(k, (s->hosteffects.n + 1) * sizeof(uint32_t));
    nh = (uint32_t *)karena(k, (s->hosteffects.n + 1) * sizeof(uint32_t));
    if (s->hosteffects.n) {
        if (s->hosteffects.n) {
            memcpy(nv, s->hosteffects.v, s->hosteffects.n * sizeof(Atom *));
            memcpy(nf, s->hosteffectfile, s->hosteffects.n * sizeof(File *));
            memcpy(np, s->hosteffectpos, s->hosteffects.n * sizeof(uint32_t));
            memcpy(nh, s->hosteffecthere, s->hosteffects.n * sizeof(uint32_t));
        }
    }
    nv[s->hosteffects.n] = name;
    nf[s->hosteffects.n] = evfile ? evfile : s->file;
    np[s->hosteffects.n] = evpos;
    nh[s->hosteffects.n] = herepos;
    s->hosteffects.v = nv;
    s->hosteffectfile = nf;
    s->hosteffectpos = np;
    s->hosteffecthere = nh;
    s->hosteffects.n++;
    k->cur = saved;
    return 1;
}

static void prepare(K *k, Summary *s)
{
    Binding *bindings;
    uint32_t n = 0, cap = s->npath + s->decl->nparams + 1, i;
    Effect *e;
    int prefix = 1;
    if (s->prepared) return;
    ktouchfile(k, s->file, s);
    s->preparing = 1;
    bindings = (Binding *)kcalloc(k, cap, sizeof *bindings);
    for (i = 0; i < s->decl->nparams; i++) {
        const tkc_Local *local = s->decl->params[i].b.local;
        if (local) {
            bindings[n].local = local;
            bindings[n].path = rootpath(k, s, local);
            bindings[n].value = valuekind(RESULT_ALIAS);
            bindings[n].value.path = bindings[n].path;
            bindings[n].value.file = s->file;
            n++;
        }
    }
    if (s->declaredthrows) s->effects |= SUMMARY_THROWS;
    if (s->declaredasync) s->effects |= SUMMARY_SUSPENDS;
    if (s->bodyunknown) s->effects |= SUMMARY_UNKNOWN_CALL | SUMMARY_UNKNOWN_WRITE;
    {
        Fn *declfn = (Fn *)pget(&k->fns, s->decl);
        if (declfn)
            for (i = 0; i < declfn->effects.n; i++)
                kaddsummaryeffect(k, s, declfn->effects.v[i], s->file, s->decl->pos, s->decl->pos);
    }
    if (s->bodyunknown || !nofallthrough(k, s->decl->body, 0)) s->result = valuekind(RESULT_UNKNOWN);
    for (e = s->first; e; e = e->next) {
        EffectPath *p, *value;
        int atprefix = prefix;
        kwork(k, KWORK_AST, 1);
        if (e->kind == EFFECT_CALL || e->kind == EFFECT_DEFAULTS || e->kind == EFFECT_DISPATCH || e->kind == EFFECT_SUSPEND ||
            e->kind == EFFECT_RETURN || e->kind == EFFECT_THROW) prefix = 0;
        switch (e->kind) {
        case EFFECT_BIND: {
            Binding *b, *source;
            EffectPath *snapshot = NULL;
            SummaryWrite *snapshotparent = NULL;
            uint32_t snapshotorder = 0;
            const tkc_Func *function;
            SummaryEdge *fromcall, *task = taskhandle(k, bindings, n, e->value);
            SummaryValue returned;
            Ty *type;
            if (!e->path) {
                s->effects |= SUMMARY_UNKNOWN_WRITE | SUMMARY_MUTATES_OUTER;
                if (!s->mutpos) s->mutpos = e->pos;
                break;
            }
            value = resolvepath(k, s, bindings, n, e->valuepath);
            source = e->valuepath ? binding(k, bindings, n, e->valuepath->root) : NULL;
            if (e->path->rootkind == ROOT_CAPTURE || e->path->rootkind == ROOT_MODULE) {
                s->effects |= SUMMARY_MUTATES_OUTER;
                if (!s->mutpos) s->mutpos = e->pos;
                addwrite(k, s, e->path, s->file, e, e->context, prefix, e->order, NULL, 0, NULL, NULL, NULL,
                         value && !value->depth && !(source && source->snapshot) ? value : NULL);
            }
            if (source && source->snapshot) {
                if (!e->valuepath->depth) {
                    snapshot = source->snapshot;
                    snapshotorder = source->snapshotorder;
                    snapshotparent = source->snapshotparent;
                } else if (value && returnpathknown(k, s, value)) {
                    snapshot = value;
                    snapshotorder = e->order;
                    snapshotparent = savedreference(k, s, source->snapshot, source->snapshotorder,
                                                     NULL, source->snapshotparent);
                } else value = NULL;
            } else if (value && value->depth && returnpathknown(k, s, value)) {
                snapshot = value;
                snapshotorder = e->order;
            }
            function = resolvefunction(k, bindings, n, e->value);
            if (!function) {
                File *functionfile = s->file;
                function = importfunction(k, s, bindings, n, e->value, &functionfile);
            }
            type = sourcetype(k, s, bindings, n, e->value);
            returned = valueof(k, s, bindings, n, e->value, e->valuepath, &fromcall);
            if (!returned.origin) returned.origin = e;
            /* The flat source record is not a simultaneous alias transfer. */
            if (e->context & (EFFECT_PARALLEL | EFFECT_COMPOUND)) {
                value = NULL; function = NULL; fromcall = NULL; type = NULL; task = NULL;
                snapshot = NULL; snapshotparent = NULL;
                returned = valuekind(RESULT_UNKNOWN);
            }
            b = binding(k, bindings, n, e->path->root);
            if (!b) {
                if (n == cap) kabort(k, TKT_OP_INVARIANT);
                b = &bindings[n++];
                b->local = e->path->root;
                if (e->path->rootkind != ROOT_LOCAL) {
                    b->path = e->path;
                    b->value = valuekind(RESULT_ALIAS);
                    b->value.path = e->path;
                    b->value.file = s->file;
                    b->value.unresolved = (e->path->root->flags & TKC_LF_ASSIGNED) != 0;
                } else {
                    b->path = value; b->function = function; b->type = type; b->task = task;
                    b->snapshot = snapshot; b->snapshotorder = snapshotorder;
                    b->snapshotparent = snapshotparent;
                    b->value = returned; b->fromcall = fromcall;
                }
            }
            if (e->context & EFFECT_CONDITIONAL) {
                if (b->snapshot != snapshot || b->snapshotorder != snapshotorder || b->snapshotparent != snapshotparent) {
                    b->snapshot = NULL; b->snapshotparent = NULL;
                    b->path = NULL;
                }
                if (b->task != task) b->task = NULL;
                if (b->path != value) b->path = NULL;
                if (b->function != function) b->function = NULL;
                if (b->type != type) b->type = NULL;
                if (b->fromcall != fromcall) {
                    b->value = valuekind(RESULT_UNKNOWN);
                    b->fromcall = NULL;
                } else b->value = joinvalue(b->value, returned);
            } else {
                b->task = task;
                b->path = value;
                b->function = function;
                b->type = type;
                b->value = returned;
                b->fromcall = fromcall;
                b->snapshot = snapshot;
                b->snapshotorder = snapshotorder;
                b->snapshotparent = snapshotparent;
            }
            break;
        }
        case EFFECT_WRITE: {
            Binding *source = e->path ? binding(k, bindings, n, e->path->root) : NULL;
            if (prefix && !storedassignment(k, s, bindings, n, e)) prefix = 0;
            (void)preparesubscript(k, s, e, bindings, n);
            p = resolvepath(k, s, bindings, n, e->path);
            if (!p || (p->rootkind != ROOT_LOCAL &&
                       !(p->rootkind == ROOT_RECEIVER && (s->decl->flags & TKC_FF_INIT)))) {
                s->effects |= SUMMARY_MUTATES_OUTER;
                if (!s->mutpos) s->mutpos = e->pos;
            }
            if (e->context & EFFECT_PARALLEL) p = NULL;
            addwrite(k, s, p, s->file, e, e->context, prefix, e->order,
                     source ? source->snapshot : NULL, source ? source->snapshotorder : 0, NULL, NULL,
                     source ? source->snapshotparent : NULL, NULL);
            value = resolvepath(k, s, bindings, n, e->valuepath);
            addcallback(k, s, value, s->file, e, CALLBACK_ESCAPING);
            break;
        }
        case EFFECT_RETURN: {
            SummaryReturn *returned = KNEW(k, SummaryReturn);
            value = resolvepath(k, s, bindings, n, e->valuepath);
            addcallback(k, s, value, s->file, e, CALLBACK_ESCAPING);
            returned->origin = e;
            returned->value = valueof(k, s, bindings, n, e->value, e->valuepath, &returned->call);
            if (returned->value.kind == RESULT_ALIAS && returned->value.path->depth) {
                const tkc_Node *expression = unparen(k, e->value);
                EffectPath *path = returned->value.path;
                if (expression && (expression->kind == TKC_EFIELD || expression->kind == TKC_EINDEX) &&
                    !(path->root->flags & TKC_LF_ASSIGNED) && returnpathknown(k, s, path))
                    returned->value.unresolved = 0;
            }
            if (!returned->value.origin) returned->value.origin = e;
            if (!returned->call) s->result = joinvalue(s->result, returned->value);
            returned->next = s->returns;
            s->returns = returned;
            break;
        }
        case EFFECT_DEFAULTS: {
            const tkc_ECall *call = AS(tkc_ECall, e->node);
            Class *cls = classfor(k, call->type);
            File *initfile = s->file;
            const tkc_Node *actuals[2] = {NULL, NULL};
            const tkc_Func *init = constructorfunction(k, s, bindings, n, call, &initfile);
            int skipped = 0;
            /* The generator can omit labelled memberwise defaults. Without
               the exact fill selection, don't claim that their calls ran. */
            for (i = 0; !init && i < call->n; i++) {
                uint32_t j;
                for (j = 0; call->labels && j < call->type->nfields; j++) {
                    const tkc_Member *member = call->type->fields[j];
                    kwork(k, KWORK_AST, 1);
                    if (call->labels[i] == member->name && member->value &&
                        !(member->flags & TKC_MF_CONSTDEF)) skipped = 1;
                }
            }
            if (!cls || !cls->file || skipped) {
                s->effects |= SUMMARY_UNKNOWN_CALL | SUMMARY_UNKNOWN_WRITE;
                break;
            }
            prepareedge(k, s, e, e->callee, cls->file, NULL, actuals, 2, bindings, n);
            ((SummaryEdge *)pget(&k->summarycalls, e->node))->defaults = 1;
            break;
        }
        case EFFECT_CALL: {
            const tkc_ECall *call = AS(tkc_ECall, e->node);
            const tkc_Func *fn = resolvefunction(k, bindings, n, call->fn);
            const tkc_Node *receiver = NULL;
            File *calleeFile = s->file;
            uint32_t i;
            int constructor = 0;
            if (fn) {
                Summary *known = (Summary *)pget(&k->summaries, fn);
                if (known) calleeFile = known->file;
            }
            if (!fn) fn = importfunction(k, s, bindings, n, call->fn, &calleeFile);
            if (!fn) {
                fn = constructorfunction(k, s, bindings, n, call, &calleeFile);
                constructor = fn != NULL;
            }
            if (!fn) fn = staticfunction(k, s, bindings, n, call, &calleeFile);
            if (!fn) fn = methodfunction(k, s, bindings, n, call, &receiver, &calleeFile);
            if (preparetask(k, s, e, bindings, n)) {
                /* Scheduling records a dependency, not an ordinary call. */
            } else if (fn) {
                uint32_t offset = (receiver != NULL) || constructor;
                uint32_t count = call->n + offset;
                const tkc_Node **actuals = (const tkc_Node **)kalloc(k, (count ? count : 1) * sizeof *actuals);
                for (i = 0; i < count; i++) actuals[i] = offset && !i ? receiver : call->args[i - offset];
                prepareedge(k, s, e, fn, calleeFile, receiver, actuals, count, bindings, n);
                ((SummaryEdge *)pget(&k->summarycalls, e->node))->constructor = (uint8_t)constructor;
                kfree(k, actuals);
                preparereturnedtask(k, s, (SummaryEdge *)pget(&k->summarycalls, e->node), bindings, n);
            } else {
                p = resolvepath(k, s, bindings, n, e->path);
                if (p && (p->rootkind == ROOT_PARAM || p->rootkind == ROOT_RECEIVER || p->rootkind == ROOT_CAPTURE)) {
                    EffectPath **arguments = (EffectPath **)kalloc(k, (call->n ? call->n : 1) * sizeof *arguments);
                    SummaryInput *inputs = (SummaryInput *)kcalloc(k, call->n ? call->n : 1, sizeof *inputs);
                    addcallback(k, s, p, s->file, e, e->callback);
                    for (i = 0; i < call->n; i++) {
                        arguments[i] = resolvepath(k, s, bindings, n, keffectpath(k, s, call->args[i]));
                        inputs[i] = invocationinput(k, s, bindings, n, e, call->args[i], &arguments[i]);
                    }
                    addinvocation(k, s, p, arguments, inputs, call->n, s->file, e, e->callback, e->context, e->order, NULL);
                    kfree(k, inputs);
                    kfree(k, arguments);
                } else s->effects |= SUMMARY_UNKNOWN_CALL;
                for (i = 0; i < call->n; i++) {
                    p = resolvepath(k, s, bindings, n, keffectpath(k, s, call->args[i]));
                    addcallback(k, s, p, s->file, e, CALLBACK_UNRESOLVED);
                }
            }
            /* Until capture rebinding is composed in control-flow order,
               no call may leave a proven alias to an assignable capture. */
            for (i = 0; i < n; i++) {
                const tkc_Local *l = bindings[i].local;
                if ((l->flags & (TKC_LF_CAPTURED | TKC_LF_ASSIGNED)) == (TKC_LF_CAPTURED | TKC_LF_ASSIGNED)) {
                    bindings[i].path = NULL; bindings[i].function = NULL; bindings[i].type = NULL;
                    bindings[i].value = valuekind(RESULT_UNKNOWN);
                    bindings[i].fromcall = NULL; bindings[i].task = NULL;
                }
            }
            break;
        }
        case EFFECT_THROW:
            if (!(e->context & EFFECT_PROTECTED)) s->effects |= SUMMARY_THROWS;
            break;
        case EFFECT_SUSPEND:
            s->effects |= SUMMARY_SUSPENDS;
            prepareconcurrent(k, s, e);
            preparewait(k, s, e, taskhandle(k, bindings, n, e->value));
            break;
        case EFFECT_DISPATCH:
            if (!preparesubscript(k, s, e, bindings, n) && !prepareoperator(k, s, e, bindings, n) &&
                !prepareiteration(k, s, e, bindings, n))
                s->effects |= SUMMARY_UNKNOWN_DISPATCH;
            break;
        default: break;
        }
        if (atprefix && e->kind == EFFECT_CALL) {
            SummaryEdge *edge = (SummaryEdge *)pget(&k->summarycalls, e->node);
            if (edge && !edge->dependencyonly) edge->beforeyield = 1;
        }
    }
    kfree(k, bindings);
    s->preparing = 0;
    s->prepared = 1;
}

/* ---- Finite recursive composition. ---- */

typedef struct SolveNode {
    Summary *summary;
    uint32_t index, low, component, nextmember, firstcaller;
    uint8_t stacked, queued;
} SolveNode;

typedef struct SolveCaller { uint32_t caller, next; } SolveCaller;
typedef struct SolveFrame { uint32_t vertex; SummaryEdge *edge; } SolveFrame;

static int sameparts(K *k, const EffectPath *a, const EffectPath *b)
{
    if (a->depth != b->depth) return 0;
    while (a->depth) {
        kwork(k, KWORK_AST, 1);
        if (a->kind != b->kind || a->key != b->key ||
            (a->kind == KEY_INTEGER ? a->keyvalue.integer != b->keyvalue.integer :
             a->keyvalue.number != b->keyvalue.number)) return 0;
        a = a->parent;
        b = b->parent;
    }
    return 1;
}

static int observed(K *k, SolveNode *nodes, uint32_t head, const EffectPath *path)
{
    uint32_t i;
    const EffectPath *p;
    for (i = head; i != UINT32_MAX; i = nodes[i].nextmember)
        for (p = nodes[i].summary->paths; p; p = p->next) {
            kwork(k, KWORK_AST, 1);
            if (p->observed && sameparts(k, p, path)) return 1;
        }
    return 0;
}

int kvisiblecapture(K *k, const tkc_Func *scope, const tkc_Local *local)
{
    for (; scope; scope = scope->parent) {
        kwork(k, KWORK_AST, 1);
        if (local->func == scope) return 1;
    }
    return 0;
}

static EffectPath *composepath(K *k, Summary *s, SummaryEdge *edge, const EffectPath *path,
                               SolveNode *nodes, uint32_t componenthead, int recursive)
{
    EffectPath *base = NULL, *candidate;
    const EffectPath **parts, *p;
    const EffectPath *single = path;
    uint32_t i, n = path->depth;
    /* Argument-producing edges precede their use in source evaluation order.
       Follow this finite chain iteratively, independently of recursive callees. */
    const EffectPath *root = path;
    SummaryEdge *mapping = edge;
    for (;;) {
        SummaryEdge *argument = NULL;
        kwork(k, KWORK_AST, 1);
        if (root->rootkind == ROOT_PARAM || root->rootkind == ROOT_RECEIVER) {
            if (root->parameter < mapping->nargument) {
                base = mapping->arguments[root->parameter];
                if (!base && mapping->argumentcalls) argument = mapping->argumentcalls[root->parameter];
            }
        } else if (root->rootkind == ROOT_CAPTURE) {
            for (i = 0; i < mapping->ncapture; i++) {
                kwork(k, KWORK_AST, 1);
                if (mapping->callee->decl->upvals[i] == root->root) {
                    base = mapping->captures[i];
                    if (!base && mapping->capturecalls) argument = mapping->capturecalls[i];
                    break;
                }
            }
            if (i == mapping->ncapture && kvisiblecapture(k, s->decl, root->root))
                base = rootpath(k, s, root->root);
        } else if (root->rootkind == ROOT_MODULE) base = rootpath(k, s, root->root);
        if (base || !argument || argument->callee->result.kind != RESULT_ALIAS ||
            argument->callee->result.unresolved || !argument->callee->result.path) break;
        root = argument->callee->result.path;
        if (root->depth) path = append(k, s, (EffectPath *)(void *)root, path);
        mapping = argument;
    }
    single = path;
    n = path->depth;
    if (!base || !n || base->kind == KEY_TAIL) return base;
    parts = n == 1 ? &single : (const EffectPath **)kalloc(k, n * sizeof *parts);
    for (p = path, i = n; i; p = p->parent) parts[--i] = p;
    for (i = 0; i < n && base->kind != KEY_TAIL; i++) {
        p = parts[i];
        kwork(k, KWORK_AST, 1);
        candidate = pathpart(k, s, base, base->root, p->kind, p->key,
                             p->kind == KEY_INTEGER ? 0 : p->keyvalue.number,
                             p->kind == KEY_INTEGER ? p->keyvalue.integer : 0);
        if (recursive && p->kind != KEY_TAIL && !observed(k, nodes, componenthead, candidate))
            base = pathpart(k, s, base, base->root, KEY_TAIL, NULL, 0, 0);
        else base = candidate;
    }
    if (n != 1) kfree(k, parts);
    return base;
}

EffectPath *kcallpath(K *k, Summary *caller, SummaryEdge *edge, const EffectPath *path)
{
    return composepath(k, caller, edge, path, NULL, UINT32_MAX, 0);
}

static int snapshotstable(K *k, Summary *s, const SummaryWrite *saved)
{
    const SummaryWrite *write;
    const Effect *effect;
    if (!s->solved || (s->effects & (SUMMARY_UNKNOWN_CALL | SUMMARY_UNKNOWN_WRITE))) return 0;
    for (effect = s->first; effect; effect = effect->next) {
        kwork(k, KWORK_AST, 1);
        if (effect->order < saved->snapshotorder || effect->order > saved->order) continue;
        if (effect->kind == EFFECT_DISPATCH || effect->kind == EFFECT_CALL || effect->kind == EFFECT_SUSPEND) return 0;
    }
    for (write = s->writes; write; write = write->next) {
        const EffectPath *path = write->path, *view = saved->snapshot;
        kwork(k, KWORK_AST, 1);
        if (write->order < saved->snapshotorder || write->order > saved->order) continue;
        if (!path->depth) {
            if (path->root == view->root) return 0;
            continue;
        }
        if (path->depth > view->depth) continue;
        while (view->depth > path->depth) { kwork(k, KWORK_AST, 1); view = view->parent; }
        while (path->depth) {
            kwork(k, KWORK_AST, 1);
            if (path->kind != KEY_WILD && path->kind != KEY_TAIL &&
                (path->kind != view->kind || path->key != view->key ||
                 (path->kind == KEY_INTEGER ? path->keyvalue.integer != view->keyvalue.integer :
                                             path->keyvalue.number != view->keyvalue.number))) break;
            path = path->parent;
            view = view->parent;
        }
        /* Different formal roots can refer to the same actual object. */
        if (!path->depth) return 0;
    }
    return 1;
}

static int composeparents(K *k, Summary *s, SummaryEdge *edge, const SummaryWrite *parent,
                          SolveNode *nodes, uint32_t componenthead, SummaryWrite **result)
{
    const SummaryWrite *part, **parts;
    uint32_t count = 0, i;
    for (part = parent; part; part = part->snapshotparent) {
        kwork(k, KWORK_AST, 1);
        if (++count >= TKC_MAXDEPTH) kabort(k, TKT_OP_WORK);
    }
    if (!count) return 1;
    parts = (const SummaryWrite **)kalloc(k, count * sizeof *parts);
    for (part = parent, i = count; part; part = part->snapshotparent) parts[--i] = part;
    for (i = 0; i < count; i++) {
        EffectPath *mapped = composepath(k, s, edge, parts[i]->snapshot, nodes, componenthead, 0);
        if (!mapped) break;
        *result = savedreference(k, s, mapped, edge->call->order,
            korderconcat(k, s, edge->callsuborder,
                korderpart(k, s, parts[i]->snapshotorder, parts[i]->snapshotsuborder)), *result);
    }
    kfree(k, parts);
    return i == count;
}

static SummaryInput composeinput(K *k, Summary *s, SummaryEdge *edge, const EffectPath *path,
                                  const SummaryInput *input, EffectPath **mapped,
                                  SolveNode *nodes, uint32_t componenthead, int recursive, int *changed)
{
    SummaryInput result;
    SummaryInput *outer = NULL;
    memset(&result, 0, sizeof result);
    if (path && (path->rootkind == ROOT_PARAM || path->rootkind == ROOT_RECEIVER) &&
        path->parameter < edge->nargument && edge->argumentinputs)
        outer = &edge->argumentinputs[path->parameter];
    if (path && path->rootkind == ROOT_CAPTURE && edge->captureinputs) {
        uint32_t i;
        for (i = 0; i < edge->ncapture; i++) {
            kwork(k, KWORK_AST, 1);
            if (edge->callee->decl->upvals[i] == path->root) { outer = &edge->captureinputs[i]; break; }
        }
    }
    if (outer && !outer->snapshot) outer = NULL;
    if (recursive || (outer && path->depth && !(input && input->snapshot))) {
        if (outer || (input && input->snapshot)) {
            *changed |= !(s->effects & SUMMARY_UNKNOWN_WRITE);
            s->effects |= SUMMARY_UNKNOWN_WRITE;
            *mapped = NULL;
        }
    } else if (input && input->snapshot) {
        if (outer) result.snapshotparent = savedreference(k, s, outer->snapshot, outer->order, outer->suborder, outer->snapshotparent);
        result.snapshot = composepath(k, s, edge, input->snapshot, nodes, componenthead, 0);
        result.order = edge->call->order;
        result.suborder = korderconcat(k, s, edge->callsuborder, korderpart(k, s, input->order, input->suborder));
        if (!result.snapshot || !composeparents(k, s, edge, input->snapshotparent, nodes,
                                                componenthead, &result.snapshotparent)) {
            *changed |= !(s->effects & SUMMARY_UNKNOWN_WRITE);
            s->effects |= SUMMARY_UNKNOWN_WRITE;
            *mapped = NULL;
        }
    } else if (outer) result = *outer;
    return result;
}

static int composeedge(K *k, Summary *s, SummaryEdge *edge, SolveNode *nodes,
                        uint32_t componenthead, Summary *host)
{
    int changed = 0;
    Summary *callee = edge->callee;
    SummaryWrite *w;
    SummaryCallback *c;
    SummaryInvocation *invocation;
    unsigned before = s->effects, effects = callee->effects;
    int recursive = callee->graphindex &&
                    nodes[callee->graphindex - 1].component == nodes[s->graphindex - 1].component;
    kwork(k, KWORK_DEPENDENCY, 1);
    (void)host;

    if (edge->prefixonly) effects = SUMMARY_UNKNOWN_WRITE;
    if (edge->call->context & EFFECT_PROTECTED) effects &= ~SUMMARY_THROWS;
    if (recursive) {
        effects |= SUMMARY_RECURSIVE;
        if (!s->recursivepos) s->recursivepos = edge->call->pos;
    }
    s->effects |= effects;
    changed |= before != s->effects;
    {
        uint32_t hi;
        for (hi = 0; hi < callee->hosteffects.n; hi++) {
            File *evf = callee->hosteffectfile ? callee->hosteffectfile[hi] : callee->file;
            uint32_t evp = callee->hosteffectpos ? callee->hosteffectpos[hi] : edge->call->pos;
            changed |= kaddsummaryeffect(k, s, callee->hosteffects.v[hi], evf, evp, edge->call->pos);
        }
    }
    for (w = callee->writes; w; w = w->next) {
        EffectPath *p, *snapshot = NULL;
        SummaryWrite *snapshotparent = NULL;
        SummaryOrder *suborder = NULL, *snapshotsuborder = NULL;
        SummaryInput *input = NULL;
        uint32_t snapshotorder = 0;
        if ((w->path->rootkind == ROOT_PARAM || w->path->rootkind == ROOT_RECEIVER) &&
            w->path->parameter < edge->nargument && edge->argumentinputs)
            input = &edge->argumentinputs[w->path->parameter];
        if (w->path->rootkind == ROOT_CAPTURE && w->path->depth && edge->captureinputs) {
            uint32_t i;
            for (i = 0; i < edge->ncapture; i++) {
                kwork(k, KWORK_AST, 1);
                if (callee->decl->upvals[i] == w->path->root) {
                    input = &edge->captureinputs[i];
                    break;
                }
            }
        }
        if (input && !input->snapshot) input = NULL;
        if (edge->prefixonly && !w->prefix) continue;
        if (input && recursive) {
            unsigned prior = s->effects;
            s->effects |= SUMMARY_UNKNOWN_WRITE;
            changed |= prior != s->effects;
            continue;
        }
        if (w->snapshot && recursive && (w->snapshotparent || !snapshotstable(k, callee, w))) {
            /* A recursive timeline need not have a unique saved object. */
            unsigned prior = s->effects;
            s->effects |= SUMMARY_UNKNOWN_WRITE;
            changed |= prior != s->effects;
            continue;
        }
        if (w->origin->kind == EFFECT_BIND && !w->path->depth) {
            /* Rebinding addresses a lexical cell, never the object that an
               alias mapping happens to hold in that cell. */
            p = kvisiblecapture(k, s->decl, w->path->root) ? rootpath(k, s, w->path->root) : NULL;
            if (p && (p->rootkind == ROOT_LOCAL || p->rootkind == ROOT_PARAM || p->rootkind == ROOT_RECEIVER))
                continue;
        } else p = composepath(k, s, edge, w->path, nodes, componenthead, recursive);
        if (!recursive) {
            suborder = korderconcat(k, s, edge->callsuborder, korderpart(k, s, w->order, w->suborder));
            if (w->snapshot) {
                snapshot = composepath(k, s, edge, w->snapshot, nodes, componenthead, 0);
                if (!snapshot || !p || snapshot->depth > p->depth) {
                    unsigned prior = s->effects;
                    s->effects |= SUMMARY_UNKNOWN_WRITE;
                    changed |= prior != s->effects;
                    continue;
                }
                snapshotsuborder = korderconcat(k, s, edge->callsuborder, korderpart(k, s, w->snapshotorder, w->snapshotsuborder));
                snapshotorder = edge->call->order;
                if (input)
                    snapshotparent = savedreference(k, s, input->snapshot, input->order,
                                                     input->suborder, input->snapshotparent);
                if (!composeparents(k, s, edge, w->snapshotparent, nodes, componenthead, &snapshotparent)) {
                    changed |= !(s->effects & SUMMARY_UNKNOWN_WRITE);
                    s->effects |= SUMMARY_UNKNOWN_WRITE;
                    continue;
                }
            }
            if (input && !w->snapshot) {
                snapshot = input->snapshot;
                snapshotorder = input->order;
                snapshotsuborder = input->suborder;
                snapshotparent = input->snapshotparent;
            }
        }
        changed |= addwrite(k, s, p, w->file, w->origin, w->context | edge->call->context,
                            edge->beforeyield && w->prefix, edge->call->order, snapshot,
                            snapshotorder, suborder, snapshotsuborder, snapshotparent,
                            w->valuepath ? composepath(k, s, edge, w->valuepath, nodes, componenthead, recursive) : NULL);
    }
    if (edge->prefixonly) return changed;
    for (invocation = callee->invocations; invocation; invocation = invocation->next) {
        EffectPath *callback = composepath(k, s, edge, invocation->callback, nodes, componenthead, recursive);
        EffectPath **arguments;
        SummaryInput *inputs;
        uint32_t i;
        if (!callback) continue;
        arguments = (EffectPath **)kalloc(k, (invocation->nargument ? invocation->nargument : 1) * sizeof *arguments);
        inputs = (SummaryInput *)kcalloc(k, invocation->nargument ? invocation->nargument : 1, sizeof *inputs);
        for (i = 0; i < invocation->nargument; i++) {
            EffectPath *p = invocation->arguments[i];
            arguments[i] = p ? composepath(k, s, edge, p, nodes, componenthead, recursive) : NULL;
            inputs[i] = composeinput(k, s, edge, p, invocation->inputs ? &invocation->inputs[i] : NULL,
                                     &arguments[i], nodes, componenthead, recursive, &changed);
        }
        changed |= addinvocation(k, s, callback, arguments, inputs, invocation->nargument,
                                 invocation->file, invocation->origin, invocation->usage,
                                 invocation->context | edge->call->context, edge->call->order,
                                 recursive ? NULL : korderconcat(k, s, edge->callsuborder,
                                     korderpart(k, s, invocation->order, invocation->suborder)));
        kfree(k, arguments);
        kfree(k, inputs);
    }
    for (c = callee->callbacks; c; c = c->next) {
        EffectPath *p = composepath(k, s, edge, c->path, nodes, componenthead, recursive);
        if (!p) {
            if (c->usage & (CALLBACK_IMMEDIATE | CALLBACK_UNRESOLVED)) {
                before = s->effects;
                s->effects |= SUMMARY_UNKNOWN_CALL;
                changed |= before != s->effects;
            }
        } else changed |= addcallback(k, s, p, c->file, c->origin, c->usage);
    }
    return changed;
}

static SummaryEdge *callbackbody(K *k, SummaryEdge *edge, EffectPath *path)
{
    uint32_t i;
    if (!path || path->depth) return NULL;
    if (path->rootkind == ROOT_PARAM || path->rootkind == ROOT_RECEIVER)
        return path->parameter < edge->nargument && edge->argumentbodies ? edge->argumentbodies[path->parameter] : NULL;
    if (path->rootkind == ROOT_CAPTURE && edge->capturebodies)
        for (i = 0; i < edge->ncapture; i++) {
            kwork(k, KWORK_AST, 1);
            if (edge->callee->decl->upvals[i] == path->root) return edge->capturebodies[i];
        }
    return NULL;
}

/* Bit 0 denotes a continuing path without the write, bit 1 a path with it.
   Normal returns accumulate separately; throwing paths cannot prove a normal
   postcondition. This walks syntax, never recursively expands a Tork call. */
static unsigned writeflow(K *k, const tkc_Node *node, const tkc_Node *site,
                          unsigned paths, unsigned *returns, unsigned depth)
{
    uint32_t i;
    unsigned a, b;
    if (!node || !paths) return paths;
    kwork(k, KWORK_AST, 1);
    if (depth >= TKC_MAXDEPTH) kabort(k, TKT_OP_WORK);
#define FLOW(n, p) writeflow(k, (n), site, (p), returns, depth + 1)
    if (node == site) return 2;
    switch (node->kind) {
    case TKC_SBLOCK: {
        const tkc_EList *list = AS(tkc_EList, node);
        /* Once every path has passed the site (2), the rest of the block cannot
           change the answer: a return or exit keeps the site seen. */
        for (i = 0; i < list->n && paths && paths != 2; i++) paths = FLOW(list->items[i], paths);
        return paths;
    }
    case TKC_SRETURN: {
        const tkc_EList *list = AS(tkc_EList, node);
        for (i = 0; i < list->n; i++) paths = FLOW(list->items[i], paths);
        *returns |= paths;
        return 0;
    }
    case TKC_STHROW: return 0;
    case TKC_SIF: case TKC_SGUARD: {
        const tkc_SIf *branch = AS(tkc_SIf, node);
        /* Later conditions may be skipped. */
        if (branch->n) paths = FLOW(branch->conds[0].e, paths);
        a = FLOW(branch->body, paths);
        b = FLOW(branch->orelse, paths);
        return a | b;
    }
    case TKC_SSWITCH: {
        const tkc_SSwitch *branch = AS(tkc_SSwitch, node);
        paths = FLOW(branch->subj, paths);
        a = FLOW(branch->dflt, paths);
        for (i = 0; i < branch->ncase; i++) a |= FLOW(branch->cases[i].body, paths);
        return a;
    }
    case TKC_SDO: {
        const tkc_SDo *handler = AS(tkc_SDo, node);
        a = FLOW(handler->body, paths);
        /* A handler may be entered before any body write. */
        for (i = 0; i < handler->ncatch; i++) a |= FLOW(handler->catches[i].body, paths);
        return a;
    }
    case TKC_SWHILE: case TKC_SREPEAT: case TKC_SFOR: {
        const tkc_Node *body = node->kind == TKC_SWHILE ? AS(tkc_SIf, node)->body :
            node->kind == TKC_SREPEAT ? AS(tkc_SRepeat, node)->body : AS(tkc_SFor, node)->body;
        /* Account for returns in the body, but don't assume an iteration or
           use a write skipped by break/continue to establish a guarantee. */
        (void)FLOW(body, paths);
        return paths;
    }
    case TKC_SBREAK: case TKC_SCONTINUE: return 0;
    case TKC_SEXPR: return FLOW(AS(tkc_SExpr, node)->e, paths);
    case TKC_SLOCAL: {
        const tkc_SLocal *local = AS(tkc_SLocal, node);
        for (i = 0; i < local->nv; i++) paths = FLOW(local->vals[i], paths);
        return paths;
    }
    case TKC_SASSIGN: {
        const tkc_SAssign *assignment = AS(tkc_SAssign, node);
        for (i = 0; i < assignment->nv; i++) paths = FLOW(assignment->vals[i], paths);
        for (i = 0; i < assignment->nt; i++) paths = FLOW(assignment->targets[i], paths);
        return paths;
    }
    case TKC_ECALL: {
        const tkc_ECall *call = AS(tkc_ECall, node);
        paths = FLOW(call->fn, paths);
        for (i = 0; i < call->n; i++) paths = FLOW(call->args[i], paths);
        return paths;
    }
    case TKC_EPAREN: case TKC_EUNARY:
        /* try? can return normally after an exceptional exit of its operand. */
        if (node->kind == TKC_EUNARY && node->op == TKC_UTRYQ) return paths;
        return FLOW(AS(tkc_EUnary, node)->e, paths);
    case TKC_EBINARY: {
        const tkc_EBinary *binary = AS(tkc_EBinary, node);
        paths = FLOW(binary->l, paths);
        a = FLOW(binary->r, paths);
        return node->op == TKC_BAND || node->op == TKC_BOR || node->op == TKC_BCOALESCE ? paths | a : a;
    }
    case TKC_ETERNARY: {
        const tkc_ETernary *ternary = AS(tkc_ETernary, node);
        paths = FLOW(ternary->c, paths);
        a = FLOW(ternary->a, paths);
        b = FLOW(ternary->b, paths);
        return a | b;
    }
    default: return paths;
    }
#undef FLOW
}

static int guarantees(K *k, Summary *s)
{
    SummaryWrite *write;
    int changed = 0;
    for (write = s->writes; write; write = write->next) {
        const tkc_Node *site = NULL;
        unsigned returns = 0, exits;
        SummaryEdge *edge;
        kwork(k, KWORK_AST, 1);
        if (write->guaranteed || write->snapshot ||
            (write->context & (EFFECT_PARALLEL | EFFECT_COMPOUND | EFFECT_DEFERRED))) continue;
        if (write->file == s->file && !write->suborder && write->origin->order == write->order &&
            (write->origin->kind == EFFECT_WRITE || write->origin->kind == EFFECT_BIND)) {
            const Effect *direct;
            for (direct = s->first; direct && direct != write->origin; direct = direct->next)
                kwork(k, KWORK_AST, 1);
            if (direct) site = direct->node;
        }
        if (!site) for (edge = s->edges; edge; edge = edge->next) {
            SummaryWrite *inner;
            kwork(k, KWORK_DEPENDENCY, 1);
            if (!edge->callee->solved || edge->dependencyonly || edge->taskusage || edge->prefixonly ||
                edge->call->order != write->order) continue;
            for (inner = edge->callee->writes; inner; inner = inner->next) {
                kwork(k, KWORK_AST, 1);
                if (inner->guaranteed && inner->origin == write->origin && inner->file == write->file &&
                    kcallpath(k, s, edge, inner->path) == write->path) {
                    site = edge->call->node;
                    break;
                }
            }
            if (site) break;
        }
        /* The walk depends only on the body and the site: a later solve
           pass with the same site has the same answer. */
        if (!site || write->flowsite == site) continue;
        exits = writeflow(k, s->decl->body, site, 1, &returns, 0);
        exits |= returns;
        ktouchfile(k, s->file, write);
        if (exits == 2) {
            write->guaranteed = 1;
            changed = 1;
        } else write->flowsite = site;
    }
    return changed;
}

static int compose(K *k, Summary *s, SolveNode *nodes, uint32_t componenthead)
{
    SummaryEdge *edge;
    SummaryReturn *returned;
    int changed = 0;
    for (edge = s->edges; edge; edge = edge->next) {
        SummaryInvocation *invocation;
        if (edge->dependencyonly) continue;
        changed |= composeedge(k, s, edge, nodes, componenthead, NULL);
        if (edge->prefixonly) continue;
        for (invocation = edge->callee->invocations; invocation; invocation = invocation->next) {
            SummaryEdge *dependency, callback;
            Effect call;
            uint32_t i;
            int recursive = edge->callee->graphindex &&
                nodes[edge->callee->graphindex - 1].component == nodes[s->graphindex - 1].component;
            if (!(invocation->usage & CALLBACK_IMMEDIATE) || (invocation->context & EFFECT_DEFERRED)) continue;
            dependency = callbackbody(k, edge, invocation->callback);
            if (!dependency) continue;
            callback = *dependency;
            callback.dependencyonly = 0;
            call = *edge->call;
            call.context |= invocation->context;
            callback.call = &call;
            callback.callsuborder = recursive ? NULL : korderpart(k, s, invocation->order, invocation->suborder);
            callback.nargument = invocation->nargument;
            callback.arguments = (EffectPath **)kalloc(k, (callback.nargument ? callback.nargument : 1) * sizeof *callback.arguments);
            callback.argumentinputs = (SummaryInput *)kcalloc(k, callback.nargument ? callback.nargument : 1, sizeof *callback.argumentinputs);
            for (i = 0; i < callback.nargument; i++) {
                EffectPath *p = invocation->arguments[i];
                callback.arguments[i] = p ? composepath(k, s, edge, p, nodes, componenthead, recursive) : NULL;
                callback.argumentinputs[i] = composeinput(k, s, edge, p, invocation->inputs ? &invocation->inputs[i] : NULL,
                    &callback.arguments[i], nodes, componenthead, recursive, &changed);
            }
            changed |= composeedge(k, s, &callback, nodes, componenthead, edge->callee);
            kfree(k, callback.arguments);
            kfree(k, callback.argumentinputs);
        }
    }
    for (returned = s->returns; returned; returned = returned->next) {
        SummaryValue value, joined;
        int recursive;
        const EffectPath *p;
        edge = returned->call;
        if (!edge) continue;
        kwork(k, KWORK_DEPENDENCY, 1);
        recursive = edge->callee->graphindex &&
                    nodes[edge->callee->graphindex - 1].component == nodes[s->graphindex - 1].component;
        value = edge->callee->result;
        if (value.kind == RESULT_ALIAS) {
            EffectPath *mapped = composepath(k, s, edge, value.path, nodes, componenthead, recursive);
            if (mapped) {
                value.path = mapped;
                value.unresolved |= (mapped->depth && (!returnpathknown(k, s, mapped) ||
                    unparen(k, returned->origin->value) != edge->call->node)) ||
                    ((mapped->rootkind == ROOT_CAPTURE || mapped->rootkind == ROOT_MODULE) &&
                     (mapped->root->flags & TKC_LF_ASSIGNED));
                for (p = mapped; p && p->depth; p = p->parent) {
                    kwork(k, KWORK_AST, 1);
                    if (p->kind == KEY_TAIL || p->kind == KEY_WILD) value = valuekind(RESULT_UNKNOWN);
                }
            } else {
                /* Forwarding a literal or fresh argument has no access path. */
                SummaryEdge *nested = NULL;
                if (!value.path->depth && value.path->rootkind == ROOT_PARAM &&
                    value.path->parameter < edge->nargument && edge->actuals &&
                    edge->actuals[value.path->parameter]) {
                    value = valueof(k, s, NULL, 0, edge->actuals[value.path->parameter], NULL, &nested);
                    if (nested) value = valuekind(RESULT_UNKNOWN);
                } else value = valuekind(RESULT_UNKNOWN);
            }
        }
        if (!value.origin) value.origin = returned->origin;
        if (!value.file) value.file = s->file;
        joined = joinvalue(s->result, value);
        if (!samevalue(&joined, &s->result) || joined.unresolved != s->result.unresolved) {
            s->result = joined;
            changed = 1;
        }
    }
    return guarantees(k, s) | changed;
}

/* Iterative Tarjan discovery, then a reverse-edge worklist inside each SCC.
   Graph traversal never recursively expands Tork calls on the C stack. */
/* Whether s is one of the n nodes: its graphindex may be from another solve. */
static int solving(const SolveNode *nodes, uint32_t n, const Summary *s)
{
    return s->graphindex && s->graphindex <= n && nodes[s->graphindex - 1].summary == s;
}

/* Preparing a summary may type a class's field defaults, which solves again
   from inside. That solve leaves out the summaries being prepared and those
   that depend on them, for the outer one to finish. */
void ksolvesummaries(K *k, File *file)
{
    SolveNode *nodes = NULL;
    SolveCaller *callers;
    SolveFrame *frames;
    Summary *s;
    SummaryEdge *e;
    File *saved = k->cur;
    uint32_t n = 0, cap = 0, nedges = 0, i, j, count = 0, clock = 0, top = 0, nframe = 0, held = 0;
    uint32_t *stack, *heads, *queue, ncaller = 0;
    if (file->summaries == file->solvedsummaries) return;
    /* The linked list may grow while preparation discovers lexical callees. */
    for (s = file->summaries; s != file->solvedsummaries; s = s->next) {
        kwork(k, KWORK_DEPENDENCY, 1);
        if (s->solved) continue;
        if (s->preparing) { held++; continue; }
        if (n == cap) {
            cap = cap ? cap * 2 : 16;
            nodes = (SolveNode *)krealloc(k, nodes, cap * sizeof *nodes);
        }
        ktouchfile(k, s->file, s);
        memset(&nodes[n], 0, sizeof *nodes);
        nodes[n].summary = s;
        s->graphindex = ++n;
    }
    if (!n) {
        /* Another file's dependency closure may already have solved these
           summaries. Publish that boundary too, so subsequent calls return
           without repeatedly charging a scan of the completed list. */
        ktouchfile(k, file, file);
        if (!held) file->solvedsummaries = file->summaries;
        kfree(k, nodes);
        return;
    }
    for (i = 0; i < n; i++) {
        s = nodes[i].summary;
        k->cur = s->file;
        j = k->nsolve;
        prepare(k, s);
        if (j != k->nsolve)
            for (j = 0; j < n; j++) nodes[j].summary->graphindex = j + 1;
        for (e = s->edges; e; e = e->next) {
            kwork(k, KWORK_DEPENDENCY, 1);
            nedges++;
            if (solving(nodes, n, e->callee)) continue;
            e->callee->graphindex = 0;
            if (e->callee->solved || e->callee->preparing) continue;
            if (n == cap) {
                cap *= 2;
                nodes = (SolveNode *)krealloc(k, nodes, cap * sizeof *nodes);
            }
            ktouchfile(k, e->callee->file, e->callee);
            memset(&nodes[n], 0, sizeof *nodes);
            nodes[n].summary = e->callee;
            e->callee->graphindex = ++n;
        }
    }
    k->cur = file;
    stack = (uint32_t *)kalloc(k, n * sizeof *stack);
    heads = (uint32_t *)kalloc(k, n * sizeof *heads);
    queue = (uint32_t *)kalloc(k, (n + 1) * sizeof *queue);
    frames = (SolveFrame *)kalloc(k, n * sizeof *frames);
    callers = (SolveCaller *)kalloc(k, (nedges ? nedges : 1) * sizeof *callers);
    kwork(k, KWORK_DEPENDENCY, n);
    for (i = 0; i < n; i++) nodes[i].firstcaller = UINT32_MAX;
    for (i = 0; i < n; i++) {
        for (e = nodes[i].summary->edges; e; e = e->next) {
            kwork(k, KWORK_DEPENDENCY, 1);
            if (!e->callee->graphindex) continue;
            j = e->callee->graphindex - 1;
            callers[ncaller].caller = i;
            callers[ncaller].next = nodes[j].firstcaller;
            nodes[j].firstcaller = ncaller++;
        }
    }
    for (i = 0; i < n; i++) {
        if (nodes[i].index) continue;
        nodes[i].index = nodes[i].low = ++clock;
        nodes[i].stacked = 1;
        stack[top++] = i;
        frames[nframe++] = (SolveFrame){i, nodes[i].summary->edges};
        while (nframe) {
            SolveFrame *frame = &frames[nframe - 1];
            uint32_t v = frame->vertex;
            SolveNode *node = &nodes[v];
            kwork(k, KWORK_DEPENDENCY, 1);
            if ((e = frame->edge) != NULL) {
                frame->edge = e->next;
                if (!e->callee->graphindex) continue;
                j = e->callee->graphindex - 1;
                if (!nodes[j].index) {
                    nodes[j].index = nodes[j].low = ++clock;
                    nodes[j].stacked = 1;
                    stack[top++] = j;
                    frames[nframe++] = (SolveFrame){j, nodes[j].summary->edges};
                } else if (nodes[j].stacked && nodes[j].index < node->low) node->low = nodes[j].index;
                continue;
            }
            if (node->low == node->index) {
                heads[count] = UINT32_MAX;
                do {
                    j = stack[--top];
                    nodes[j].stacked = 0;
                    nodes[j].component = count;
                    nodes[j].nextmember = heads[count];
                    heads[count] = j;
                } while (j != v);
                count++;
            }
            nframe--;
            if (nframe && node->low < nodes[frames[nframe - 1].vertex].low)
                nodes[frames[nframe - 1].vertex].low = node->low;
        }
    }
    /* Tarjan emits callees before callers; only cyclic components need to
       revisit a caller when a callee's monotone result grows. */
    for (i = 0; i < count; i++) {
        uint32_t front = 0, back = 0, wait = 0;
        for (j = heads[i]; j != UINT32_MAX && !wait; j = nodes[j].nextmember)
            for (e = nodes[j].summary->edges; e && !wait; e = e->next) {
                kwork(k, KWORK_DEPENDENCY, 1);
                wait = !e->callee->solved &&
                       (!e->callee->graphindex || nodes[e->callee->graphindex - 1].component != i);
            }
        if (wait) { held++; continue; }
        for (j = heads[i]; j != UINT32_MAX; j = nodes[j].nextmember) {
            queue[back++] = j;
            nodes[j].queued = 1;
        }
        while (front != back) {
            uint32_t v = queue[front], r;
            front = (front + 1) % (n + 1);
            nodes[v].queued = 0;
            s = nodes[v].summary;
            k->cur = s->file;
            if (!compose(k, s, nodes, heads[i])) continue;
            for (r = nodes[v].firstcaller; r != UINT32_MAX; r = callers[r].next) {
                uint32_t caller = callers[r].caller;
                kwork(k, KWORK_DEPENDENCY, 1);
                if (nodes[caller].component != i || nodes[caller].queued) continue;
                queue[back] = caller;
                back = (back + 1) % (n + 1);
                nodes[caller].queued = 1;
            }
        }
        for (j = heads[i]; j != UINT32_MAX; j = nodes[j].nextmember) nodes[j].summary->solved = 1;
    }
    for (i = 0; i < n; i++) nodes[i].summary->graphindex = 0;
    kfree(k, callers); kfree(k, frames); kfree(k, queue);
    kfree(k, heads); kfree(k, stack); kfree(k, nodes);
    ktouchfile(k, file, file);
    if (!held) file->solvedsummaries = file->summaries;
    k->nsolve++;
    k->cur = saved;
}

/* Propagates host @effect(...) tags and safety flags collected during checkbody
   across resolved call-graph edges until convergence. */
void kpropagatehosteffects(K *k, File *file)
{
    int changed = 1;
    uint32_t rounds = 0;
    while (changed && rounds++ < 64) {
        Summary *s;
        changed = 0;
        for (s = file->summaries; s; s = s->next) {
            SummaryEdge *e;
            for (e = s->edges; e; e = e->next) {
                Summary *c = e->callee;
                uint32_t i;
                unsigned prop;
                if (!c) continue;
                if (c == s && !(s->effects & SUMMARY_RECURSIVE)) {
                    s->effects |= SUMMARY_RECURSIVE;
                    if (!s->recursivepos) s->recursivepos = e->call->pos;
                    changed = 1;
                }
                prop = c->effects & (SUMMARY_UNBOUNDED | SUMMARY_RECURSIVE | SUMMARY_MUTATES_OUTER);
                if ((s->effects | prop) != s->effects) {
                    s->effects |= prop;
                    changed = 1;
                }
                for (i = 0; i < c->hosteffects.n; i++) {
                    File *evf = c->hosteffectfile ? c->hosteffectfile[i] : c->file;
                    uint32_t evp = c->hosteffectpos ? c->hosteffectpos[i] : e->call->pos;
                    changed |= kaddsummaryeffect(k, s, c->hosteffects.v[i], evf, evp, e->call->pos);
                }
            }
        }
    }
}
