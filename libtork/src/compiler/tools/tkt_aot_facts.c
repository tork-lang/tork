/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Read-only AOT fact export over a completed tkt_Checker session.
** Walks K->fns, File->summaries, imported host module Shapes (types.tork),
** declared Classes (including value struct layouts & leaf methods), and
** typed array local hints without mutating checker state.
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tkt_check.h"
#include "tkt_aot_facts.h"

static char *dup_cstr(const char *s)
{
    size_t n;
    char *p;
    if (!s)
        return NULL;
    n = strlen(s);
    p = (char *)malloc(n + 1);
    if (p)
        memcpy(p, s, n + 1);
    return p;
}

static int16_t find_class_idx(const Class *const *cls_ptrs, uint32_t n, const Class *target)
{
    uint32_t i;
    if (!target)
        return -1;
    for (i = 0; i < n; i++) {
        if (cls_ptrs[i] == target)
            return (int16_t)i;
    }
    return -1;
}

static uint8_t ty_to_tir_ext(K *k, Ty *t, const Class *const *cls_ptrs, uint32_t ncls,
                             int16_t *out_cls, uint8_t *out_is_arr)
{
    Ty *r;
    if (out_cls) *out_cls = -1;
    if (out_is_arr) *out_is_arr = 0;
    if (!t)
        return TKT_TIR_ANY;
    r = tresolve(k, t);
    if (!r)
        return TKT_TIR_ANY;
    switch (r->k) {
    case K_NIL:      return TKT_TIR_NIL;
    case K_BOOL:     return TKT_TIR_BOOL;
    case K_NUMBER:   return TKT_TIR_DOUBLE;
    case K_INT:      return TKT_TIR_INT;
    case K_VECTOR:   return TKT_TIR_VECTOR;
    case K_STRING:   return TKT_TIR_STRING;
    case K_CLASS: {
        int16_t ci = find_class_idx(cls_ptrs, ncls, r->u.cls.c);
        if (out_cls) *out_cls = ci;
        if (ci >= 0 && r->u.cls.c && r->u.cls.c->is_value)
            return TKT_TIR_STRUCT;
        return TKT_TIR_TABLE;
    }
    case K_TABLE:
        if (r->u.tab && r->u.tab->val && !r->u.tab->dictionary && r->u.tab->n == 0) {
            Ty *kt = r->u.tab->key ? tresolve(k, r->u.tab->key) : NULL;
            if (!kt || kt->k == K_NUMBER) {
                Ty *vt = tresolve(k, r->u.tab->val);
                if (vt && vt->k == K_CLASS) {
                    int16_t ci = find_class_idx(cls_ptrs, ncls, vt->u.cls.c);
                    if (ci >= 0) {
                        if (out_cls) *out_cls = ci;
                        if (out_is_arr) *out_is_arr = 1;
                        if (vt->u.cls.c && vt->u.cls.c->is_value)
                            return TKT_TIR_PACKED_ARRAY;
                    }
                } else if (vt && vt->k == K_NUMBER) {
                    if (out_cls) *out_cls = TKT_PACKED_SID_DOUBLE;
                    if (out_is_arr) *out_is_arr = 1;
                    return TKT_TIR_PACKED_ARRAY;
                } else if (vt && vt->k == K_INT) {
                    if (out_cls) *out_cls = TKT_PACKED_SID_INT;
                    if (out_is_arr) *out_is_arr = 1;
                    return TKT_TIR_PACKED_ARRAY;
                }
            }
        }
        return TKT_TIR_TABLE;
    case K_TABLEANY:
        return TKT_TIR_TABLE;
    case K_SINGLE:
        return r->u.lit.s ? TKT_TIR_STRING : TKT_TIR_BOOL;
    default:
        return TKT_TIR_ANY;
    }
}

static uint8_t ty_to_tir(K *k, Ty *t)
{
    return ty_to_tir_ext(k, t, NULL, 0, NULL, NULL);
}

static int fn_has_forbid(const Fn *fn, Atom *tag)
{
    uint32_t i;
    if (!fn || !tag)
        return 0;
    for (i = 0; i < fn->forbids.n; i++) {
        if (fn->forbids.v[i] == tag)
            return 1;
    }
    return 0;
}

static int fn_is_exported(K *k, const File *target, const Fn *fn)
{
    uint32_t i;
    Ty *mt;
    if (!target || !target->module || !fn)
        return 0;
    mt = tresolve(k, target->module);
    if (!mt || mt->k != K_TABLE || !mt->u.tab)
        return 0;
    for (i = 0; i < mt->u.tab->n; i++) {
        Ty *ft = tresolve(k, mt->u.tab->f[i].t);
        if (ft && ft->k == K_FUNC && ft->u.fn == fn)
            return 1;
    }
    return 0;
}

/* What a property starts with, when it is known before the program runs. */
typedef struct DefVal { uint8_t ty; double num; int64_t i64; int b; float vec[3]; } DefVal;

static int const_default(const tkc_Node *n, DefVal *v)
{
    DefVal x, y;
    if (!n)
        return 0;
    memset(v, 0, sizeof *v);
    switch (n->kind) {
    case TKC_EPAREN:
        return const_default(((const tkc_EUnary *)n)->e, v);
    case TKC_ENUMBER:
        v->ty = TKT_TIR_DOUBLE;
        v->num = ((const tkc_ENumber *)n)->n;
        return 1;
    case TKC_EINTEGER:
        v->ty = TKT_TIR_INT;
        v->i64 = ((const tkc_EInteger *)n)->i;
        return 1;
    case TKC_ETRUE: case TKC_EFALSE:
        v->ty = TKT_TIR_BOOL;
        v->b = n->kind == TKC_ETRUE;
        return 1;
    case TKC_ENAME: {
        const tkc_Local *l = ((const tkc_EName *)n)->local;
        return l && (l->flags & TKC_LF_CONST) && const_default(l->value.konst, v);
    }
    case TKC_EUNARY:
        if (n->op != TKC_UNEG || !const_default(((const tkc_EUnary *)n)->e, v))
            return 0;
        v->num = -v->num;
        v->i64 = (int64_t)(0ULL - (uint64_t)v->i64);
        return v->ty == TKT_TIR_DOUBLE || v->ty == TKT_TIR_INT;
    case TKC_EBINARY:
        if (!const_default(((const tkc_EBinary *)n)->l, &x) || !const_default(((const tkc_EBinary *)n)->r, &y) ||
            x.ty != TKT_TIR_DOUBLE || y.ty != TKT_TIR_DOUBLE)
            return 0;
        v->ty = TKT_TIR_DOUBLE;
        switch (n->op) {
        case TKC_BADD: v->num = x.num + y.num; return 1;
        case TKC_BSUB: v->num = x.num - y.num; return 1;
        case TKC_BMUL: v->num = x.num * y.num; return 1;
        case TKC_BDIV: v->num = x.num / y.num; return 1;
        default: return 0;
        }
    case TKC_ECALL: {
        const tkc_ECall *c = (const tkc_ECall *)n;
        const tkc_EName *en = (const tkc_EName *)c->fn;
        uint32_t i;
        if (c->n != 3 || !en || en->h.kind != TKC_ENAME || en->local || strcmp(en->name->data, "Vector") != 0)
            return 0;
        for (i = 0; i < 3; i++) {
            if (!const_default(c->args[i], &x) || x.ty != TKT_TIR_DOUBLE)
                return 0;
            v->vec[i] = (float)x.num;
        }
        v->ty = TKT_TIR_VECTOR;
        return 1;
    }
    default:
        return 0;
    }
}

static int add_default(tkt_AotFieldFact *ff, const char *path, const DefVal *v)
{
    tkt_TirDefault *d = (tkt_TirDefault *)realloc(ff->defs, (ff->ndefs + 1u) * sizeof *d);
    if (!d)
        return 0;
    ff->defs = d;
    d += ff->ndefs;
    memset(d, 0, sizeof *d);
    if ((d->path = dup_cstr(path)) == NULL)
        return 0;
    d->ty = v->ty;
    d->num = v->num;
    d->i64 = v->i64;
    d->b = v->b;
    memcpy(d->vec, v->vec, sizeof d->vec);
    ff->ndefs++;
    return 1;
}

/* The default val of the property ff, or of the property path inside it, of
   type ty: 0 when only running the program tells it. */
static int extract_default(K *k, const tkc_Node *val, Ty *t, uint8_t ty, const char *path, tkt_AotFieldFact *ff)
{
    DefVal v;
    const tkc_ECall *c;
    const Class *cls;
    uint32_t i, j;
    while (val->kind == TKC_EPAREN)
        val = ((const tkc_EUnary *)val)->e;
    t = tresolve(k, t);
    if (ty != TKT_TIR_STRUCT && t->k != K_CLASS)
        return const_default(val, &v) && v.ty == ty && add_default(ff, path, &v);
    /* Type(name: constant, ...), which starts from Type's own defaults. */
    if (val->kind != TKC_ECALL || t->k != K_CLASS)
        return 0;
    c = (const tkc_ECall *)val;
    cls = t->u.cls.c;
    if (!c->fn || c->fn->kind != TKC_ENAME || strcmp(((const tkc_EName *)c->fn)->name->data, cls->name->s) != 0 ||
        cls->parent || cls->openparent)
        return 0;
    for (i = 0; i < cls->nmem; i++)
        if (cls->mems[i].kind == M_INIT)
            return 0;
    for (i = 0; i < c->n; i++) {
        const Mem *m = NULL;
        char sub[256];
        Ty *mt;
        if (!c->labels || !c->labels[i])
            return 0;
        for (j = 0; j < cls->nmem && !m; j++)
            if (cls->mems[j].kind == M_PROP && strcmp(cls->mems[j].name->s, c->labels[i]->data) == 0)
                m = &cls->mems[j];
        if (!m || (size_t)snprintf(sub, sizeof sub, "%s%s%s", path, *path ? "." : "", m->name->s) >= sizeof sub)
            return 0;
        mt = tresolve(k, m->t);
        if (!extract_default(k, c->args[i], mt,
                             mt->k == K_CLASS && mt->u.cls.c->is_value ? (uint8_t)TKT_TIR_STRUCT : ty_to_tir(k, mt), sub, ff))
            return 0;
    }
    return 1;
}

static int add_host_fn_fact(K *k, tkt_AotFacts *out, uint32_t *cap,
                            const char *modname, const char *memname, const Fn *fn)
{
    uint32_t i;
    tkt_AotHostFnFact *hf;
    if (!fn)
        return 1;
    /* Deduplicate by (module_name, member_name). */
    for (i = 0; i < out->nhost_fns; i++) {
        if (strcmp(out->host_fns[i].module_name, modname) == 0 &&
            strcmp(out->host_fns[i].member_name, memname) == 0)
            return 1;
    }
    if (out->nhost_fns == *cap) {
        uint32_t nc = *cap ? *cap * 2 : 16;
        tkt_AotHostFnFact *nv = (tkt_AotHostFnFact *)realloc(out->host_fns, (size_t)nc * sizeof *nv);
        if (!nv)
            return 0;
        out->host_fns = nv;
        *cap = nc;
    }
    hf = &out->host_fns[out->nhost_fns];
    memset(hf, 0, sizeof *hf);
    hf->module_name = dup_cstr(modname);
    hf->member_name = dup_cstr(memname);
    if (!hf->module_name || !hf->member_name) {
        free(hf->module_name);
        free(hf->member_name);
        return 0;
    }
    hf->nparams = (uint8_t)(fn->par.n <= 16 ? fn->par.n : 16);
    hf->nreq = (uint8_t)(fn->nreq <= 16 ? fn->nreq : 16);
    for (i = 0; i < hf->nparams; i++)
        hf->param_types[i] = ty_to_tir(k, fn->par.v[i]);
    if (fn->ret.n == 0 && fn->ret.tail == NULL) {
        hf->nrets = 0;
        hf->ret_type = TKT_TIR_NIL;
    } else if (fn->ret.n == 1 && fn->ret.tail == NULL) {
        hf->nrets = 1;
        hf->ret_type = ty_to_tir(k, fn->ret.v[0]);
    } else {
        hf->nrets = 2;
        hf->ret_type = TKT_TIR_ANY;
    }
    hf->is_pure = (fn->attrs & FN_PURE) != 0;
    hf->is_nothrow = (fn->attrs & FN_NOTHROW) != 0 || hf->is_pure;
    out->nhost_fns++;
    return 1;
}

static int scan_shape_host_fns(K *k, tkt_AotFacts *out, uint32_t *cap,
                               const char *modname, const Shape *sh)
{
    uint32_t i;
    if (!sh)
        return 1;
    for (i = 0; i < sh->n; i++) {
        Ty *ft = tresolve(k, sh->f[i].t);
        if (!ft || !sh->f[i].name)
            continue;
        if (ft->k == K_FUNC && ft->u.fn) {
            if (!add_host_fn_fact(k, out, cap, modname, sh->f[i].name->s, ft->u.fn))
                return 0;
        }
    }
    return 1;
}

static int class_is_subclassed(K *k, const Class *target)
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

int tkt_export_aot_facts(tkt_Checker *K, const char *chunkname, tkt_AotFacts *out)
{
    File *f, *target = NULL;
    uint32_t fn_cap = 0, ext_cap = 0, cls_cap = 0, arr_cap = 0;
    const Class **cls_ptrs = NULL;
    uint32_t ci;

    memset(out, 0, sizeof *out);
    if (!K || !chunkname)
        return 1;

    for (f = K->files; f; f = f->next) {
        if (!f->dead && f->chunk && strcmp(f->chunk, chunkname) == 0) {
            target = f;
            break;
        }
    }
    if (!target)
        return 1;

    /* 1. Export closed-world class & struct declarations first so functions
          and nested struct fields can reference class indices directly. */
    if (target->types) {
        uint32_t i;
        for (i = 0; i <= target->tmask; i++) {
            TypeDef *td;
            for (td = target->types[i]; td; td = td->next) {
                tkt_AotClassFact *cf;
                unsigned line = 0, col = 0;
                if (!td->cls || td->cls->kind != C_CLASS || td->cls->file != target)
                    continue;
                if (out->nclasses == cls_cap) {
                    uint32_t nc = cls_cap ? cls_cap * 2 : 8;
                    tkt_AotClassFact *nv = (tkt_AotClassFact *)realloc(out->classes, (size_t)nc * sizeof *nv);
                    const Class **np = (const Class **)realloc((void *)cls_ptrs, (size_t)nc * sizeof *np);
                    if (!nv || !np) {
                        if (nv) out->classes = nv;
                        if (np) cls_ptrs = np;
                        goto oom;
                    }
                    out->classes = nv;
                    cls_ptrs = np;
                    cls_cap = nc;
                }
                cf = &out->classes[out->nclasses];
                memset(cf, 0, sizeof *cf);
                cf->chunkname = dup_cstr(target->chunk);
                cf->name = td->name ? dup_cstr(td->name->s) : NULL;
                if (!cf->chunkname || !cf->name)
                    goto oom;
                tkt_where(&target->S, td->pos, &line, &col);
                cf->linedefined = (uint32_t)line;
                cf->parent_class = -1;
                cf->has_open_parent = td->cls->openparent != 0;
                cf->has_deinit = (td->cls->decl && td->cls->decl->info && td->cls->decl->info->hasdeinit) ? 1 : 0;
                cf->has_sub = (td->cls->decl && td->cls->decl->info && td->cls->decl->info->hassub) ? 1 : 0;
                cf->is_value = td->cls->is_value != 0;
                cf->is_public = td->ispublic != 0;
                cf->is_leaf = cf->is_value || (!cf->has_open_parent && !class_is_subclassed(K, td->cls));
                cls_ptrs[out->nclasses] = td->cls;
                out->nclasses++;
            }
        }
    }

    /* 1b. Populate parent links, fields, and methods for each exported class. */
    for (ci = 0; ci < out->nclasses; ci++) {
        const Class *cls = cls_ptrs[ci];
        tkt_AotClassFact *cf = &out->classes[ci];
        uint32_t mi, nf = 0, nm = 0;
        if (cls->parent) {
            cf->parent_class = find_class_idx(cls_ptrs, out->nclasses, cls->parent);
            if (cf->parent_class < 0)
                cf->has_open_parent = 1; /* external parent */
        }
        for (mi = 0; mi < cls->nmem; mi++) {
            if (cls->mems[mi].kind == M_PROP) nf++;
            else if (cls->mems[mi].kind == M_METHOD || cls->mems[mi].kind == M_INIT) nm++;
        }
        if (nf > 0) {
            cf->fields = (tkt_AotFieldFact *)calloc(nf, sizeof(tkt_AotFieldFact));
            if (!cf->fields)
                goto oom;
            for (mi = 0; mi < cls->nmem; mi++) {
                const Mem *m = &cls->mems[mi];
                tkt_AotFieldFact *ff;
                int16_t ncls = -1;
                if (m->kind != M_PROP || !m->name)
                    continue;
                ff = &cf->fields[cf->nfields];
                ff->name = dup_cstr(m->name->s);
                if (!ff->name)
                    goto oom;
                ff->ty = ty_to_tir_ext(K, m->t, cls_ptrs, out->nclasses, &ncls, NULL);
                ff->nested_class = (ncls >= 0 && (ff->ty == TKT_TIR_STRUCT || ff->ty == TKT_TIR_TABLE)) ? ncls : -1;
                if (m->m && m->m->value && !extract_default(K, m->m->value, m->t, ff->ty, "", ff))
                    cf->runs_defaults = 1;
                cf->nfields++;
            }
        }
        if (!cf->is_value && cf->is_leaf && cls->parent == NULL && cf->nfields > 0 &&
            !cf->has_deinit && !cf->has_sub) {
            uint32_t fi;
            int ok = 1;
            for (fi = 0; fi < cf->nfields; fi++) {
                uint8_t ft = cf->fields[fi].ty;
                if (ft != TKT_TIR_DOUBLE && ft != TKT_TIR_INT && ft != TKT_TIR_BOOL &&
                    ft != TKT_TIR_VECTOR && ft != TKT_TIR_STRUCT) {
                    ok = 0;
                    break;
                }
            }
            cf->is_struct_eligible = (uint8_t)ok;
        }
        if (nm > 0) {
            cf->methods = (tkt_AotMethodFact *)calloc(nm, sizeof(tkt_AotMethodFact));
            if (!cf->methods)
                goto oom;
            for (mi = 0; mi < cls->nmem; mi++) {
                const Mem *m = &cls->mems[mi];
                tkt_AotMethodFact *mf;
                unsigned mline = 0, mcol = 0;
                if ((m->kind != M_METHOD && m->kind != M_INIT) || !m->name || !m->m || !m->m->f)
                    continue;
                mf = &cf->methods[cf->nmethods];
                mf->name = dup_cstr(m->kind == M_INIT ? "__init" : m->name->s);
                if (!mf->name)
                    goto oom;
                tkt_where(&target->S, m->m->f->pos, &mline, &mcol);
                mf->linedefined = (uint32_t)mline;
                cf->nmethods++;
            }
        }
    }

    /* 2. Export per-function type, struct/array, and effect facts for every checked function in target. */
    if (K->fns.k) {
        uint32_t slot;
        for (slot = 0; slot <= K->fns.mask; slot++) {
            const tkc_Func *decl = (const tkc_Func *)K->fns.k[slot];
            Fn *fn = (Fn *)K->fns.v[slot];
            Summary *s;
            tkt_AotFnFact *ff;
            unsigned line = 0, col = 0;
            uint32_t i;

            if (!decl || !fn || fn->declfile != target)
                continue;
            s = (Summary *)pget(&K->summaries, decl);

            if (out->nfns == fn_cap) {
                uint32_t nc = fn_cap ? fn_cap * 2 : 16;
                tkt_AotFnFact *nv = (tkt_AotFnFact *)realloc(out->fns, (size_t)nc * sizeof *nv);
                if (!nv)
                    goto oom;
                out->fns = nv;
                fn_cap = nc;
            }
            ff = &out->fns[out->nfns];
            memset(ff, 0, sizeof *ff);
            ff->ret_class = -1;
            ff->owner_class = -1;
            for (i = 0; i < 16; i++)
                ff->param_class[i] = -1;
            ff->chunkname = dup_cstr(target->chunk);
            ff->name = fn->name ? dup_cstr(fn->name->s) : NULL;
            if (!ff->chunkname)
                goto oom;
            tkt_where(&target->S, decl->pos, &line, &col);
            ff->linedefined = (uint32_t)line;
            ff->nparams = (uint8_t)(fn->par.n <= 16 ? fn->par.n : 16);
            for (i = 0; i < ff->nparams; i++) {
                ff->param_types[i] = ty_to_tir_ext(K, fn->par.v[i], cls_ptrs, out->nclasses,
                                                   &ff->param_class[i], &ff->param_is_arr[i]);
            }
            if (fn->ret.n == 0 && fn->ret.tail == NULL) {
                ff->nrets = 0;
                ff->ret_type = TKT_TIR_NIL;
            } else if (fn->ret.n == 1 && fn->ret.tail == NULL) {
                ff->nrets = 1;
                ff->ret_type = ty_to_tir_ext(K, fn->ret.v[0], cls_ptrs, out->nclasses,
                                             &ff->ret_class, &ff->ret_is_arr);
            } else if (fn->ret.n == 0 && fn->ret.tail != NULL) {
                /* Unannotated return type: let TIR specialization infer void / single / multi from RET ops. */
                ff->nrets = 0;
                ff->ret_type = TKT_TIR_ANY;
            } else {
                ff->nrets = 2;
                ff->ret_type = TKT_TIR_ANY;
            }
            ff->is_pure = (fn->attrs & FN_PURE) != 0;
            ff->is_nothrow = (fn->attrs & FN_NOTHROW) != 0 || ff->is_pure ||
                             (s && s->solved && (s->effects & (SUMMARY_THROWS | SUMMARY_UNKNOWN_CALL | SUMMARY_UNKNOWN_DISPATCH)) == 0 && !s->declaredthrows);
            ff->is_bounded = (fn->attrs & FN_BOUNDED) != 0 ||
                             (s && s->solved && (s->effects & (SUMMARY_UNBOUNDED | SUMMARY_RECURSIVE | SUMMARY_CALLS_UNBOUNDED | SUMMARY_UNKNOWN_CALL | SUMMARY_UNKNOWN_DISPATCH)) == 0);
            ff->is_async = fn->async || (s && s->declaredasync);
            ff->may_suspend = ff->is_async ||
                              (!ff->is_pure && (!s || !s->solved || (s->effects & (SUMMARY_SUSPENDS | SUMMARY_UNKNOWN_CALL | SUMMARY_UNKNOWN_DISPATCH)) != 0));
            ff->is_recursive = (s && (s->effects & SUMMARY_RECURSIVE) != 0);
            ff->is_method = fn->method != 0;
            ff->forbid_alloc = (uint8_t)fn_has_forbid(fn, K->a_alloc);
            ff->is_public = (uint8_t)fn_is_exported(K, target, fn);
            if (ff->is_method && ff->nparams > 0 && !ff->param_is_arr[0])
                ff->owner_class = ff->param_class[0];
            out->nfns++;
        }
    }

    /* 3. Export host module & global function signatures (from types.tork) for C-header matching. */
    {
        Import *im;
        for (im = target->imports; im; im = im->next) {
            Ty *mt = im->module ? tresolve(K, im->module) : NULL;
            if (mt && mt->k == K_TABLE && mt->u.tab && im->name) {
                if (!scan_shape_host_fns(K, out, &ext_cap, im->name->s, mt->u.tab))
                    goto oom;
            }
        }
        if (target->env) {
            if (!scan_shape_host_fns(K, out, &ext_cap, "", target->env))
                goto oom;
        }
    }

    /* 4. Export local typed array hints (`var xs: [ValueClass|Double|Int] = []`) for packed-array lowering. */
    if (K->vars.k) {
        uint32_t slot;
        for (slot = 0; slot <= K->vars.mask; slot++) {
            const tkc_Local *loc = (const tkc_Local *)K->vars.k[slot];
            const Var *v = (const Var *)K->vars.v[slot];
            int16_t acls = -1;
            uint8_t is_arr = 0;
            unsigned line = 0, col = 0;
            if (!loc || !v || v->file != target)
                continue;
            (void)ty_to_tir_ext(K, v->decl ? v->decl : v->t, cls_ptrs, out->nclasses, &acls, &is_arr);
            if (!is_arr || !tkt_packed_is_valid(acls))
                continue;
            tkt_where(&target->S, v->defpos, &line, &col);
            if (line == 0)
                continue;
            if (out->narr_hints == arr_cap) {
                uint32_t nc = arr_cap ? arr_cap * 2 : 8;
                tkt_AotLocalArrFact *nv = (tkt_AotLocalArrFact *)realloc(out->arr_hints, (size_t)nc * sizeof *nv);
                if (!nv)
                    goto oom;
                out->arr_hints = nv;
                arr_cap = nc;
            }
            out->arr_hints[out->narr_hints].line = (uint32_t)line;
            out->arr_hints[out->narr_hints].class_idx = acls;
            out->narr_hints++;
        }
    }

    free((void *)cls_ptrs);
    return 1;

oom:
    free((void *)cls_ptrs);
    tkt_free_aot_facts(out);
    return 0;
}

void tkt_free_aot_facts(tkt_AotFacts *facts)
{
    uint32_t i, j;
    if (!facts)
        return;
    for (i = 0; i < facts->nfns; i++) {
        free(facts->fns[i].chunkname);
        free(facts->fns[i].name);
    }
    free(facts->fns);
    for (i = 0; i < facts->nhost_fns; i++) {
        free(facts->host_fns[i].module_name);
        free(facts->host_fns[i].member_name);
    }
    free(facts->host_fns);
    for (i = 0; i < facts->nclasses; i++) {
        free(facts->classes[i].chunkname);
        free(facts->classes[i].name);
        for (j = 0; j < facts->classes[i].nfields; j++)
            tkt_tir_freefield(facts->classes[i].fields[j].name, facts->classes[i].fields[j].defs,
                              facts->classes[i].fields[j].ndefs);
        free(facts->classes[i].fields);
        for (j = 0; j < facts->classes[i].nmethods; j++)
            free(facts->classes[i].methods[j].name);
        free(facts->classes[i].methods);
    }
    free(facts->classes);
    free(facts->arr_hints);
    memset(facts, 0, sizeof *facts);
}
