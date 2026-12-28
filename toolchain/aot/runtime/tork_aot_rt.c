/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Tork AOT runtime support library (libtork_aot.a).
** Provides module initialization, upvalues, closures, labeled calls,
** __namecall, TOBJ class layout caching, TRY protection, and slow paths
** over libtork internals without modifying libtork/src/vm/.
*/
#define TORK_AOT_INLINE_VM 1
#include "tork_aot.h"
#include "tork_lib.h"
#include "tk_vmops.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Module state lifetime (destructor frees only non-GC C allocations) ---- */

static void modstate_dtor(void *payload)
{
    tka_ModState *ms = *(tka_ModState **)payload;
    uint32_t i, j;
    if (!ms)
        return;
    free(ms->strings);
    if (ms->protos) {
        for (i = 0; i < ms->nprotos; i++) {
            tka_ProtoState *ps = &ms->protos[i];
            free(ps->k);
            free(ps->caches);
            free(ps->imports);
            if (ps->jumps) {
                for (j = 0; j < ps->njumps; j++)
                    free(ps->jumps[j]);
                free(ps->jumps);
            }
        }
        free(ms->protos);
    }
    free(ms);
}

static void init_simple_k(tka_ModState *ms, const tka_SimpleKDesc *d, tk_Value *out)
{
    switch (d->kind) {
    case TKA_KNIL:
        tki_setnil(out);
        break;
    case TKA_KFALSE:
        tki_setbool(out, 0);
        break;
    case TKA_KTRUE:
        tki_setbool(out, 1);
        break;
    case TKA_KNUMBER: {
        double num;
        memcpy(&num, &d->num_bits, 8);
        tki_setnum(out, num);
        break;
    }
    case TKA_KINTEGER:
        tki_setint(out, d->i64);
        break;
    case TKA_KVECTOR: {
        float v[3];
        memcpy(&v[0], &d->vec_bits[0], 4);
        memcpy(&v[1], &d->vec_bits[1], 4);
        memcpy(&v[2], &d->vec_bits[2], 4);
        tki_setvec(out, v[0], v[1], v[2]);
        break;
    }
    case TKA_KSTRING:
        tki_setstr(out, ms->strings[d->str_idx]);
        break;
    default:
        tki_setnil(out);
        break;
    }
}

/* Builds or retrieves the per-state tka_ModState anchored in the registry.
   All GC-collectable objects (interned strings and template tables) are also
   stored in a registry anchor table so generational minor GC stays intact. */
static tka_ModState *get_or_init_modstate(tk_State *L, const tka_ModuleDesc *desc)
{
    tka_ModState *ms;
    tki_Table *anchor;
    uint32_t i, j, anchor_idx = 1;
    tka_ModState **ud;

    if (tk_rawgetp(L, TK_REGISTRYINDEX, (void *)(uintptr_t)desc) == TK_TTABLE) {
        tk_rawgeti(L, -1, 1);
        ud = (tka_ModState **)tk_touserdata(L, -1);
        ms = ud ? *ud : NULL;
        tk_pop(L, 2);
        if (ms)
            return ms;
    } else {
        tk_pop(L, 1);
    }

    tk_createtable(L, (int)(desc->nstrings + desc->nprotos * 4 + 4), 0);
    anchor = tki_tabv(L->top - 1);

    ud = (tka_ModState **)tk_newuserdatadtor(L, sizeof(tka_ModState *), modstate_dtor);
    *ud = NULL;
    tk_rawseti(L, -2, anchor_idx++);

    ms = (tka_ModState *)calloc(1, sizeof(tka_ModState));
    if (!ms)
        tki_runerror(L, "not enough memory");
    *ud = ms;
    ms->desc = desc;
    ms->nstrings = desc->nstrings;
    ms->nprotos = desc->nprotos;

    if (desc->nstrings > 0) {
        ms->strings = (tki_String **)calloc(desc->nstrings, sizeof(tki_String *));
        if (!ms->strings)
            tki_runerror(L, "not enough memory");
        for (i = 0; i < desc->nstrings; i++) {
            tki_String *s = tki_newlstr(L, desc->strings[i].data, desc->strings[i].len);
            tk_Value sv;
            ms->strings[i] = s;
            tki_setstr(&sv, s);
            tki_settab(L->top, anchor);
            L->top++;
            *L->top++ = sv;
            tk_rawseti(L, -2, anchor_idx++);
            tk_pop(L, 1);
        }
    }

    if (desc->nprotos > 0) {
        ms->protos = (tka_ProtoState *)calloc(desc->nprotos, sizeof(tka_ProtoState));
        if (!ms->protos)
            tki_runerror(L, "not enough memory");
    }

    for (i = 0; i < desc->nprotos; i++) {
        const tka_ProtoDesc *pd = &desc->protos[i];
        tka_ProtoState *ps = &ms->protos[i];
        uint32_t nimp = 0, njmp = 0, imp_cur = 0, jmp_cur = 0;
        ps->desc = pd;
        ps->mod = ms;
        ps->nk = pd->nconsts;
        ps->ncaches = pd->ncaches;
        if (pd->ncaches > 0) {
            ps->caches = (uint16_t *)calloc(pd->ncaches, sizeof(uint16_t));
            if (!ps->caches)
                tki_runerror(L, "not enough memory");
        }
        for (j = 0; j < pd->nconsts; j++) {
            if (pd->consts[j].kind == TKA_KIMPORT) nimp++;
            else if (pd->consts[j].kind == TKA_KJUMPS) njmp++;
        }
        if (nimp > 0) {
            ps->imports = (tki_Import *)calloc(nimp, sizeof(tki_Import));
            if (!ps->imports)
                tki_runerror(L, "not enough memory");
            ps->nimports = nimp;
        }
        if (njmp > 0) {
            ps->jumps = (tki_JumpMap **)calloc(njmp, sizeof(tki_JumpMap *));
            if (!ps->jumps)
                tki_runerror(L, "not enough memory");
            ps->njumps = njmp;
        }
        if (pd->nconsts > 0) {
            ps->k = (tk_Value *)calloc(pd->nconsts, sizeof(tk_Value));
            if (!ps->k)
                tki_runerror(L, "not enough memory");
        }
        for (j = 0; j < pd->nconsts; j++) {
            const tka_KDesc *kd = &pd->consts[j];
            tk_Value *kv = &ps->k[j];
            switch (kd->kind) {
            case TKA_KNIL:
                tki_setnil(kv);
                break;
            case TKA_KFALSE:
                tki_setbool(kv, 0);
                break;
            case TKA_KTRUE:
                tki_setbool(kv, 1);
                break;
            case TKA_KNUMBER: {
                double num;
                memcpy(&num, &kd->num_bits, 8);
                tki_setnum(kv, num);
                break;
            }
            case TKA_KINTEGER:
                tki_setint(kv, kd->i64);
                break;
            case TKA_KVECTOR: {
                float v[3];
                memcpy(&v[0], &kd->vec_bits[0], 4);
                memcpy(&v[1], &kd->vec_bits[1], 4);
                memcpy(&v[2], &kd->vec_bits[2], 4);
                tki_setvec(kv, v[0], v[1], v[2]);
                break;
            }
            case TKA_KSTRING:
                tki_setstr(kv, ms->strings[kd->str_idx]);
                break;
            case TKA_KIMPORT: {
                tki_Import *im = &ps->imports[imp_cur++];
                uint8_t m;
                tki_setnil(&im->value);
                im->env = NULL;
                im->n = kd->imp_n;
                im->pad = 0;
                for (m = 0; m < 3; m++) {
                    im->name[m] = m < kd->imp_n ? ms->strings[kd->imp_names[m]] : NULL;
                    im->hint[m] = 0;
                }
                tki_setlud(kv, im, 0);
                break;
            }
            case TKA_KTEMPLATE: {
                uint32_t f;
                tki_Table *t = tki_newtable(L, 0, kd->tmpl_nfields);
                tki_settab(kv, t);
                /* Anchor template table in registry immediately so GC keeps it alive. */
                tki_settab(L->top, anchor);
                L->top++;
                tki_settab(L->top, t);
                L->top++;
                tk_rawseti(L, -2, anchor_idx++);
                tk_pop(L, 1);
                for (f = 0; f < kd->tmpl_nfields; f++) {
                    tki_String *key = ms->strings[kd->tmpl_fields[f].key_str];
                    tk_Value val;
                    init_simple_k(ms, &kd->tmpl_fields[f].val, &val);
                    if (tki_isnil(&val))
                        tki_settab(&val, t);
                    *tki_tsetstr(L, t, key) = val;
                    tki_barrierobj(L->g, &t->h, &key->h);
                    tki_barriert(L->g, t, &val);
                }
                for (f = 0; f < tki_nodecap(t); f++) {
                    if (t->nodes[f].val.tag == TKI_TTABLE && tki_tabv(&t->nodes[f].val) == t)
                        tki_setnil(&t->nodes[f].val);
                }
                t->flags |= TKI_TF_READONLY;
                break;
            }
            case TKA_KJUMPS: {
                uint32_t e, pos;
                tki_JumpMap *jm = (tki_JumpMap *)calloc(1, TKI_JUMPMAPSIZE(kd->jump_nentries ? kd->jump_nentries : 1));
                if (!jm)
                    tki_runerror(L, "not enough memory");
                jm->n = kd->jump_nentries;
                jm->pad = 0;
                for (e = 0; e < kd->jump_nentries; e++) {
                    tki_JumpEntry ent;
                    memset(&ent, 0, sizeof ent);
                    init_simple_k(ms, &kd->jump_entries[e].key, &ent.key);
                    ent.off = kd->jump_entries[e].target_bb;
                    ent.hash = ent.key.tag == TKI_TSTRING ? tki_strv(&ent.key)->hash : 0;
                    for (pos = e; pos > 0 && tki_jumpcmp(&ent.key, ent.hash, &jm->e[pos - 1]) < 0; pos--)
                        jm->e[pos] = jm->e[pos - 1];
                    jm->e[pos] = ent;
                }
                ps->jumps[jmp_cur++] = jm;
                tki_setlud(kv, jm, 0);
                break;
            }
            default:
                tki_setnil(kv);
                break;
            }
        }
    }

    tk_rawsetp(L, TK_REGISTRYINDEX, (void *)(uintptr_t)desc);
    /* Register ms pointer in _AOT_MODS so AOT frames can be safely identified. */
    tkL_findtable(L, TK_REGISTRYINDEX, "_AOT_MODS", 8);
    tk_pushboolean(L, 1);
    tk_rawsetp(L, -2, ms);
    tk_pop(L, 1);
    /* Cache genuine stdlib String.format closure pointer when String table matches stock builtins. */
    ms->std_str_format = NULL;
    if (L->gt && L->g->builtins[1].obj != NULL) {
        const tk_Value *sv = tki_tgetstr(L->gt, tki_newlstr(L, "String", 6));
        if (sv->tag == TKI_TTABLE) {
            const tki_Table *st = tki_tabv(sv);
            const tk_Value *bv = tki_tgetstr(st, tki_newlstr(L, "bytes", 5));
            const tk_Value *fv = tki_tgetstr(st, tki_newlstr(L, "format", 6));
            if (bv->tag == TKI_TFUNCTION && bv->u.obj == L->g->builtins[1].obj &&
                fv->tag == TKI_TFUNCTION && tki_clv(fv)->isc) {
                const tki_CClosure *fc = (const tki_CClosure *)tki_clv(fv);
                if (fc->nupvals == 0 && fc->name && strcmp(fc->name, "format") == 0)
                    ms->std_str_format = fv->u.obj;
            }
        }
    }
    return ms;
}

static void aot_info(const tki_CClosure *cl, tk_Debug *ar)
{
    const tka_ModuleDesc *d = ((const tka_ModState *)cl->up[cl->nupvals - 1].u.ptr)->desc;
    uint32_t i;
    ar->source = d->chunkname ? d->chunkname : "?";
    for (i = 0; i < d->nprotos; i++) {
        if (d->protos[i].entry == cl->f) {
            ar->linedefined = (int)d->protos[i].linedefined;
            ar->nparams = d->protos[i].nparams;
            ar->isvararg = (d->protos[i].flags & TK_PF_VARARG) != 0;
        }
    }
}

int tka_init_module_env(tk_State *L, const tka_ModuleDesc *desc, int env_idx)
{
    tka_ModState *ms = get_or_init_modstate(L, desc);
    const tka_ProtoDesc *mp = &desc->protos[desc->main_proto];
    tki_Table *env = L->gt;
    tki_CClosure *cl;
    if (env_idx != TK_GLOBALSINDEX) {
        int abs_idx = tk_absindex(L, env_idx);
        if (tk_istable(L, abs_idx))
            env = tki_tabv(L->stack + L->ci->base + abs_idx - 1);
    }
    L->g->aotinfo = aot_info;
    cl = tki_newcclosure(L, mp->entry, mp->name, 1);
    cl->isc = TKI_AOT;
    cl->cont = mp->cont;
    cl->env = env;
    tki_setlud(&cl->up[0], ms, 0);
    tki_checkstack(L, 1);
    tki_setobj(L->top, cl, TKI_TFUNCTION);
    L->top++;
    return TK_OK;
}

int tka_init_module(tk_State *L, const tka_ModuleDesc *desc)
{
    return tka_init_module_env(L, desc, TK_GLOBALSINDEX);
}

/* ---- Frame entry & return ---- */

/* Frame layout on L->stack (meta slots and varargs sit BELOW ci->base so
   VARARG a=maxregs and MULTRET calls above maxregs never collide with them):
     ci->func       : this CClosure
     ci->func + 1   : yield_state (int64)
     ci->func + 2   : cur_line (int64)
     ci->func + 3 .. + 4 * npath  : element paths being written (tka_path_open)
     .. ci->base - 1 : varargs (count = ci->base - ci->func - 3 - 4 * npath)
     ci->base .. ci->base + maxregs - 1 : R(0) .. R(maxregs-1) */
tk_Value *tka_enter(tk_State *L, uint8_t nparams, uint8_t maxregs, int is_vararg, uint32_t linedef, uint32_t npath)
{
    tki_Frame *ci = L->ci;
    uint32_t fi = ci->func;
    tk_Value *args = L->stack + ci->base;
    int nargs = (int)(L->top - args);
    int nvar, shift, need, i;
    tk_Value *base;

    if (nargs < 0)
        nargs = 0;
    nvar = (is_vararg && nargs > (int)nparams) ? (nargs - (int)nparams) : 0;
    shift = 2 + 4 * (int)npath + nvar;
    need = shift + (int)maxregs + nargs + 4;

    if (L->stacklast - (L->stack + fi + 1) <= (ptrdiff_t)need) {
        tki_growstack(L, need + nargs);
        ci = L->ci;
    }
    args = L->stack + fi + 1;
    base = args + shift;

    /* Move fixed params up into base[0..nfixed-1] (backwards to handle overlap). */
    {
        int nfixed = nargs < (int)nparams ? nargs : (int)nparams;
        tk_Value *from = args;
        if (nvar && nfixed > shift - nvar) {
            /* The varargs move down, across the fixed parameters' new place. */
            from = base + maxregs;
            for (i = nargs - 1; i >= 0; i--)
                from[i] = args[i];
        }
        for (i = nfixed - 1; i >= 0; i--)
            base[i] = from[i];
        for (i = nvar - 1; i >= 0; i--)
            base[i - nvar] = from[(int)nparams + i];
        for (i = 2; i < shift - nvar; i++)
            tki_setnil(args + i);
        for (i = nfixed; i < (int)maxregs; i++)
            tki_setnil(base + i);
    }
    tki_setint(args + 0, 0);
    tki_setint(args + 1, (int64_t)linedef);
    ci->base = fi + 1u + (uint32_t)shift;
    ci->top = ci->base + (uint32_t)maxregs;
    L->top = L->stack + ci->top;
    return base;
}

int tka_return(tk_State *L, uint8_t a, uint8_t b, int close_uv)
{
    tk_Value *base = L->stack + L->ci->base;
    int nret = b > 0 ? (int)b - 1 : (int)(L->top - (base + a));
    if (nret < 0)
        nret = 0;
    if (close_uv && tki_unlikely(L->openupval != NULL) && L->openupval->v >= base)
        tki_closeupvals(L, base);
    L->top = base + a + nret;
    return nret;
}

/* ---- Protected TRY execution loop ---- */

typedef struct TryRunArg {
    tka_TryBodyFn body;
    tka_ProtoState *ps;
    tka_TryCtx *ctx;
} TryRunArg;

static void try_run_tramp(tk_State *L, void *ud)
{
    TryRunArg *arg = (TryRunArg *)ud;
    arg->ctx->result = arg->body(L, arg->ps, arg->ctx);
}

int tka_run_protected(tk_State *L, tka_TryBodyFn body, tka_ProtoState *ps,
                      int init_state, int init_status, uint32_t frame_top)
{
    uint32_t my_ci = (uint32_t)(L->ci - L->frames);
    uint32_t my_nh = L->nhandlers;
    uint16_t my_nccalls = L->nccalls;
    uint16_t my_baseccalls = L->baseccalls;
    tka_TryCtx ctx;
    TryRunArg arg;

    ctx.state = init_state;
    ctx.status = init_status;
    ctx.is_catch = 0;
    ctx.handler_bb = -1;
    ctx.try_reg = 0;
    ctx.result = 0;

    arg.body = body;
    arg.ps = ps;
    arg.ctx = &ctx;

    for (;;) {
        int st = tki_protect(L, try_run_tramp, &arg);
        if (st == TK_OK)
            return ctx.result;
        if (st == TK_ERRABORT || ctx.handler_bb < 0)
            tki_throw(L, st);
        /* Caught by this AOT frame's active TRY handler. */
        {
            tk_Value err = tki_errvalue(L, st);
            tki_Frame *ci = L->frames + my_ci;
            tk_Value *base = L->stack + ci->base;
            if (L->g->cb.debugprotectederror) {
                L->nccalls = my_nccalls;
                L->baseccalls = my_baseccalls;
                L->g->cb.debugprotectederror(L);
            }
            while (L->nhandlers > my_nh)
                L->nhandlers--;
            tki_closeupvals(L, base + ctx.try_reg);
            L->ci = ci;
            ci->flags &= (uint8_t)~TKI_FR_HANDLE;
            L->nccalls = my_nccalls;
            L->baseccalls = my_baseccalls;
            L->status = TK_OK;
            base[ctx.try_reg] = err;
            L->top = base + (frame_top > ci->top - ci->base ? frame_top : ci->top - ci->base);
            ctx.state = ctx.handler_bb;
            ctx.status = TK_OK;
            ctx.is_catch = 1;
            ctx.handler_bb = -1;
        }
    }
}

/* ---- Closures & upvalues ---- */

void tka_closure(tk_State *L, tka_ProtoState *ps, uint32_t child_idx, uint8_t a)
{
    tka_ModState *ms = ps->mod;
    uint32_t cpid = ps->desc->children[child_idx];
    const tka_ProtoDesc *cd = &ms->desc->protos[cpid];
    tki_CClosure *parent = (tki_CClosure *)tki_clv(L->stack + L->ci->func);
    tki_CClosure *ncl;
    tk_Value *base = L->stack + L->ci->base;
    uint8_t j;

    ncl = tki_newcclosure(L, cd->entry, cd->name, (int)cd->nupvals + 1);
    ncl->isc = TKI_AOT;
    ncl->cont = cd->cont;
    ncl->env = parent->env;
    /* Store closure first so self-recursive local functions capture themselves. */
    tki_setobj(base + a, ncl, TKI_TFUNCTION);
    for (j = 0; j < cd->nupvals; j++) {
        uint8_t kind = cd->upvals[j].kind;
        uint8_t idx = cd->upvals[j].idx;
        if (kind == 1) { /* TK_UPVAL: by-value copy */
            ncl->up[j] = base[idx];
        } else if (kind == 2) { /* TK_UPUP: parent's upvalue */
            ncl->up[j] = parent->up[idx];
        } else { /* TK_UPREF: shared open box */
            tki_Upval *uv = tki_findupval(L, base + idx);
            tki_setobj(&ncl->up[j], uv, TKI_TUPVAL);
        }
    }
    tki_setlud(&ncl->up[cd->nupvals], ms, 0);
    tka_gccheck(L);
}

/* ---- Globals & import paths ---- */

void tka_gget(tk_State *L, tka_ProtoState *ps, uint8_t a, uint32_t kidx, uint32_t cslot)
{
    tki_CClosure *cl = (tki_CClosure *)tki_clv(L->stack + L->ci->func);
    tki_Table *env = cl->env;
    const tk_Value *key = &ps->k[kidx];
    const tki_Node *n = &env->nodes[ps->caches[cslot] & ((1u << env->lgcap) - 1)];
    const tk_Value *v;
    if (tki_likely(n->key.u.obj == key->u.obj && tki_keytag(&n->key) == TKI_TSTRING)) {
        v = &n->val;
    } else {
        v = tki_tgetstr(env, (const tki_String *)(const void *)key->u.obj);
        if (!tki_isnil(v)) {
            uint32_t ni = (uint32_t)((const tki_Node *)(const void *)v - env->nodes);
            if (ni <= 0xFFFFu)
                ps->caches[cslot] = (uint16_t)ni;
        }
    }
    if (tki_likely(!tki_isnil(v)) || env->meta == NULL) {
        L->stack[L->ci->base + a] = *v;
        return;
    }
    {
        tk_Value e;
        tki_settab(&e, env);
        tki_gettable(L, &e, key, L->ci->base + a);
    }
}

void tka_gset(tk_State *L, tka_ProtoState *ps, uint8_t a, uint32_t kidx, uint32_t cslot)
{
    tki_CClosure *cl = (tki_CClosure *)tki_clv(L->stack + L->ci->func);
    tki_Table *env = cl->env;
    const tk_Value *key = &ps->k[kidx];
    const tki_Node *n = &env->nodes[ps->caches[cslot] & ((1u << env->lgcap) - 1)];
    tk_Value *ra = L->stack + L->ci->base + a;
    if (tki_likely(n->key.u.obj == key->u.obj && tki_keytag(&n->key) == TKI_TSTRING &&
                   !tki_isnil(&n->val) && !(env->flags & TKI_TF_READONLY))) {
        *(tk_Value *)&n->val = *ra;
        tki_barriert(L->g, env, ra);
        return;
    }
    {
        tk_Value e;
        tki_settab(&e, env);
        tki_settable(L, &e, key, ra);
    }
}

void tka_gpath(tk_State *L, tka_ProtoState *ps, uint8_t a, uint32_t kidx)
{
    tki_CClosure *cl = (tki_CClosure *)tki_clv(L->stack + L->ci->func);
    tki_Table *env = cl->env;
    tki_Import *im = (tki_Import *)ps->k[kidx].u.ptr;
    const tki_Table *t = env;
    const tk_Value *v = NULL;
    int j;

    if (tki_likely(im->env == env && (env->flags & TKI_TF_SAFEENV))) {
        L->stack[L->ci->base + a] = im->value;
        return;
    }
    for (j = 0;; j++) {
        const tki_Node *n = &t->nodes[im->hint[j] & ((1u << t->lgcap) - 1)];
        if (n->key.u.obj != &im->name[j]->h || tki_keytag(&n->key) != TKI_TSTRING || tki_isnil(&n->val))
            break;
        v = &n->val;
        if (j + 1 == im->n) {
            L->stack[L->ci->base + a] = *v;
            return;
        }
        if (v->tag != TKI_TTABLE)
            break;
        t = tki_tabv(v);
    }
    /* Slow path: walk path through tki_gettable, matching tki_getimport(). */
    {
        uint32_t res = L->ci->base + a;
        tk_Value cur, key;
        int frozen = (env->flags & TKI_TF_SAFEENV) != 0 && env == L->gt;
        tki_settab(&cur, env);
        for (j = 0; j < im->n; j++) {
            if (frozen) {
                const tki_Table *h = tki_tabv(&cur);
                const tk_Value *raw = tki_rawimport(h, im->name[j], &im->hint[j]);
                if (raw == NULL && j == 0 && h->meta) {
                    const tk_Value *idx = tki_tgetstr(h->meta, L->g->tmname[TKI_TM_INDEX]);
                    h = idx->tag == TKI_TTABLE ? tki_tabv(idx) : NULL;
                    raw = h ? tki_tgetstr(h, im->name[j]) : NULL;
                    if (raw == &tki_nilvalue)
                        raw = NULL;
                }
                frozen = raw != NULL && (h->flags & TKI_TF_READONLY);
            } else if (cur.tag == TKI_TTABLE) {
                (void)tki_rawimport(tki_tabv(&cur), im->name[j], &im->hint[j]);
            }
            tki_setstr(&key, im->name[j]);
            tki_gettable(L, &cur, &key, res);
            cur = L->stack[res];
            if (frozen && j + 1 < im->n && cur.tag != TKI_TTABLE)
                frozen = 0;
        }
        if (frozen) {
            im->env = env;
            im->value = cur;
        }
    }
}

/* ---- Tables & classes ---- */

void tka_tnew(tk_State *L, uint8_t a, uint8_t b, uint8_t c, uint32_t narr)
{
    tki_Table *t = tki_newtable(L, narr, b ? 1u << (b - 1) : 0);
    t->flags |= (uint8_t)(c ? TKI_TF_READONLY : 0);
    tki_settab(L->stack + L->ci->base + a, t);
    tka_gccheck(L);
}

void tka_tclone(tk_State *L, tka_ProtoState *ps, uint8_t a, uint32_t kidx, int readonly)
{
    tki_Table *t = tki_clonetable(L, tki_tabv(&ps->k[kidx]));
    if (readonly)
        t->flags |= TKI_TF_READONLY;
    tki_settab(L->stack + L->ci->base + a, t);
    tka_gccheck(L);
}

void tka_tobj(tk_State *L, tka_ProtoState *ps, uint8_t a, uint8_t b, uint8_t c, uint32_t kidx)
{
    tki_Global *g = L->g;
    tk_Value *base = L->stack + L->ci->base;
    tki_Table *tmpl = tki_tabv(&ps->k[kidx]);
    tki_Table *mt = tki_tabv(base + b);
    tki_Table *t = tki_clonetable(L, tmpl);
    t->h.gcbits |= TKI_TYPEDOBJ;
    t->meta = mt;
    tki_barrierobj(g, &t->h, &mt->h);
    tki_settab(L->stack + L->ci->base + a, t);

    /* Cache frozen template on mt->meta->__fields so unseen subclasses (even in
       interpreted code) find this AOT class's defaults via classlayout(). */
    if (b == 0 && mt->meta && !(mt->meta->flags & TKI_TF_READONLY)) {
        const tk_Value *existing = tki_tgetstr(mt->meta, g->fieldsname);
        if (tki_isnil(existing)) {
            tk_Value fv;
            tmpl->h.gcbits |= TKI_TYPEDOBJ;
            tki_settab(&fv, tmpl);
            *tki_tsetstr(L, mt->meta, g->fieldsname) = fv;
            tki_barriert(g, mt->meta, &fv);
        }
    }

    if (c == 3) {
        t->flags |= TKI_TF_STRUCT;
    } else if (tki_unlikely(c)) {
        if (c == 2)
            tki_classdefaults(L, t, mt);
        if (c == 1 || tki_tgetstr(mt, g->deinitname)->tag == TKI_TFUNCTION)
            tki_addfinalizer(L, &t->h);
    }
    tka_gccheck(L);
}

void tka_tget_slow(tk_State *L, uint8_t a, uint8_t b, uint8_t c)
{
    tk_Value *base = L->stack + L->ci->base;
    tki_gettable(L, base + b, base + c, L->ci->base + a);
}

void tka_tset_slow(tk_State *L, uint8_t a, uint8_t b, uint8_t c)
{
    tk_Value *base = L->stack + L->ci->base;
    tk_Value *rb = base + b, *rc = base + c;
    if (rb->tag == TKI_TTABLE) {
        tki_Table *t = tki_tabv(rb);
        if (t->meta == NULL || tki_fasttm(L->g, t->meta, TKI_TM_NEWINDEX) == NULL) {
            /* Fast power-of-2 array append growth: avoids rehash() full-table countkey scan. */
            if (rc->tag == TKI_TNUMBER && !(t->flags & TKI_TF_READONLY) &&
                !tki_isnil(base + a) && tki_isdummy(t) &&
                rc->u.num == (double)t->asize + 1.0 && t->asize < (1u << 29)) {
                uint32_t ai = t->asize;
                uint32_t nasize = ai ? ai * 2u : 8u;
                tki_resize(L, t, nasize, 0);
                base = L->stack + L->ci->base;
                t->array[ai] = base[a];
                if (ai == t->acount)
                    t->acount = ai + 1u;
                tki_barriert(L->g, t, &base[a]);
                tka_gccheck(L);
                return;
            }
            tki_rawset(L, t, rc, base + a);
            tka_gccheck(L);
            return;
        }
    }
    tki_settable(L, rb, rc, base + a);
}

void tka_tgetn_slow(tk_State *L, uint8_t a, uint8_t b, uint8_t c)
{
    tk_Value key;
    tki_setnum(&key, (double)c + 1.0);
    tki_gettable(L, L->stack + L->ci->base + b, &key, L->ci->base + a);
}

tk_Value tka_val_tgetn_slow(tk_State *L, const tk_Value *rb, uint32_t c)
{
    tk_Value obj = *rb;
    tk_Value key, res;
    size_t top0 = (size_t)(L->top - L->stack);
    tk_rawcheckstack(L, 2);
    tki_setnum(&key, (double)c + 1.0);
    L->stack[top0] = obj;
    L->top = L->stack + top0 + 2;
    tki_gettable(L, L->stack + top0, &key, (uint32_t)(top0 + 1));
    res = L->stack[top0 + 1];
    L->top = L->stack + top0;
    return res;
}

void tka_tsetn_slow(tk_State *L, uint8_t a, uint8_t b, uint8_t c)
{
    tk_Value key;
    tki_setnum(&key, (double)c + 1.0);
    tki_settable(L, L->stack + L->ci->base + b, &key, L->stack + L->ci->base + a);
}

void tka_tgetf_slow(tk_State *L, tka_ProtoState *ps, uint8_t a, uint8_t b, uint32_t kidx, uint32_t cslot)
{
    tki_Global *g = L->g;
    tk_Value *base = L->stack + L->ci->base;
    tk_Value *rb = base + b;
    const tk_Value *key = &ps->k[kidx];
    if (rb->tag == TKI_TUSERDATA) {
        tki_Udata *u = tki_udv(rb);
        int utag = tki_udtag(u);
        if (utag < TK_UTAG_LIMIT && g->udfields[utag]) {
            tki_Table *ft = g->udfields[utag];
            const tk_Value *fv = tki_tgetstr(ft, (const tki_String *)(const void *)key->u.obj);
            if (fv->tag == TKI_TLIGHTUD) {
                tk_UserdataDirectFieldGet getter;
                memcpy(&getter, &fv->u, sizeof getter);
                if (getter != NULL) {
                    getter(tki_uddata(u), base + a);
                    return;
                }
            }
        }
        if (g->tags && utag < TK_UTAG_LIMIT) {
            if (g->tags->udaccess && g->tags->udaccess[utag].get) {
                uint32_t w = TK_KEYNODE(kidx, ps->caches[cslot]);
                if (tki_directaccess(L, rb, key, NULL, L->ci->base + a, &w)) {
                    ps->caches[cslot] = (uint16_t)TK_NODEHINT(w);
                    return;
                }
            }
        }
    }
    tki_gettable(L, rb, key, L->ci->base + a);
}

/* If storing an AOT class constructor into mt.__call, immediately cache its
   frozen field template on mt->__fields so unseen subclasses inherit defaults
   even if the superclass has never been instantiated yet. */
static void maybe_cache_ctor_layout(tk_State *L, tki_Table *mt, const tk_Value *key, const tk_Value *val)
{
    tki_Global *g = L->g;
    if (key->tag == TKI_TSTRING && tki_strv(key) == g->tmname[TKI_TM_CALL] &&
        val->tag == TKI_TFUNCTION && tki_clv(val)->isc && !(mt->flags & TKI_TF_READONLY)) {
        tki_CClosure *ccl = (tki_CClosure *)tki_clv(val);
        if (ccl->nupvals >= 1 && ccl->up[ccl->nupvals - 1].tag == TKI_TLIGHTUD &&
            ccl->up[ccl->nupvals - 1].u.ptr != NULL) {
            tka_ModState *ms = (tka_ModState *)ccl->up[ccl->nupvals - 1].u.ptr;
            uint32_t i;
            for (i = 0; i < ms->nprotos; i++) {
                if (ms->protos[i].desc->entry == ccl->f && ms->protos[i].desc->ctor_tmpl_k >= 0) {
                    tki_Table *tmpl = tki_tabv(&ms->protos[i].k[ms->protos[i].desc->ctor_tmpl_k]);
                    tk_Value fv;
                    tmpl->h.gcbits |= TKI_TYPEDOBJ;
                    tki_settab(&fv, tmpl);
                    *tki_tsetstr(L, mt, g->fieldsname) = fv;
                    tki_barriert(g, mt, &fv);
                    break;
                }
            }
        }
    }
}

void tka_tsetf_slow(tk_State *L, tka_ProtoState *ps, uint8_t a, uint8_t b, uint32_t kidx, uint32_t cslot)
{
    tki_Global *g = L->g;
    tk_Value *base = L->stack + L->ci->base;
    tk_Value *rb = base + b;
    const tk_Value *key = &ps->k[kidx];
    if (rb->tag == TKI_TTABLE) {
        tki_Table *t = tki_tabv(rb);
        if ((t->meta == NULL || tki_fasttm(g, t->meta, TKI_TM_NEWINDEX) == NULL) &&
            !(t->flags & TKI_TF_READONLY) && !tki_isnil(base + a)) {
            tk_Value *slot = tki_tsetstr(L, t, (tki_String *)(void *)key->u.obj);
            uint32_t ni = (uint32_t)((tki_Node *)(void *)slot - t->nodes);
            tk_Value aval = L->stack[L->ci->base + a];
            *slot = aval;
            tki_barriert(g, t, key);
            tki_barriert(g, t, slot);
            if (ni <= 0xFFFFu)
                ps->caches[cslot] = (uint16_t)ni;
            maybe_cache_ctor_layout(L, t, key, &aval);
            tka_gccheck(L);
            return;
        }
    } else if (rb->tag == TKI_TUSERDATA) {
        tki_Udata *u = tki_udv(rb);
        int utag = tki_udtag(u);
        if (g->tags && utag < TK_UTAG_LIMIT && g->tags->udaccess && g->tags->udaccess[utag].set) {
            uint32_t w = TK_KEYNODE(kidx, ps->caches[cslot]);
            if (tki_directaccess(L, rb, key, base + a, 0, &w)) {
                ps->caches[cslot] = (uint16_t)TK_NODEHINT(w);
                return;
            }
        }
    }
    tki_settable(L, rb, key, base + a);
}

static void packed_fill(tk_State *L, uint8_t a, uint32_t n);

void tka_tfill(tk_State *L, uint8_t a, uint8_t b, uint8_t c, uint32_t start, uint32_t frame_top)
{
    tk_Value *base = L->stack + L->ci->base;
    tk_Value *ra = base + a;
    tki_Table *t;
    uint32_t n = c ? (uint32_t)b : (uint32_t)(L->top - ra - 1), j;
    if (ra->tag != TKI_TTABLE) {
        packed_fill(L, a, n);
        base = L->stack + L->ci->base;
        L->top = base + (frame_top > L->ci->top - L->ci->base ? frame_top : L->ci->top - L->ci->base);
        return;
    }
    t = tki_tabv(ra);
    if (start + n > t->asize)
        tki_resize(L, t, start + n, tki_nodecap(t));
    base = L->stack + L->ci->base;
    ra = base + a;
    for (j = 0; j < n; j++) {
        t->array[start + j] = ra[1 + j];
        tki_barriert(L->g, t, &ra[1 + j]);
    }
    L->top = base + (frame_top > L->ci->top - L->ci->base ? frame_top : L->ci->top - L->ci->base);
}

/* ---- SELF, BUILTIN, labeled CALL, and __namecall ---- */

void tka_self(tk_State *L, tka_ProtoState *ps, uint8_t a, uint8_t b, uint32_t kidx, uint32_t cslot)
{
    tki_Global *g = L->g;
    tk_Value *base = L->stack + L->ci->base;
    tk_Value obj = base[b];
    const tk_Value *key = &ps->k[kidx];
    if (tki_likely(obj.tag == TKI_TTABLE)) {
        tki_Table *t = tki_tabv(&obj);
        const tk_Value *v = tki_tgetstr(t, (const tki_String *)(const void *)key->u.obj);
        if (!tki_isnil(v)) {
            base[a + 1] = obj;
            base[a] = *v;
            return;
        }
        if (t->meta) {
            const tk_Value *ix = tki_fasttm(g, t->meta, TKI_TM_INDEX);
            if (ix && ix->tag == TKI_TTABLE) {
                tki_Table *c = tki_tabv(ix);
                const tki_Node *n = &c->nodes[ps->caches[cslot] & ((1u << c->lgcap) - 1)];
                if (tki_likely(n->key.u.obj == key->u.obj && tki_keytag(&n->key) == TKI_TSTRING))
                    v = &n->val;
                else {
                    v = tki_tgetstr(c, (const tki_String *)(const void *)key->u.obj);
                    if (!tki_isnil(v)) {
                        uint32_t ni = (uint32_t)((const tki_Node *)(const void *)v - c->nodes);
                        if (ni <= 0xFFFFu) ps->caches[cslot] = (uint16_t)ni;
                    }
                }
                if (!tki_isnil(v)) {
                    base[a + 1] = obj;
                    base[a] = *v;
                    return;
                }
                if (c->meta == NULL)
                    goto tablemethod;
            }
        } else {
        tablemethod:
            v = &tki_nilvalue;
            if (g->tablemethods)
                v = tki_tgetstr(g->tablemethods, (const tki_String *)(const void *)key->u.obj);
            base[a + 1] = obj;
            base[a] = *v;
            return;
        }
    } else if ((obj.tag == TKI_TSTRING || obj.tag == TKI_TVECTOR || obj.tag == TKI_TBUFFER) && g->typemt[obj.tag]) {
        const tk_Value *ix = tki_fasttm(g, g->typemt[obj.tag], TKI_TM_INDEX);
        if (ix && ix->tag == TKI_TTABLE) {
            const tk_Value *v = tki_tgetstr(tki_tabv(ix), (const tki_String *)(const void *)key->u.obj);
            if (!tki_isnil(v)) {
                base[a + 1] = obj;
                base[a] = *v;
                return;
            }
        }
    } else if (obj.tag == TKI_TUSERDATA && tki_udv(&obj)->meta) {
        const tk_Value *nc = tki_fasttm(g, tki_udv(&obj)->meta, TKI_TM_NAMECALL);
        if (nc) {
            base[a + 1] = obj;
            tki_setobj(base + a, key->u.obj, TKI_TNAMECALL);
            base[a].x.ltag = cslot;
            return;
        }
    }
    tki_gettable(L, &obj, key, L->ci->base + a);
    base = L->stack + L->ci->base;
    if (obj.tag == TKI_TTABLE && tki_isnil(base + a) && g->tablemethods) {
        const tk_Value *v = tki_tgetstr(g->tablemethods, (const tki_String *)(const void *)key->u.obj);
        base[a] = *v;
    }
    base[a + 1] = obj;
}

int tka_builtin(tk_State *L, tka_ProtoState *ps, uint8_t a, uint8_t b, uint8_t c, uint32_t word1)
{
    tki_Global *g = L->g;
    tki_CClosure *cl = (tki_CClosure *)tki_clv(L->stack + L->ci->func);
    uint32_t id = TK_BIID(word1);
    tk_Value *ra = L->stack + L->ci->base + a;
    (void)ps;
    if (g->builtins[id].fast != NULL &&
        ((ra->tag == g->builtins[id].tag && ra->u.obj == g->builtins[id].obj) ||
         ((word1 & TK_BIANY) && ra->tag == TKI_TFUNCTION)) &&
        (cl->env->flags & TKI_TF_SAFEENV)) {
        int nres = (int)c - 1;
        int n = g->builtins[id].fast(L, ra, nres, ra + 1, (int)b - 1);
        if (n >= 0) {
            ra = L->stack + L->ci->base + a;
            if (nres == TK_MULTRET) {
                L->top = ra + n;
            } else {
                for (; n < nres; n++)
                    tki_setnil(&ra[n]);
            }
            tka_gccheck(L);
            return 1;
        }
    }
    return 0;
}

/* Swift label matching identical to tk_call.c's paramof(). */
static int aot_paramof(const char *s, const char *lb, size_t lblen, int *u)
{
    int pass, j;
    for (pass = (lb == NULL); pass < 2; pass++) {
        const char *q = s;
        for (j = 0; *q && *q != ')' && j < TKI_NOSLOT; j++) {
            size_t n = strcspn(q, ":)");
            const char *e = q + n;
            if (n == 1 && *q == '_')
                n = 0;
            if (pass ? n == 0 && j >= *u : n == lblen && memcmp(q, lb, n) == 0) {
                if (pass)
                    *u = j + 1;
                return j;
            }
            q = e + (*e == ':');
        }
    }
    return TKI_NOSLOT;
}

static int aot_bind_labels(tk_State *L, tka_ProtoState *ps, uint32_t fi, int nargs,
                           int shift, const tka_CallLabelDesc *ld)
{
    tk_Value *func = L->stack + fi;
    tki_Closure *cl;
    const char *name = NULL, *s, *p;
    uint8_t slot[256];
    int i, u = 0, extra = 0, n = 0, room, skip;
    tk_Value *a;

    if (func->tag != TKI_TFUNCTION || shift < 0)
        return nargs;
    cl = tki_clv(func);
    if (cl->isc) {
        tki_CClosure *c = (tki_CClosure *)cl;
        if (c->pad == 0)
            c->pad = c->name && strchr(c->name, '(') ? TKI_CL_LABELS : TKI_CL_INORDER;
        if (c->pad != TKI_CL_LABELS)
            return nargs;
        name = c->name;
    } else {
        const tki_Proto *pr = ((tki_LClosure *)cl)->p;
        if (!(pr->flags & TK_PF_NAMED) || pr->name == NULL)
            return nargs;
        name = tki_strdata(pr->name);
    }
    s = strchr(name, '(');
    if (!s)
        return nargs;
    if (nargs > 256)
        tki_runerror(L, "too many arguments in labeled call");
    for (p = s + 1; *p && *p != ')'; p++)
        extra += (*p == ':');
    skip = shift + (int)ld->has_recv;
    for (i = 0; i < nargs; i++) {
        const char *lb = NULL;
        size_t lblen = 0;
        if (i >= skip && i - skip < (int)ld->nlabels) {
            uint32_t si = ld->labels[i - skip];
            if (si > 0) {
                tki_String *ls = ps->mod->strings[si - 1];
                lb = tki_strdata(ls);
                lblen = ls->len;
            }
        }
        slot[i] = (uint8_t)aot_paramof(s + 1, lb, lblen, &u);
        if (slot[i] == TKI_NOSLOT && extra < TKI_NOSLOT)
            slot[i] = (uint8_t)extra++;
        if (slot[i] != TKI_NOSLOT && slot[i] >= n)
            n = slot[i] + 1;
    }
    if (nargs == 0)
        return 0;
    room = n > nargs ? n : nargs;
    L->top = func + 1 + nargs;
    tki_checkstack(L, room + nargs);
    a = L->stack + fi + 1;
    for (i = 0; i < nargs; i++)
        a[room + i] = a[i];
    for (i = 0; i < n; i++)
        tki_setnil(&a[i]);
    for (i = 0; i < nargs; i++)
        if (slot[i] != TKI_NOSLOT)
            a[slot[i]] = a[room + i];
    return n;
}

int tka_call(tk_State *L, tka_ProtoState *ps, uint8_t a, uint8_t b, uint8_t c,
             int32_t label_idx, int in_try, uint8_t try_reg, uint32_t frame_top)
{
    uint32_t my_ci = (uint32_t)(L->ci - L->frames);
    uint32_t fi = L->ci->base + (uint32_t)a;
    tk_Value *func = L->stack + fi;
    int nargs = b > 0 ? (int)b - 1 : (int)(L->top - func - 1);
    int nres = (int)c - 1;
    int shift = 0;

    if (tki_unlikely(L->g->interruptreq)) {
        if (tka_interrupt_slow(L) < 0)
            return -1;
        func = L->stack + fi;
    }

    /* Resolve userdata __namecall directly (avoiding tk_call.c's LClosure assumption). */
    if (tki_unlikely(func->tag == TKI_TNAMECALL)) {
        tki_Global *g = L->g;
        tki_Udata *u = tki_udv(func + 1);
        int utag = tki_udtag(u);
        uint32_t cslot = func->x.ltag;
        tki_String *mname = tki_strv(func);
        L->namecall = mname;
        if (g->tags && g->tags->udaccess && utag < TK_UTAG_LIMIT && g->tags->udaccess[utag].namecall) {
            uint16_t slot = ps->caches[cslot];
            tki_Frame *nci;
            int n;
            L->top = func + 1 + nargs;
            tki_checkstack(L, TK_MINSTACK);
            nci = L->ci == L->frameslast ? tki_growframes(L) : L->ci;
            nci++;
            nci->func = fi;
            nci->base = fi + 1;
            nci->top = tki_stackidx(L, L->top) + TK_MINSTACK;
            nci->nresults = (int16_t)nres;
            nci->flags = 0;
            nci->u.pc = NULL;
            L->ci = nci;
            L->baseccalls++;
            n = g->tags->udaccess[utag].namecall(L, tki_uddata(u), mname->atom, &slot, utag);
            L->baseccalls--;
            ps->caches[cslot] = slot;
            if (n < 0)
                return -1;
            tki_poscall(L, L->top - n, n);
            if (nres != TK_MULTRET) {
                tki_Frame *ci = L->frames + my_ci;
                uint32_t need = frame_top > ci->top - ci->base ? frame_top : ci->top - ci->base;
                L->top = L->stack + ci->base + need;
            }
            return 0;
        } else {
            const tk_Value *nc = u->meta ? tki_fasttm(g, u->meta, TKI_TM_NAMECALL) : NULL;
            if (nc && nc->tag == TKI_TFUNCTION) {
                *func = *nc;
                shift = -1;
            } else {
                tki_setnil(func);
                tki_typeerror(L, func, "call");
            }
        }
    }

    /* Handle labeled calls on AOT side (including __call metamethod shift). */
    if (tki_unlikely(label_idx >= 0)) {
        if (func->tag != TKI_TFUNCTION) {
            const tk_Value *tm = tki_gettmbyobj(L, func, TKI_TM_CALL);
            tk_Value *p;
            if (tm == NULL || tm->tag != TKI_TFUNCTION)
                tki_typeerror(L, func, "call");
            L->top = func + 1 + nargs;
            tki_checkstack(L, 1);
            func = L->stack + fi;
            for (p = L->top; p > func; p--)
                p[0] = p[-1];
            L->top++;
            *func = *tm;
            nargs++;
            shift = 1;
        }
        nargs = aot_bind_labels(L, ps, fi, nargs, shift, &ps->desc->call_labels[label_idx]);
        func = L->stack + fi;
    }

    L->top = func + 1 + nargs;
    if ((uint32_t)(L->ci - L->frames) >= 12000u)
        tki_runerror(L, "stack overflow");
    if (in_try) {
        tki_Frame *ci = L->frames + my_ci;
        ci->flags |= TKI_FR_HANDLE;
        ci->callslot = try_reg;
        ci->u.errfunc = 0;
    }
    switch (tki_precall(L, L->stack + fi, nargs, nres)) {
    case TKI_PCR_TORK:
        L->ci->flags |= TKI_FR_FRESH;
        tki_execute(L);
        if (tki_unlikely(tki_suspended(L)))
            return -1;
        break;
    case TKI_PCR_C:
        break;
    default:
        return -1;
    }
    if (in_try)
        L->frames[my_ci].flags &= (uint8_t)~TKI_FR_HANDLE;
    if (nres != TK_MULTRET) {
        tki_Frame *ci = L->frames + my_ci;
        uint32_t need = frame_top > ci->top - ci->base ? frame_top : ci->top - ci->base;
        L->top = L->stack + ci->base + need;
    }
    return 0;
}

/* ---- Varargs ---- */

void tka_vararg(tk_State *L, uint8_t a, uint8_t b, uint32_t npath)
{
    tki_Frame *ci = L->ci;
    tk_Value *base = L->stack + ci->base;
    int nvar = (int)(ci->base - ci->func - 3) - 4 * (int)npath;
    int n = (int)b - 1, j;
    if (nvar < 0)
        nvar = 0;
    if (n < 0) {
        n = nvar;
        if (L->stacklast - (base + a) <= n) {
            tki_growstack(L, n + 4);
            ci = L->ci;
            base = L->stack + ci->base;
        }
        L->top = base + a + n;
    }
    for (j = 0; j < n && j < nvar; j++) {
        base[a + j] = base[j - nvar];
        if (tki_unlikely(tki_valisstruct(base + a + j)))
            tki_settab(base + a + j, tki_copystruct(L, tki_tabv(base + a + j)));
    }
    for (; j < n; j++)
        tki_setnil(base + a + j);
}

void tka_varpack(tk_State *L, uint8_t a, uint32_t npath)
{
    tki_Frame *ci = L->ci;
    int nvar = (int)(ci->base - ci->func - 3) - 4 * (int)npath, j;
    tki_Table *t;
    tk_Value *base;
    if (nvar < 0)
        nvar = 0;
    t = tki_newtable(L, (uint32_t)nvar, 0);
    base = L->stack + L->ci->base;
    for (j = 0; j < nvar; j++) {
        t->array[j] = base[j - nvar];
        tki_barriert(L->g, t, &t->array[j]);
    }
    t->acount = (uint32_t)nvar;
    tki_settab(base + a, t);
    tka_gccheck(L);
}

/* ---- Arithmetic, comparisons, strings, types ---- */

void tka_arith_slow(tk_State *L, uint8_t a, const tk_Value *rb, const tk_Value *rc, int event)
{
    tki_arith(L, L->ci->base + a, rb, rc, event);
}

int tka_eq_slow(tk_State *L, const tk_Value *ra, const tk_Value *rb)
{
    return tki_equal(L, ra, rb);
}

int tka_lt_slow(tk_State *L, const tk_Value *ra, const tk_Value *rb)
{
    return tki_lessthan(L, ra, rb);
}

int tka_le_slow(tk_State *L, const tk_Value *ra, const tk_Value *rb)
{
    return tki_lessequal(L, ra, rb);
}

void tka_len_slow(tk_State *L, uint8_t a, uint8_t b)
{
    tki_objlen(L, L->ci->base + a, L->stack + L->ci->base + b);
}

void tka_cat(tk_State *L, uint8_t a, uint8_t b, uint8_t c, uint32_t frame_top)
{
    tk_Value *base = L->stack + L->ci->base;
    int n = (int)c - (int)b + 1;
    if (tki_likely(n >= 2 && n <= 4)) {
        char tmp[160];
        size_t len = 0;
        int i, fast_ok = 1;
        for (i = 0; i < n; i++) {
            const tk_Value *v = base + b + i;
            if (v->tag == TKI_TSTRING) {
                const tki_String *s = tki_strv(v);
                if (len + s->len > sizeof(tmp)) { fast_ok = 0; break; }
                memcpy(tmp + len, tki_strdata(s), s->len);
                len += s->len;
            } else if (v->tag == TKI_TNUMBER) {
                double d = v->u.num;
                int64_t iv;
                if (len + TKI_MAXNUM2STR > sizeof(tmp)) { fast_ok = 0; break; }
                if (d >= -4503599627370496.0 && d <= 4503599627370496.0 &&
                    (iv = (int64_t)d, (double)iv == d) && (d != 0.0 || !signbit(d))) {
                    len += (size_t)tka_fmt_i64(tmp + len, iv);
                } else {
                    len += (size_t)tki_num2str(tmp + len, d);
                }
            } else {
                fast_ok = 0;
                break;
            }
        }
        if (tki_likely(fast_ok)) {
            tki_String *ts = tki_newlstr(L, tmp, len);
            base = L->stack + L->ci->base;
            tki_setstr(base + a, ts);
            tka_gccheck(L);
            return;
        }
    }
    L->top = base + c + 1;
    tki_concat(L, n);
    base = L->stack + L->ci->base;
    base[a] = base[b];
    L->top = base + (frame_top > L->ci->top - L->ci->base ? frame_top : L->ci->top - L->ci->base);
    tka_gccheck(L);
}

void tka_icat(tk_State *L, uint8_t a, uint8_t b, uint8_t c, uint32_t frame_top)
{
    tki_interpolate(L, L->ci->base + b, L->ci->base + c);
    {
        tk_Value *base = L->stack + L->ci->base;
        base[a] = base[b];
        L->top = base + (frame_top > L->ci->top - L->ci->base ? frame_top : L->ci->top - L->ci->base);
    }
    tka_gccheck(L);
}

void tka_unwrap_err(tk_State *L)
{
    tki_runerror(L, "unexpectedly found nil");
}

int32_t tka_jtable(tk_State *L, tka_ProtoState *ps, uint8_t a, uint32_t kidx)
{
    const tki_JumpMap *m = (const tki_JumpMap *)ps->k[kidx].u.ptr;
    const tk_Value *ra = L->stack + L->ci->base + a;
    uint32_t lo = 0, hi = m->n, h = 0;
    if (ra->tag == TKI_TSTRING || (ra->tag == TKI_TNUMBER && ra->u.num == ra->u.num)) {
        if (ra->tag == TKI_TSTRING)
            h = tki_strv(ra)->hash;
        while (lo < hi) {
            uint32_t mid = (lo + hi) >> 1;
            int cmp = tki_jumpcmp(ra, h, &m->e[mid]);
            if (cmp == 0)
                return m->e[mid].off;
            if (cmp < 0)
                hi = mid;
            else
                lo = mid + 1;
        }
    }
    return -1;
}

/* ---- Loops ---- */

int tka_nforprep(tk_State *L, uint8_t a, int excl)
{
    tk_Value *ra = L->stack + L->ci->base + a;
    double x, lim, st;
    if (tki_unlikely(ra[0].tag != TKI_TNUMBER || ra[1].tag != TKI_TNUMBER || ra[2].tag != TKI_TNUMBER)) {
        tki_fornum(L, ra);
        ra = L->stack + L->ci->base + a;
    }
    x = ra[0].u.num;
    lim = ra[1].u.num;
    st = ra[2].u.num;
    return excl ? !(st > 0 ? x < lim : x > lim) : !(st > 0 ? x <= lim : x >= lim);
}

int tka_rforprep(tk_State *L, uint8_t a, int excl)
{
    tk_Value *ra = L->stack + L->ci->base + a;
    if (tki_unlikely(ra[0].tag != TKI_TNUMBER || ra[1].tag != TKI_TNUMBER)) {
        tki_setnum(ra + 2, 1.0);
        tki_fornum(L, ra);
        ra = L->stack + L->ci->base + a;
    }
    return excl ? !(ra[0].u.num < ra[1].u.num) : !(ra[0].u.num <= ra[1].u.num);
}

/* The packed array v holds, or NULL. */
static tka_PackedArr *packed_of(const tk_Value *v)
{
    if (v->tag == TKI_TUSERDATA && tki_udlen(tki_udv(v)) >= sizeof(tka_PackedArr)) {
        tka_PackedArr *pa = (tka_PackedArr *)tki_uddata(tki_udv(v));
        if (pa->magic == TKA_PACKED_MAGIC && pa->ops && pa->ops->box_elem)
            return pa;
    }
    return NULL;
}

void tka_aforprep(tk_State *L, uint8_t a, int is_enum)
{
    tk_Value *ra = L->stack + L->ci->base + a;
    if (tki_likely(ra->tag == TKI_TTABLE) &&
        (tki_tabv(ra)->meta == NULL || tki_fasttm(L->g, tki_tabv(ra)->meta, TKI_TM_ITER) == NULL)) {
        tki_setnil(ra + 1);
        tki_setlud(ra + 2, NULL, 0);
        ra[2].u.i64 = 0;
        return;
    }
    if (packed_of(ra)) {
        tki_setnil(ra + 1);
        tki_setint(ra + 2, 0);
        return;
    }
    if (is_enum)
        tki_runerror(L, "attempt to iterate over enumerated() of a %s value", tki_objtypename(L, ra));
    tki_forprep(L, ra);
}

/* An element of a packed array is boxed when it is read dynamically, so a
   write through a path (xs[i].pos.x = 1.0, xs[i].move()) changes the box.
   s holds the array, the index, the box and a copy of it for
   tka_path_put_slow, which stores what changed. */
TKI_COLD void tka_path_box(tk_State *L, tk_Value *s, const tk_Value *v)
{
    if (!packed_of(s) || s[1].tag != TKI_TNUMBER || !tki_valisstruct(v)) {
        tki_setnil(s);
        return;
    }
    s[2] = *v;
    {
        tki_Table *t = tki_copystruct(L, tki_tabv(v));
        tki_settab(s + 3, t);
    }
    tka_gccheck(L);
}

TKI_COLD void tka_path_put_slow(tk_State *L, uint32_t site)
{
    tk_Value *s = L->stack + L->ci->func + 3u + 4u * site;
    tka_PackedArr *pa = packed_of(s);
    uint64_t now[64], was[64];
    size_t i, n = pa->elem_size;
    uint8_t *elem;
    if (n > sizeof now)
        tki_runerror(L, "cannot change a struct this large through an untyped path");
    tk_rawcheckstack(L, 2);
    s = L->stack + L->ci->func + 3u + 4u * site;
    memset(now, 0, n);
    memset(was, 0, n);
    *L->top++ = s[2];
    if (!pa->ops->unbox_elem(L, -1, now))
        tki_runerror(L, "cannot store a value of another type in a field of a packed array's struct");
    s = L->stack + L->ci->func + 3u + 4u * site;
    L->top[-1] = s[3];
    pa->ops->unbox_elem(L, -1, was);
    L->top--;
    s = L->stack + L->ci->func + 3u + 4u * site;
    i = (size_t)(s[1].u.num - 1.0);
    if (i >= pa->len)
        return;
    elem = (uint8_t *)pa->data + i * n;
    for (i = 0; i < n; i += 4)
        if (memcmp((uint8_t *)now + i, (uint8_t *)was + i, 4) != 0)
            memcpy(elem + i, (uint8_t *)now + i, 4);
    {
        tki_Table *t = tki_copystruct(L, tki_tabv(s + 2));
        s = L->stack + L->ci->func + 3u + 4u * site;
        tki_settab(s + 3, t);
    }
}

/* One step of a loop over a packed array: its next element to R(at). */
static int packed_next(tk_State *L, tka_PackedArr *pa, uint8_t a, uint8_t at, uint32_t frame_top)
{
    tk_Value *ra = L->stack + L->ci->base + a, *base;
    int64_t i = ra[2].u.i64;
    if (i >= (int64_t)pa->len)
        return 0;
    ra[2].u.i64 = i + 1;
    if (at == 4)
        tki_setnum(ra + 3, (double)i + 1.0);
    pa->ops->box_elem(L, (const uint8_t *)pa->data + (size_t)i * pa->elem_size);
    base = L->stack + L->ci->base;
    base[a + at] = *(L->top - 1);
    L->top = base + (frame_top > L->ci->top - L->ci->base ? frame_top : L->ci->top - L->ci->base);
    return 1;
}

TKI_COLD void tka_copy_slow(tk_State *L, tk_Value *v)
{
    tki_Table *t = tki_copystruct(L, tki_tabv(v));
    tki_settab(v, t);
    tka_gccheck(L);
}

int tka_aforloop_slow(tk_State *L, uint8_t a, int is_enum, uint32_t frame_top)
{
    tka_PackedArr *pa = packed_of(L->stack + L->ci->base + a);
    tk_Value *base;
    int more;
    if (pa)
        return packed_next(L, pa, a, is_enum ? 4 : 3, frame_top);
    more = tki_forcall(L, L->ci->base + a, 1);
    base = L->stack + L->ci->base;
    L->top = base + (frame_top > L->ci->top - L->ci->base ? frame_top : L->ci->top - L->ci->base);
    return more;
}

void tka_gforprep(tk_State *L, uint8_t a)
{
    tk_Value *ra = L->stack + L->ci->base + a;
    if (packed_of(ra)) {
        tki_setnil(ra + 1);
        tki_setint(ra + 2, 0);
    } else if (ra->tag != TKI_TFUNCTION) {
        tki_forprep(L, ra);
    }
}

int tka_gforloop(tk_State *L, uint8_t a, uint32_t frame_top)
{
    tk_Value *ra = L->stack + L->ci->base + a;
    if (tki_likely(ra->tag == TKI_TTABLE))
    {
        if (!tki_tablenext(ra))
            return 0;
        tka_copy_at(L, ra + 4);
        return 1;
    }
    {
        tka_PackedArr *pa = packed_of(ra);
        if (pa)
            return packed_next(L, pa, a, 4, frame_top);
    }
    {
        int more = tki_forcall(L, L->ci->base + a, 2);
        tk_Value *base = L->stack + L->ci->base;
        L->top = base + (frame_top > L->ci->top - L->ci->base ? frame_top : L->ci->top - L->ci->base);
        return more;
    }
}

void tka_throw(tk_State *L, uint8_t a, uint32_t frame_top)
{
    tk_Value *base = L->stack + L->ci->base;
    tk_Value v = base[a];
    uint32_t need = frame_top > L->ci->top - L->ci->base ? frame_top : L->ci->top - L->ci->base;
    L->top = base + need;
    tki_checkstack(L, 1);
    *L->top++ = v;
    tki_errorv(L);
}

int tka_interrupt_slow(tk_State *L)
{
    tki_interrupt(L);
    return tki_suspended(L) ? -1 : 0;
}

static void err_line(tk_State *L, uint32_t line)
{
    tki_Frame *ci = L->ci;
    if (line == 0 || ci == L->frames || tki_clv(L->stack + ci->func)->isc != TKI_AOT)
        return;
    if (ci->base <= ci->func + 2)
        ci->u.line = line;
    else if (tki_aotline(L, ci) > 0)
        tka_set_line(L, line);
}

TKI_COLD void tka_stack_overflow(tk_State *L, uint32_t line)
{
    err_line(L, line);
    tki_runerror(L, "stack overflow");
}

TKI_COLD void tka_divzero_err(tk_State *L)
{
    tki_runerror(L, "division by zero");
}

TKI_COLD void tka_intoverflow_err(tk_State *L)
{
    tki_runerror(L, "integer overflow");
}

/* ---- AOT-aware require (resolves ./ and ../ relative to AOT or VM callers) ---- */

static int aot_normalize_path(char *path)
{
    char out[1024];
    size_t o = 0;
    const char *p = path;
    while (*p) {
        const char *s;
        size_t l;
        while (*p == '/')
            p++;
        if (!*p)
            break;
        s = p;
        while (*p && *p != '/')
            p++;
        l = (size_t)(p - s);
        if (l == 1 && s[0] == '.')
            continue;
        if (l == 2 && s[0] == '.' && s[1] == '.') {
            if (o == 0)
                return 0;
            while (o > 0 && out[o - 1] != '/')
                o--;
            if (o > 0)
                o--;
            continue;
        }
        if (o + l + 2 > sizeof out)
            return 0;
        if (o)
            out[o++] = '/';
        memcpy(out + o, s, l);
        o += l;
    }
    out[o] = 0;
    memcpy(path, out, o + 1);
    return 1;
}

static int aot_findpath(tk_State *L, const char *path)
{
    size_t l = strlen(path);
    char init[1032];
    if (tkL_findmodule(L, path))
        return 1;
    if (l + 6 > sizeof init)
        return 0;
    memcpy(init, path, l);
    memcpy(init + l, l ? "/init" : "init", 6);
    return tkL_findmodule(L, init);
}

static const char *find_caller_source(tk_State *L)
{
    const tki_Frame *ci;
    tki_Table *mods = NULL;
    if (tk_getfield(L, TK_REGISTRYINDEX, "_AOT_MODS") == TK_TTABLE)
        mods = tki_tabv(L->top - 1);
    tk_pop(L, 1);
    for (ci = L->ci - 1; ci >= L->frames; ci--) {
        const tk_Value *fv = L->stack + ci->func;
        if (fv->tag != TKI_TFUNCTION)
            continue;
        if (!tki_clv(fv)->isc) {
            const tki_LClosure *lcl = (const tki_LClosure *)tki_clv(fv);
            if (lcl->p && lcl->p->source)
                return tki_strdata(lcl->p->source);
        } else if (mods) {
            const tki_CClosure *ccl = (const tki_CClosure *)tki_clv(fv);
            if (ccl->nupvals >= 1 && ccl->up[ccl->nupvals - 1].tag == TKI_TLIGHTUD &&
                ccl->up[ccl->nupvals - 1].u.ptr != NULL) {
                tk_Value key;
                tki_setlud(&key, ccl->up[ccl->nupvals - 1].u.ptr, 0);
                if (!tki_isnil(tki_tget(mods, &key))) {
                    const tka_ModState *ms = (const tka_ModState *)ccl->up[ccl->nupvals - 1].u.ptr;
                    if (ms->desc && ms->desc->chunkname)
                        return ms->desc->chunkname;
                }
            }
        }
    }
    return NULL;
}

static int aot_require(tk_State *L)
{
    const char *path = tkL_checkstring(L, 1);
    if (strncmp(path, "./", 2) == 0 || strncmp(path, "../", 3) == 0) {
        const char *src = find_caller_source(L);
        const char *slash;
        size_t dl;
        char target[1024];
        tk_settop(L, 1);
        if (!src || src[0] != '@')
            tkL_error(L, "error requiring module \"%s\": require is not supported in this context", path);
        slash = strrchr(src, '/');
        dl = slash ? (size_t)(slash - src - 1) : 0;
        if (dl + strlen(path) + 2 > sizeof target)
            tkL_error(L, "error requiring module \"%s\": path too long", path);
        memcpy(target, src + 1, dl);
        target[dl] = '/';
        strcpy(target + dl + 1, path);
        if (!aot_normalize_path(target) || !aot_findpath(L, target))
            tkL_error(L, "error requiring module \"%s\": no module present at resolved path", path);
        return 1;
    }
    tk_pushvalue(L, tk_upvalueindex(1));
    tk_pushvalue(L, 1);
    tk_call(L, 1, 1);
    return 1;
}

void tka_openrequire(tk_State *L)
{
    tkL_openrequire(L);
    tk_getglobal(L, "require");
    tk_pushcclosure(L, aot_require, "require", 1);
    tk_setglobal(L, "require");
}

/* ---- Contiguous Packed Value-Struct Arrays (zero VM edits) ---- */

static tka_Owner owner_of(tk_State *L)
{
    tka_Owner o;
    o.g = L->g;
    o.memcat = L->memcat;
    return o;
}

/* Resizes a collection's memory; raises TK_ERRMEM past heap_limit. */
static void *own_realloc(tk_State *L, tka_Owner o, void *p, size_t osize, size_t nsize)
{
    return tki_realloc(L, p, osize, nsize, o.memcat);
}

static void own_free(tka_Owner o, void *p, size_t size)
{
    tki_free(o.g, p, size, o.memcat);
}

static void packed_dtor(void *payload)
{
    tka_PackedArr *pa = (tka_PackedArr *)payload;
    if (pa && pa->magic == TKA_PACKED_MAGIC) {
        own_free(pa->owner, pa->data, (size_t)pa->cap * pa->elem_size);
        pa->data = NULL;
        pa->len = 0;
        pa->cap = 0;
    }
}

/* The most elements a packed array holds, and the most it skips at once: a
   packed array is contiguous, so a far index is an error, not a sparse entry. */
#define MAXPACKED 0x7FFFFFFFu
#define MAXPACKEDGAP 0x1000000

void tka_packed_grow(tk_State *L, tka_PackedArr *pa, uint64_t need)
{
    uint64_t ncap = pa->cap ? (uint64_t)pa->cap * 2u : 16u;
    if (need > MAXPACKED)
        tki_runerror(L, "array too large");
    if (ncap < need)
        ncap = need < 16u ? 16u : need + need / 2u;
    if (ncap > MAXPACKED)
        ncap = MAXPACKED;
    if (pa->elem_size != 0 && ncap > (size_t)-1 / pa->elem_size)
        tki_throw(L, TK_ERRMEM);
    pa->data = own_realloc(L, pa->owner, pa->data, (size_t)pa->cap * pa->elem_size, (size_t)ncap * pa->elem_size);
    pa->cap = (uint32_t)ncap;
}

void tka_packed_extend(tk_State *L, tka_PackedArr *pa, int64_t idx, int zero_based, uint32_t line)
{
    int64_t len = zero_based ? idx + 1 : idx;
    if (len < 1 || len - (int64_t)pa->len > MAXPACKEDGAP)
        tka_packed_bounds_err(L, (double)idx, pa->len, line);
    if (len > (int64_t)pa->cap)
        tka_packed_grow(L, pa, (uint64_t)len);
    memset((uint8_t *)pa->data + (size_t)pa->len * pa->elem_size, 0, (size_t)(len - pa->len) * pa->elem_size);
    pa->len = (uint32_t)len;
}

TKA_NORETURN void tka_index_err(tk_State *L, double idx, uint32_t line)
{
    err_line(L, line);
    tki_runerror(L, "array index %.14g is not a whole number in range", idx);
    for (;;) {}
}

TKA_NORETURN void tka_packed_bounds_err(tk_State *L, double idx, uint32_t len, uint32_t line)
{
    err_line(L, line);
    tki_runerror(L, "packed array index %.0f out of bounds (len=%u)", idx, (unsigned)len);
    for (;;) {}
}

void tka_packed_poplast_err(tk_State *L, uint32_t line)
{
    err_line(L, line);
    tki_runerror(L, "cannot removeLast from an empty array");
}

static tka_PackedArr *check_packed_arg(tk_State *L, int idx)
{
    tka_PackedArr *pa = (tka_PackedArr *)tk_touserdata(L, idx);
    if (!pa || pa->magic != TKA_PACKED_MAGIC)
        tkL_argerror(L, idx, "expected packed array");
    return pa;
}

static int packed_mt_len(tk_State *L)
{
    tka_PackedArr *pa = check_packed_arg(L, 1);
    tk_pushnumber(L, (double)pa->len);
    return 1;
}

static int packed_mt_count(tk_State *L)
{
    tka_PackedArr *pa = check_packed_arg(L, 1);
    tk_pushnumber(L, (double)pa->len);
    return 1;
}

static int packed_mt_isempty(tk_State *L)
{
    tka_PackedArr *pa = check_packed_arg(L, 1);
    tk_pushboolean(L, pa->len == 0);
    return 1;
}

static int packed_mt_removeall(tk_State *L)
{
    tka_PackedArr *pa = check_packed_arg(L, 1);
    pa->len = 0;
    return 0;
}

static void packed_append_value(tk_State *L, tka_PackedArr *pa, int idx)
{
    uint8_t tmp[512];
    void *buf = tmp;
    int top = tk_gettop(L);
    if (pa->elem_size > sizeof tmp) {
        tkL_checkstack(L, 1, NULL);
        buf = tk_newuserdata(L, pa->elem_size); /* collected if an error leaves early */
    }
    memset(buf, 0, pa->elem_size);
    if (!pa->ops || !pa->ops->unbox_elem || !pa->ops->unbox_elem(L, idx, buf))
        tkL_argerror(L, idx, "incompatible value for packed array");
    tka_packed_append(L, pa, buf);
    tk_settop(L, top);
}

static int packed_mt_append(tk_State *L)
{
    packed_append_value(L, check_packed_arg(L, 1), 2);
    return 0;
}

/* Array literal of boxed values into the packed array in register a. */
static void packed_fill(tk_State *L, uint8_t a, uint32_t n)
{
    tka_PackedArr *pa = check_packed_arg(L, (int)a + 1);
    uint32_t j;
    if (L->top < L->stack + L->ci->base + a + 1 + n)
        L->top = L->stack + L->ci->base + a + 1 + n;
    for (j = 0; j < n; j++)
        packed_append_value(L, pa, (int)(a + 2u + j));
}

static int packed_mt_removelast(tk_State *L)
{
    tka_PackedArr *pa = check_packed_arg(L, 1);
    void *el = tka_packed_poplast(L, pa);
    if (pa->ops && pa->ops->box_elem)
        pa->ops->box_elem(L, el);
    else
        tk_pushnil(L);
    return 1;
}

static void *packed_at(const tka_PackedArr *pa, uint32_t i)
{
    return (uint8_t *)pa->data + (size_t)i * pa->elem_size;
}

/* insert(v, at: i) */
static int packed_mt_insert(tk_State *L)
{
    tka_PackedArr *pa = check_packed_arg(L, 1);
    int pos;
    void *v;
    tkL_checkany(L, 2);
    pos = tkL_checkint(L, 3);
    tkL_argcheck(L, 1 <= pos && (uint32_t)pos <= pa->len + 1u, 3, "position out of bounds");
    packed_append_value(L, pa, 2); /* at the end, then moved into place */
    if ((uint32_t)pos < pa->len) {
        v = tk_newuserdata(L, pa->elem_size);
        memcpy(v, packed_at(pa, pa->len - 1u), pa->elem_size);
        memmove(packed_at(pa, (uint32_t)pos), packed_at(pa, (uint32_t)pos - 1u),
                (size_t)(pa->len - (uint32_t)pos) * pa->elem_size);
        memcpy(packed_at(pa, (uint32_t)pos - 1u), v, pa->elem_size);
    }
    return 0;
}

static int packed_removeat(tk_State *L, tka_PackedArr *pa, uint32_t i)
{
    pa->ops->box_elem(L, packed_at(pa, i));
    memmove(packed_at(pa, i), packed_at(pa, i + 1u), (size_t)(pa->len - i - 1u) * pa->elem_size);
    pa->len--;
    return 1;
}

static int packed_mt_remove(tk_State *L)
{
    tka_PackedArr *pa = check_packed_arg(L, 1);
    int pos = tkL_checkint(L, 2);
    tkL_argcheck(L, 1 <= pos && (uint32_t)pos <= pa->len, 2, "position out of bounds");
    return packed_removeat(L, pa, (uint32_t)pos - 1u);
}

static int packed_mt_removefirst(tk_State *L)
{
    tka_PackedArr *pa = check_packed_arg(L, 1);
    if (pa->len == 0)
        tkL_error(L, "'removeFirst' on an empty table");
    return packed_removeat(L, pa, 0);
}

/* Every other table method works on a table of the elements. Structs are
   values, so only a method that changes its table needs them stored back. */
static void packed_totable(tk_State *L, int idx)
{
    tka_PackedArr *pa = check_packed_arg(L, idx);
    uint32_t i;
    idx = tk_absindex(L, idx);
    tkL_checkstack(L, 8, "too many arguments");
    tk_createtable(L, (int)pa->len, 0);
    for (i = 0; i < pa->len; i++) {
        pa->ops->box_elem(L, packed_at(pa, i));
        tk_rawseti(L, -2, (int64_t)i + 1);
    }
    tk_replace(L, idx);
}

/* Stack: the array, its table, the results. */
static int packed_viatable_end(tk_State *L, int status)
{
    tka_PackedArr *pa = check_packed_arg(L, 1);
    const char *name = tk_tostring(L, tk_upvalueindex(1));
    int i, top = tk_gettop(L);
    (void)status;
    if (strcmp(name, "sort") == 0 || strcmp(name, "appendContents") == 0) {
        size_t n = tk_objlen(L, 2), j;
        uint8_t *buf = (uint8_t *)tk_newuserdata(L, n * pa->elem_size + 1u);
        memset(buf, 0, n * pa->elem_size);
        for (j = 0; j < n; j++) {
            tk_rawgeti(L, 2, (int64_t)j + 1);
            if (!pa->ops->unbox_elem(L, -1, buf + j * pa->elem_size))
                tkL_error(L, "'%s': incompatible value for packed array", name);
            tk_pop(L, 1);
        }
        if (n > pa->cap)
            tka_packed_grow(L, pa, n);
        if (n)
            memcpy(pa->data, buf, n * pa->elem_size);
        pa->len = (uint32_t)n;
        tk_settop(L, top);
    }
    for (i = 3; i <= top; i++) {
        if (tk_rawequal(L, i, 2)) {
            tk_pushvalue(L, 1);
            tk_replace(L, i);
        }
    }
    return top - 2;
}

static int packed_viatable(tk_State *L)
{
    int i, n = tk_gettop(L);
    check_packed_arg(L, 1);
    tkL_checkstack(L, 8, "too many arguments");
    tk_pushvalue(L, 1);
    tk_insert(L, 1);
    for (i = 2; i <= n + 1; i++) {
        const tka_PackedArr *a = tk_type(L, i) == TK_TUSERDATA ? (const tka_PackedArr *)tk_touserdata(L, i) : NULL;
        if (a && a->magic == TKA_PACKED_MAGIC)
            packed_totable(L, i);
    }
    tk_gettablemethods(L);
    tk_getfield(L, -1, tk_tostring(L, tk_upvalueindex(1)));
    tk_replace(L, -2);
    tk_insert(L, 2);
    tk_pushvalue(L, 3); /* the table, kept below the call */
    tk_insert(L, 2);
    return tk_callyieldable(L, n, TK_MULTRET);
}

/* The function for method k, made once and kept in the metatable. */
static int packed_push_viatable(tk_State *L, const char *k)
{
    if (tk_getmetatable(L, 1) && tk_getfield(L, -1, k) == TK_TFUNCTION)
        return 1;
    if (tk_gettablemethods(L) != TK_TTABLE || tk_getfield(L, -1, k) != TK_TFUNCTION)
        return 0;
    tk_pushstring(L, k);
    tk_pushcclosurek(L, packed_viatable, k, 1, packed_viatable_end);
    tk_getmetatable(L, 1);
    tk_pushvalue(L, -2);
    tk_setfield(L, -2, k);
    tk_pop(L, 1);
    return 1;
}

static int packed_mt_index(tk_State *L)
{
    tka_PackedArr *pa = check_packed_arg(L, 1);
    if (tk_type(L, 2) == TK_TNUMBER) {
        double idx = tk_tonumber(L, 2);
        uint32_t i = (uint32_t)((int64_t)idx - 1);
        if (idx < 1.0 || i >= pa->len || (double)(i + 1u) != idx) {
            tk_pushnil(L);
            return 1;
        }
        if (pa->ops && pa->ops->box_elem) {
            pa->ops->box_elem(L, (const uint8_t *)pa->data + (size_t)i * pa->elem_size);
            return 1;
        }
        tk_pushnil(L);
        return 1;
    }
    if (tk_type(L, 2) == TK_TSTRING) {
        const char *k = tk_tostring(L, 2);
        if (strcmp(k, "count") == 0) { tk_pushcfunction(L, packed_mt_count, "count"); return 1; }
        if (strcmp(k, "isEmpty") == 0) { tk_pushcfunction(L, packed_mt_isempty, "isEmpty"); return 1; }
        if (strcmp(k, "append") == 0) { tk_pushcfunction(L, packed_mt_append, "append"); return 1; }
        if (strcmp(k, "removeAll") == 0) { tk_pushcfunction(L, packed_mt_removeall, "removeAll"); return 1; }
        if (strcmp(k, "removeLast") == 0) { tk_pushcfunction(L, packed_mt_removelast, "removeLast"); return 1; }
        if (strcmp(k, "insert") == 0) { tk_pushcfunction(L, packed_mt_insert, "insert"); return 1; }
        if (strcmp(k, "remove") == 0) { tk_pushcfunction(L, packed_mt_remove, "remove"); return 1; }
        if (strcmp(k, "removeFirst") == 0) { tk_pushcfunction(L, packed_mt_removefirst, "removeFirst"); return 1; }
        if (k[0] != '_' && packed_push_viatable(L, k)) return 1;
    }
    tk_pushnil(L);
    return 1;
}

static int packed_mt_newindex(tk_State *L)
{
    tka_PackedArr *pa = check_packed_arg(L, 1);
    double idx = tkL_checknumber(L, 2);
    uint32_t i = (uint32_t)((int64_t)idx - 1);
    if (idx < 1.0 || (double)(i + 1u) != idx || i > pa->len)
        tka_packed_bounds_err(L, idx, pa->len, 0);
    if (tk_type(L, 3) == TK_TNIL && i + 1u >= pa->len) { /* xs[#xs] = nil removes the last */
        pa->len = i;
        return 0;
    }
    if (i == pa->cap)
        tka_packed_grow(L, pa, (uint64_t)pa->len + 1u);
    if (!pa->ops || !pa->ops->unbox_elem ||
        !pa->ops->unbox_elem(L, 3, (uint8_t *)pa->data + (size_t)i * pa->elem_size))
        tkL_argerror(L, 3, "incompatible value for packed array");
    if (i == pa->len)
        pa->len++;
    return 0;
}

static void push_packed_mt(tk_State *L)
{
    if (tk_getfield(L, TK_REGISTRYINDEX, "_AOT_PACKED_MT") == TK_TTABLE)
        return;
    tk_pop(L, 1);
    tk_newtable(L);
    tk_pushcfunction(L, packed_mt_index, "__index");
    tk_setfield(L, -2, "__index");
    tk_pushcfunction(L, packed_mt_newindex, "__newindex");
    tk_setfield(L, -2, "__newindex");
    tk_pushcfunction(L, packed_mt_len, "__len");
    tk_setfield(L, -2, "__len");
    tk_pushvalue(L, -1);
    tk_setfield(L, TK_REGISTRYINDEX, "_AOT_PACKED_MT");
}

void tka_reg_struct_mt(tk_State *L, const void *key, const tk_Value *mt)
{
    tk_Value v;
    if (!mt || mt->tag != TKI_TTABLE)
        return;
    v = *mt;
    tk_rawcheckstack(L, 3);
    tk_pushlightuserdata(L, (void *)key, 0u);
    *L->top++ = v;
    tk_rawset(L, TK_REGISTRYINDEX);
}

void tka_set_struct_mt(tk_State *L, const void *key)
{
    tk_rawcheckstack(L, 2);
    tk_pushlightuserdata(L, (void *)key, 0u);
    if (tk_rawget(L, TK_REGISTRYINDEX) == TK_TTABLE)
        tk_setmetatable(L, -2);
    else
        tk_pop(L, 1);
    tki_tabv(L->top - 1)->h.gcbits |= TKI_TYPEDOBJ;
    tki_tabv(L->top - 1)->flags |= TKI_TF_STRUCT;
}

tka_PackedArr *tka_packed_new_at(tk_State *L, size_t abs_slot, const tka_PackedOps *ops)
{
    tka_PackedArr *pa;
    tk_Value *top_save;
    tk_rawcheckstack(L, 4);
    top_save = L->top;
    pa = (tka_PackedArr *)tk_newuserdatadtor(L, sizeof(tka_PackedArr), packed_dtor);
    pa->magic = TKA_PACKED_MAGIC;
    pa->type_hash = ops->type_hash;
    pa->elem_size = ops->elem_size;
    pa->len = 0;
    pa->cap = 0;
    pa->data = NULL;
    pa->owner = owner_of(L);
    pa->ops = ops;
    push_packed_mt(L);
    tk_setmetatable(L, -2);
    L->stack[abs_slot] = *(L->top - 1);
    L->top = top_save;
    return pa;
}

tka_PackedArr *tka_packed_new(tk_State *L, uint8_t dst_reg, const tka_PackedOps *ops)
{
    return tka_packed_new_at(L, L->ci->base + dst_reg, ops);
}

static void box_double_elem(tk_State *L, const void *elem)
{
    tk_pushnumber(L, *(const double *)elem);
}

static int unbox_double_elem(tk_State *L, int idx, void *out_elem)
{
    if (tk_type(L, idx) != TK_TNUMBER)
        return 0;
    *(double *)out_elem = tk_tonumber(L, idx);
    return 1;
}

static void box_int_elem(tk_State *L, const void *elem)
{
    tk_pushinteger(L, *(const int64_t *)elem);
}

static int unbox_int_elem(tk_State *L, int idx, void *out_elem)
{
    if (tk_type(L, idx) == TK_TINTEGER) {
        *(int64_t *)out_elem = tk_tointeger(L, idx);
        return 1;
    }
    if (tk_type(L, idx) == TK_TNUMBER) {
        *(int64_t *)out_elem = (int64_t)tk_tonumber(L, idx);
        return 1;
    }
    return 0;
}

const tka_PackedOps tka_packed_double_ops = {
    "Double", (uint32_t)sizeof(double), TKA_HASH_DOUBLE, box_double_elem, unbox_double_elem
};

const tka_PackedOps tka_packed_int_ops = {
    "Int", (uint32_t)sizeof(int64_t), TKA_HASH_INT, box_int_elem, unbox_int_elem
};

tka_PackedArr *tka_packed_new_filled_d_at(tk_State *L, size_t abs_slot, double val, double count)
{
    tka_PackedArr *pa = tka_packed_new_at(L, abs_slot, &tka_packed_double_ops);
    int64_t n = (int64_t)count;
    if (n > 0) {
        double *p;
        uint32_t un;
        tka_packed_grow(L, pa, (uint64_t)n);
        un = (uint32_t)n;
        p = (double *)pa->data;
        if (val == 0.0) {
            memset(p, 0, (size_t)un * sizeof(double));
        } else {
            uint32_t i;
            for (i = 0; i < un; i++)
                p[i] = val;
        }
        pa->len = un;
    }
    return pa;
}

tka_PackedArr *tka_packed_new_filled_d(tk_State *L, uint8_t dst_reg, double val, double count)
{
    return tka_packed_new_filled_d_at(L, L->ci->base + dst_reg, val, count);
}

tka_PackedArr *tka_packed_new_filled_i_at(tk_State *L, size_t abs_slot, int64_t val, double count)
{
    tka_PackedArr *pa = tka_packed_new_at(L, abs_slot, &tka_packed_int_ops);
    int64_t n = (int64_t)count;
    if (n > 0) {
        int64_t *p;
        uint32_t un;
        tka_packed_grow(L, pa, (uint64_t)n);
        un = (uint32_t)n;
        p = (int64_t *)pa->data;
        if (val == 0) {
            memset(p, 0, (size_t)un * sizeof(int64_t));
        } else {
            uint32_t i;
            for (i = 0; i < un; i++)
                p[i] = val;
        }
        pa->len = un;
    }
    return pa;
}

tka_PackedArr *tka_packed_new_filled_i(tk_State *L, uint8_t dst_reg, int64_t val, double count)
{
    return tka_packed_new_filled_i_at(L, L->ci->base + dst_reg, val, count);
}

/* ---- Native introsort for packed scalar arrays (exact strict-order semantics) ---- */

void tka_sort_order_err(tk_State *L)
{
    tki_runerror(L, "invalid order function for sorting");
    abort();
}

#define TKA_DEF_SCALAR_SORT(NAME, T, HAS_L, CHECK_ORDER) \
static void NAME##_ins(T *a, uint32_t lo, uint32_t hi) \
{ \
    uint32_t i, j; \
    for (i = lo + 1u; i <= hi; i++) { \
        T v = a[i]; \
        j = i; \
        while (j > lo && v < a[j - 1u]) { \
            a[j] = a[j - 1u]; \
            j--; \
        } \
        a[j] = v; \
    } \
} \
static void NAME##_sift(T *a, uint32_t lo, uint32_t count, uint32_t root) \
{ \
    for (;;) { \
        uint32_t child = 2u * root + 1u, big = root; \
        if (child >= count) return; \
        if (a[lo + big] < a[lo + child]) big = child; \
        if (child + 1u < count && a[lo + big] < a[lo + child + 1u]) big = child + 1u; \
        if (big == root) return; \
        { T tmp = a[lo + root]; a[lo + root] = a[lo + big]; a[lo + big] = tmp; } \
        root = big; \
    } \
} \
static void NAME##_heap(T *a, uint32_t lo, uint32_t hi) \
{ \
    uint32_t count = hi - lo + 1u, i; \
    for (i = count / 2u; i-- > 0;) NAME##_sift(a, lo, count, i); \
    for (i = count - 1u; i > 0; i--) { \
        T tmp = a[lo]; a[lo] = a[lo + i]; a[lo + i] = tmp; \
        NAME##_sift(a, lo, i, 0); \
    } \
} \
static void NAME##_quick(HAS_L T *a, uint32_t lo, uint32_t hi, uint32_t budget) \
{ \
    while (lo < hi) { \
        uint32_t mid, i, j, piv; \
        T pv, tmp; \
        if (hi - lo <= 20u) { NAME##_ins(a, lo, hi); return; } \
        if (budget == 0) { NAME##_heap(a, lo, hi); return; } \
        if (a[hi] < a[lo]) { tmp = a[lo]; a[lo] = a[hi]; a[hi] = tmp; } \
        mid = lo + ((hi - lo) >> 1); \
        if (a[mid] < a[lo]) { tmp = a[mid]; a[mid] = a[lo]; a[lo] = tmp; } \
        else if (a[hi] < a[mid]) { tmp = a[mid]; a[mid] = a[hi]; a[hi] = tmp; } \
        piv = hi - 1u; \
        tmp = a[mid]; a[mid] = a[piv]; a[piv] = tmp; \
        pv = a[piv]; \
        i = lo; j = piv; \
        for (;;) { \
            while (a[++i] < pv) { CHECK_ORDER(i >= hi) } \
            while (pv < a[--j]) { CHECK_ORDER(j <= lo) } \
            if (j < i) break; \
            tmp = a[i]; a[i] = a[j]; a[j] = tmp; \
        } \
        tmp = a[piv]; a[piv] = a[i]; a[i] = tmp; \
        budget = (budget >> 1) + (budget >> 2); \
        if (i - lo < hi - i) { \
            if (i > lo) NAME##_quick(HAS_L##_ARG a, lo, i - 1u, budget); \
            lo = i + 1u; \
        } else { \
            NAME##_quick(HAS_L##_ARG a, i + 1u, hi, budget); \
            if (i == 0) return; \
            hi = i - 1u; \
        } \
    } \
}

#define TKA_SL_L tk_State *L,
#define TKA_SL_L_ARG L,
#define TKA_SL_NOL
#define TKA_SL_NOL_ARG
#define TKA_CHK_D(cond) if (tki_unlikely(cond)) tka_sort_order_err(L);
#define TKA_CHK_I(cond) (void)0;

TKA_DEF_SCALAR_SORT(sortd, double, TKA_SL_L, TKA_CHK_D)
TKA_DEF_SCALAR_SORT(sorti, int64_t, TKA_SL_NOL, TKA_CHK_I)

void tka_packed_sort_d(tk_State *L, tka_PackedArr *pa)
{
    if (!pa || pa->len <= 1u)
        return;
    sortd_quick(L, (double *)pa->data, 0u, pa->len - 1u, pa->len);
}

void tka_packed_sort_i(tka_PackedArr *pa)
{
    if (!pa || pa->len <= 1u)
        return;
    sorti_quick((int64_t *)pa->data, 0u, pa->len - 1u, pa->len);
}

/* ---- Fast 2-digit integer formatter & exact fixed-point float formatter ---- */

static const char tka_digits200[201] =
    "0001020304050607080910111213141516171819"
    "2021222324252627282930313233343536373839"
    "4041424344454647484950515253545556575859"
    "6061626364656667686970717273747576777879"
    "8081828384858687888990919293949596979899";

int tka_fmt_i64(char *dst, int64_t v)
{
    char tmp[24];
    char *p = tmp + sizeof(tmp);
    uint64_t u;
    int neg = (v < 0);
    int n;
    u = neg ? (0ULL - (uint64_t)v) : (uint64_t)v;
    while (u >= 100ULL) {
        uint32_t q = (uint32_t)(u % 100ULL) * 2u;
        u /= 100ULL;
        p -= 2;
        p[0] = tka_digits200[q];
        p[1] = tka_digits200[q + 1u];
    }
    if (u >= 10ULL) {
        uint32_t q = (uint32_t)u * 2u;
        p -= 2;
        p[0] = tka_digits200[q];
        p[1] = tka_digits200[q + 1u];
    } else {
        *--p = (char)('0' + (int)u);
    }
    if (neg)
        *--p = '-';
    n = (int)((tmp + sizeof(tmp)) - p);
    memcpy(dst, p, (size_t)n);
    return n;
}

int tka_fmt_fixed(char *dst, size_t cap, double d, int prec)
{
    static const double pow10d[7] = { 1.0, 10.0, 100.0, 1000.0, 10000.0, 100000.0, 1000000.0 };
    static const uint64_t pow10u[7] = { 1ULL, 10ULL, 100ULL, 1000ULL, 10000ULL, 100000ULL, 1000000ULL };
    if (tki_likely(prec >= 0 && prec <= 6 && isfinite(d) && fabs(d) < 1e12 && cap >= 48u)) {
        double ad = fabs(d);
        double scaled = ad * pow10d[prec];
        double fl = floor(scaled);
        double frac = scaled - fl;
        /* The product is rounded: near a half, or where a Double has few
           digits left after the point, it may round the other way. */
        if (tki_likely(scaled < 68719476736.0 && fabs(frac - 0.5) > 1e-4)) {
            uint64_t rounded = (uint64_t)(fl + (frac >= 0.5 ? 1.0 : 0.0));
            uint64_t scale = pow10u[prec];
            uint64_t ip = rounded / scale;
            uint64_t fp = rounded % scale;
            int n = 0;
            if (signbit(d))
                dst[n++] = '-';
            n += tka_fmt_i64(dst + n, (int64_t)ip);
            if (prec > 0) {
                int k;
                dst[n++] = '.';
                for (k = prec - 1; k >= 0; k--) {
                    dst[n + k] = (char)('0' + (int)(fp % 10ULL));
                    fp /= 10ULL;
                }
                n += prec;
            }
            return n;
        }
    }
    {
        int n = snprintf(dst, cap, "%.*f", prec, d);
        return (n > 0 && (size_t)n < cap) ? n : 0;
    }
}

/* ---- Non-escaping packed string array (tka_PackedStrArr) ---- */

static void strarr_dtor(void *payload)
{
    tka_PackedStrArr *sa = (tka_PackedStrArr *)payload;
    if (sa && sa->magic == TKA_STRARR_MAGIC) {
        own_free(sa->owner, sa->spans, (size_t)sa->cap * sizeof(tka_StrSpan));
        own_free(sa->owner, sa->buf, sa->bcap);
        sa->spans = NULL;
        sa->buf = NULL;
        sa->magic = 0;
    }
}

tka_PackedStrArr *tka_strarr_new(tk_State *L, uint8_t dst_reg)
{
    tka_PackedStrArr *sa;
    tk_Value *top_save;
    tk_rawcheckstack(L, 2);
    top_save = L->top;
    sa = (tka_PackedStrArr *)tk_newuserdatadtor(L, sizeof(tka_PackedStrArr), strarr_dtor);
    sa->magic = TKA_STRARR_MAGIC;
    sa->len = 0;
    sa->cap = 0;
    sa->spans = NULL;
    sa->buf = NULL;
    sa->blen = 0;
    sa->bcap = 0;
    sa->live = 0;
    sa->ordered = 1;
    sa->owner = owner_of(L);
    L->stack[L->ci->base + dst_reg] = *(L->top - 1);
    L->top = top_save;
    return sa;
}

void tka_strarr_buf_grow(tk_State *L, tka_PackedStrArr *sa, size_t extra)
{
    size_t need = sa->blen + extra;
    size_t nc = sa->bcap ? sa->bcap : 4096u;
    while (nc < need) {
        if (nc > ((size_t)-1) / 2u)
            tki_throw(L, TK_ERRMEM);
        nc *= 2u;
    }
    sa->buf = (char *)own_realloc(L, sa->owner, sa->buf, sa->bcap, nc);
    sa->bcap = nc;
}

static void strarr_grow_spans(tk_State *L, tka_PackedStrArr *sa, uint32_t need)
{
    uint32_t nc = sa->cap ? sa->cap : 64u;
    while (nc < need) {
        if (nc > 0x3FFFFFFFu)
            tki_throw(L, TK_ERRMEM);
        nc *= 2u;
    }
    if ((uint64_t)nc * sizeof(tka_StrSpan) > (size_t)-1)
        tki_throw(L, TK_ERRMEM);
    sa->spans = (tka_StrSpan *)own_realloc(L, sa->owner, sa->spans, (size_t)sa->cap * sizeof(tka_StrSpan),
                                           (size_t)nc * sizeof(tka_StrSpan));
    sa->cap = nc;
}

static inline uint64_t strspan_prefix(const char *s, uint32_t len)
{
    uint64_t p = 0;
    uint32_t i, m = len < 8u ? len : 8u;
    for (i = 0; i < m; i++)
        p |= ((uint64_t)(unsigned char)s[i]) << (56u - i * 8u);
    return p;
}

/* Drops the text no element uses any more. */
static void strarr_compact(tk_State *L, tka_PackedStrArr *sa)
{
    size_t nc = sa->live * 2u + 4096u, n = 0;
    char *nb = (char *)own_realloc(L, sa->owner, NULL, 0, nc);
    uint32_t i;
    sa->ordered = 1;
    for (i = 0; i < sa->len; i++) {
        tka_StrSpan *sp = &sa->spans[i];
        if (sp->off == 0xFFFFFFFFu) {
            sa->ordered = 0;
            continue;
        }
        if (sp->len > 0)
            memcpy(nb + n, sa->buf + sp->off, sp->len);
        sp->off = (uint32_t)n;
        n += sp->len;
    }
    own_free(sa->owner, sa->buf, sa->bcap);
    sa->buf = nb;
    sa->bcap = nc;
    sa->blen = sa->live = n;
}

void tka_strarr_commit(tk_State *L, tka_PackedStrArr *sa, int64_t idx1, uint32_t off, uint32_t len)
{
    tka_StrSpan *sp;
    if (tki_unlikely(idx1 < 1 || idx1 > 0x3FFFFFFFLL))
        tka_packed_bounds_err(L, (double)idx1, sa->len, 0);
    if (tki_likely((uint32_t)idx1 == sa->len + 1u)) {
        if (tki_unlikely(sa->len == sa->cap))
            strarr_grow_spans(L, sa, sa->len + 1u);
        sp = &sa->spans[sa->len++];
    } else if ((uint32_t)(idx1 - 1) < sa->len) {
        sa->ordered = 0;
        sp = &sa->spans[idx1 - 1];
        sa->live -= sp->len;
    } else {
        uint32_t ni = (uint32_t)idx1;
        uint32_t k;
        sa->ordered = 0;
        if (ni > sa->cap)
            strarr_grow_spans(L, sa, ni);
        for (k = sa->len; k < ni - 1u; k++) {
            sa->spans[k].prefix = 0;
            sa->spans[k].off = 0xFFFFFFFFu;
            sa->spans[k].len = 0;
        }
        sa->len = ni;
        sp = &sa->spans[ni - 1u];
    }
    sp->off = off;
    sp->len = len;
    sp->prefix = (len > 0) ? strspan_prefix(sa->buf + off, len) : 0ULL;
    sa->live += len;
    if (tki_unlikely(sa->blen > 65536u && sa->blen / 4u > sa->live))
        strarr_compact(L, sa);
    if (tki_unlikely(sa->blen >= 0xFFFFFFFFu))
        tki_throw(L, TK_ERRMEM); /* offsets have 32 bits */
}

void tka_strarr_set_str(tk_State *L, tka_PackedStrArr *sa, int64_t idx1, const tk_Value *v)
{
    if (tki_likely(v->tag == TKI_TSTRING)) {
        const tki_String *s = tki_strv(v);
        uint32_t off = (uint32_t)sa->blen;
        if (tki_unlikely(sa->bcap - sa->blen < s->len))
            tka_strarr_buf_grow(L, sa, s->len);
        memcpy(sa->buf + off, tki_strdata(s), s->len);
        sa->blen += s->len;
        tka_strarr_commit(L, sa, idx1, off, s->len);
    } else if (v->tag == TKI_TNIL) {
        if (idx1 >= 1 && (uint64_t)(idx1 - 1) < (uint64_t)sa->len) {
            sa->live -= sa->spans[idx1 - 1].len;
            sa->spans[idx1 - 1].off = 0xFFFFFFFFu;
            sa->spans[idx1 - 1].len = 0;
            sa->spans[idx1 - 1].prefix = 0;
            sa->ordered = 0;
            while (sa->len > 0 && sa->spans[sa->len - 1u].off == 0xFFFFFFFFu)
                sa->len--;
        }
    } else {
        tki_runerror(L, "expected string for packed string array");
    }
}

void tka_strarr_set_cat(tk_State *L, tka_PackedStrArr *sa, int64_t idx1, uint8_t b, uint8_t c, uint32_t frame_top)
{
    tk_Value *base = L->stack + L->ci->base;
    int n = (int)c - (int)b + 1, i;
    uint32_t off = (uint32_t)sa->blen;
    size_t saved_blen = sa->blen;

    for (i = 0; i < n; i++) {
        const tk_Value *v = base + b + i;
        if (v->tag == TKI_TSTRING) {
            const tki_String *s = tki_strv(v);
            if (tki_unlikely(sa->bcap - sa->blen < s->len))
                tka_strarr_buf_grow(L, sa, s->len);
            memcpy(sa->buf + sa->blen, tki_strdata(s), s->len);
            sa->blen += s->len;
        } else if (v->tag == TKI_TNUMBER) {
            double d = v->u.num;
            int64_t iv;
            if (tki_unlikely(sa->bcap - sa->blen < TKI_MAXNUM2STR))
                tka_strarr_buf_grow(L, sa, TKI_MAXNUM2STR);
            if (d >= -4503599627370496.0 && d <= 4503599627370496.0 &&
                (iv = (int64_t)d, (double)iv == d) && (d != 0.0 || !signbit(d))) {
                sa->blen += (size_t)tka_fmt_i64(sa->buf + sa->blen, iv);
            } else {
                sa->blen += (size_t)tki_num2str(sa->buf + sa->blen, d);
            }
        } else {
            /* Metamethod / error fallback: restore blen, run tki_concat, store result string. */
            sa->blen = saved_blen;
            L->top = base + c + 1;
            tki_concat(L, n);
            base = L->stack + L->ci->base;
            tka_strarr_set_str(L, sa, idx1, base + b);
            L->top = base + (frame_top > L->ci->top - L->ci->base ? frame_top : L->ci->top - L->ci->base);
            tka_gccheck(L);
            return;
        }
    }
    tka_strarr_commit(L, sa, idx1, off, (uint32_t)(sa->blen - off));
}

void tka_strarr_get(tk_State *L, const tka_PackedStrArr *sa, int64_t idx1, tk_Value *dst)
{
    if (tki_likely(idx1 >= 1 && (uint64_t)(idx1 - 1) < (uint64_t)sa->len)) {
        const tka_StrSpan *sp = &sa->spans[idx1 - 1];
        if (tki_likely(sp->off != 0xFFFFFFFFu)) {
            tki_String *ts = tki_newlstr(L, sa->buf + sp->off, sp->len);
            tki_setstr(dst, ts);
            tka_gccheck(L);
            return;
        }
    }
    tki_setnil(dst);
}

double tka_strarr_elem_len(tk_State *L, const tka_PackedStrArr *sa, int64_t idx1)
{
    if (tki_likely(idx1 >= 1 && (uint64_t)(idx1 - 1) < (uint64_t)sa->len)) {
        const tka_StrSpan *sp = &sa->spans[idx1 - 1];
        if (tki_likely(sp->off != 0xFFFFFFFFu))
            return (double)sp->len;
    }
    tki_runerror(L, "attempt to get length of a nil value");
    return 0.0;
}

static uint32_t strarr_eff_len(const tka_PackedStrArr *sa)
{
    uint32_t i;
    if (tki_likely(sa->ordered))
        return sa->len;
    for (i = 0; i < sa->len; i++) {
        if (sa->spans[i].off == 0xFFFFFFFFu)
            return i;
    }
    return sa->len;
}

void tka_strarr_joined(tk_State *L, const tka_PackedStrArr *sa, const tk_Value *sepv, tk_Value *dst)
{
    const char *sep = "";
    size_t lsep = 0, total = 0;
    uint32_t n = strarr_eff_len(sa), i;
    tki_String *r;
    char *p;

    if (sepv && sepv->tag != TKI_TNIL) {
        if (tki_unlikely(sepv->tag != TKI_TSTRING))
            tki_runerror(L, "bad argument #2 to 'joined' (string expected)");
        sep = tki_strdata(tki_strv(sepv));
        lsep = tki_strv(sepv)->len;
    }
    if (n == 0) {
        tki_setstr(dst, tki_newlstr(L, "", 0));
        return;
    }
    if (lsep == 0 && sa->ordered && sa->blen > 0) {
        tki_gccheck(L);
        tki_setstr(dst, tki_newlstr(L, sa->buf, sa->blen));
        return;
    }
    for (i = 0; i < n; i++) {
        total += sa->spans[i].len + (i + 1u < n ? lsep : 0u);
        if (tki_unlikely(total >= 0x7FFFFFFFu))
            tki_throw(L, TK_ERRMEM);
    }
    if (total == 0) {
        tki_setstr(dst, tki_newlstr(L, "", 0));
        return;
    }
    tki_gccheck(L);
    if (total > TKI_MAXSMALL) {
        r = tki_strbegin(L, total);
        p = tki_strdata(r);
    } else {
        r = NULL;
        p = tki_sbreserve(L, total);
    }
    for (i = 0; i < n; i++) {
        const tka_StrSpan *sp = &sa->spans[i];
        if (sp->len > 0) {
            memcpy(p, sa->buf + sp->off, sp->len);
            p += sp->len;
        }
        if (i + 1u < n && lsep > 0) {
            memcpy(p, sep, lsep);
            p += lsep;
        }
    }
    if (r) {
        r = tki_strend(L, r);
    } else {
        tki_sbadvance(L->g, total);
        r = tki_sbfinish(L);
    }
    tki_setstr(dst, r);
}

static inline int strspan_less(const char *buf, const tka_StrSpan *a, const tka_StrSpan *b)
{
    if (a->prefix != b->prefix)
        return a->prefix < b->prefix;
    {
        uint32_t m = a->len < b->len ? a->len : b->len;
        if (m > 0) {
            int r = memcmp(buf + a->off, buf + b->off, m);
            if (r != 0)
                return r < 0;
        }
        return a->len < b->len;
    }
}

static void strspan_ins(const char *buf, tka_StrSpan *a, uint32_t lo, uint32_t hi)
{
    uint32_t i, j;
    for (i = lo + 1u; i <= hi; i++) {
        tka_StrSpan v = a[i];
        j = i;
        while (j > lo && strspan_less(buf, &v, &a[j - 1u])) {
            a[j] = a[j - 1u];
            j--;
        }
        a[j] = v;
    }
}

static void strspan_sift(const char *buf, tka_StrSpan *a, uint32_t lo, uint32_t count, uint32_t root)
{
    for (;;) {
        uint32_t child = 2u * root + 1u, big = root;
        if (child >= count) return;
        if (strspan_less(buf, &a[lo + big], &a[lo + child])) big = child;
        if (child + 1u < count && strspan_less(buf, &a[lo + big], &a[lo + child + 1u])) big = child + 1u;
        if (big == root) return;
        { tka_StrSpan tmp = a[lo + root]; a[lo + root] = a[lo + big]; a[lo + big] = tmp; }
        root = big;
    }
}

static void strspan_heap(const char *buf, tka_StrSpan *a, uint32_t lo, uint32_t hi)
{
    uint32_t count = hi - lo + 1u, i;
    for (i = count / 2u; i-- > 0;) strspan_sift(buf, a, lo, count, i);
    for (i = count - 1u; i > 0; i--) {
        tka_StrSpan tmp = a[lo]; a[lo] = a[lo + i]; a[lo + i] = tmp;
        strspan_sift(buf, a, lo, i, 0);
    }
}

static void strspan_quick(const char *buf, tka_StrSpan *a, uint32_t lo, uint32_t hi, uint32_t budget)
{
    while (lo < hi) {
        uint32_t mid, i, j, piv;
        tka_StrSpan pv, tmp;
        if (hi - lo <= 20u) { strspan_ins(buf, a, lo, hi); return; }
        if (budget == 0) { strspan_heap(buf, a, lo, hi); return; }
        if (strspan_less(buf, &a[hi], &a[lo])) { tmp = a[lo]; a[lo] = a[hi]; a[hi] = tmp; }
        mid = lo + ((hi - lo) >> 1);
        if (strspan_less(buf, &a[mid], &a[lo])) { tmp = a[mid]; a[mid] = a[lo]; a[lo] = tmp; }
        else if (strspan_less(buf, &a[hi], &a[mid])) { tmp = a[mid]; a[mid] = a[hi]; a[hi] = tmp; }
        piv = hi - 1u;
        tmp = a[mid]; a[mid] = a[piv]; a[piv] = tmp;
        pv = a[piv];
        i = lo; j = piv;
        for (;;) {
            while (strspan_less(buf, &a[++i], &pv)) {}
            while (strspan_less(buf, &pv, &a[--j])) {}
            if (j < i) break;
            tmp = a[i]; a[i] = a[j]; a[j] = tmp;
        }
        tmp = a[piv]; a[piv] = a[i]; a[i] = tmp;
        budget = (budget >> 1) + (budget >> 2);
        if (i - lo < hi - i) {
            if (i > lo) strspan_quick(buf, a, lo, i - 1u, budget);
            lo = i + 1u;
        } else {
            strspan_quick(buf, a, i + 1u, hi, budget);
            if (i == 0) return;
            hi = i - 1u;
        }
    }
}

void tka_strarr_sort(tka_PackedStrArr *sa)
{
    uint32_t n;
    if (!sa)
        return;
    n = strarr_eff_len(sa);
    if (n <= 1u)
        return;
    sa->ordered = 0;
    strspan_quick(sa->buf, sa->spans, 0u, n - 1u, n);
}

/* ---- Loop StringBuilder (tka_StrBuf, longjmp-safe via GC userdata on >4KB overflow) ---- */

typedef struct tka_SbOverflow {
    char *ptr;
    size_t cap;
    tka_Owner owner;
} tka_SbOverflow;

static void sboverflow_dtor(void *payload)
{
    tka_SbOverflow *o = (tka_SbOverflow *)payload;
    if (o && o->ptr) {
        own_free(o->owner, o->ptr, o->cap);
        o->ptr = NULL;
    }
}

void tka_strbuf_grow(tk_State *L, tka_StrBuf *sb, size_t extra)
{
    size_t need = sb->len + extra;
    size_t nc = sb->cap ? sb->cap * 2u : 8192u;
    char *nb;
    while (nc < need) {
        if (nc > ((size_t)-1) / 2u)
            tki_throw(L, TK_ERRMEM);
        nc *= 2u;
    }
    /* Root heap block in base[root_reg] via GC userdata so neither GC nor longjmp can leak or UAF it.
       The old block stays rooted there until its text is copied. */
    {
        tk_Value *top_save;
        tka_SbOverflow *ov;
        tk_rawcheckstack(L, 2);
        top_save = L->top;
        ov = (tka_SbOverflow *)tk_newuserdatadtor(L, sizeof(tka_SbOverflow), sboverflow_dtor);
        ov->ptr = NULL;
        ov->owner = owner_of(L);
        ov->ptr = nb = (char *)own_realloc(L, ov->owner, NULL, 0, nc);
        ov->cap = nc;
        if (sb->len > 0)
            memcpy(nb, sb->data, sb->len);
        L->stack[L->ci->base + sb->root_reg] = *(L->top - 1);
        L->top = top_save;
    }
    sb->data = nb;
    sb->cap = nc;
}

int tka_strbuf_append_val(tk_State *L, tka_StrBuf *sb, const tk_Value *v)
{
    if (v->tag == TKI_TSTRING) {
        const tki_String *s = tki_strv(v);
        tka_strbuf_append_lit(L, sb, tki_strdata(s), s->len);
        return 1;
    }
    if (v->tag == TKI_TNUMBER) {
        double d = v->u.num;
        int64_t iv;
        if (tki_unlikely(sb->cap - sb->len < TKI_MAXNUM2STR))
            tka_strbuf_grow(L, sb, TKI_MAXNUM2STR);
        if (d >= -4503599627370496.0 && d <= 4503599627370496.0 &&
            (iv = (int64_t)d, (double)iv == d) && (d != 0.0 || !signbit(d))) {
            sb->len += (size_t)tka_fmt_i64(sb->data + sb->len, iv);
        } else {
            sb->len += (size_t)tki_num2str(sb->data + sb->len, d);
        }
        return 1;
    }
    return 0;
}

void tka_strbuf_finish(tk_State *L, tka_StrBuf *sb, tk_Value *dst)
{
    tki_String *ts = tki_newlstr(L, sb->data, sb->len);
    tki_setstr(dst, ts);
    tka_gccheck(L);
}

/* ---- Specialized non-escaping hash maps (tka_NumMap & tka_StrMap) ---- */

void tka_map_nan_err(tk_State *L)
{
    tki_runerror(L, "table index is NaN");
    abort();
}

void tka_map_nil_err(tk_State *L)
{
    tki_runerror(L, "table index is nil");
    abort();
}

static void nummap_dtor(void *payload)
{
    tka_NumMap *m = (tka_NumMap *)payload;
    if (m && m->magic == TKA_NUMMAP_MAGIC) {
        if (m->entries)
            own_free(m->owner, m->entries, ((size_t)m->mask + 1u) * sizeof(tka_NumMapEnt));
        m->entries = NULL;
        m->magic = 0;
    }
}

tka_NumMap *tka_nummap_new(tk_State *L, uint8_t dst_reg)
{
    tka_NumMap *m;
    tk_Value *top_save;
    tk_rawcheckstack(L, 2);
    top_save = L->top;
    m = (tka_NumMap *)tk_newuserdatadtor(L, sizeof(tka_NumMap), nummap_dtor);
    m->magic = TKA_NUMMAP_MAGIC;
    m->mask = 0;
    m->count = 0;
    m->used = 0;
    m->entries = NULL;
    m->owner = owner_of(L);
    L->stack[L->ci->base + dst_reg] = *(L->top - 1);
    L->top = top_save;
    tka_gccheck(L);
    return m;
}

void tka_nummap_grow(tk_State *L, tka_NumMap *m)
{
    uint32_t ocap = m->entries ? (m->mask + 1u) : 0u;
    uint32_t ncap = 16u;
    uint32_t need = (m->count + 1u) * 2u;
    tka_NumMapEnt *ne;
    uint32_t i, nmask;
    while (ncap < need) {
        if (ncap >= (1u << 28))
            tki_throw(L, TK_ERRMEM);
        ncap <<= 1;
    }
    if ((uint64_t)ncap * sizeof(tka_NumMapEnt) > (size_t)-1)
        tki_throw(L, TK_ERRMEM);
    ne = (tka_NumMapEnt *)own_realloc(L, m->owner, NULL, 0, (size_t)ncap * sizeof(tka_NumMapEnt));
    for (i = 0; i < ncap; i++)
        ne[i].kbits = TKA_NMAP_EMPTY;
    nmask = ncap - 1u;
    for (i = 0; i < ocap; i++) {
        uint64_t kb = m->entries[i].kbits;
        if (kb != TKA_NMAP_EMPTY && kb != TKA_NMAP_TOMB) {
            uint64_t x = kb;
            uint32_t idx;
            x ^= x >> 32;
            x *= 0xD6E8FEB86659FD93ULL;
            x ^= x >> 32;
            idx = (uint32_t)x & nmask;
            while (ne[idx].kbits != TKA_NMAP_EMPTY)
                idx = (idx + 1u) & nmask;
            ne[idx].kbits = kb;
            ne[idx].val = m->entries[i].val;
        }
    }
    own_free(m->owner, m->entries, (size_t)ocap * sizeof(tka_NumMapEnt));
    m->entries = ne;
    m->mask = nmask;
    m->used = m->count;
}

static void strmap_dtor(void *payload)
{
    tka_StrMap *m = (tka_StrMap *)payload;
    if (m && m->magic == TKA_STRMAP_MAGIC) {
        if (m->entries)
            own_free(m->owner, m->entries, ((size_t)m->mask + 1u) * sizeof(tka_StrMapEnt));
        m->entries = NULL;
        m->magic = 0;
    }
}

tka_StrMap *tka_strmap_new(tk_State *L, uint8_t dst_reg)
{
    tka_StrMap *m;
    tki_Udata *u;
    tki_Table *anchor;
    tk_Value *top_save;
    tk_rawcheckstack(L, 3);
    top_save = L->top;
    m = (tka_StrMap *)tk_newuserdatadtor(L, sizeof(tka_StrMap), strmap_dtor);
    m->magic = TKA_STRMAP_MAGIC;
    m->mask = 0;
    m->count = 0;
    m->used = 0;
    m->entries = NULL;
    m->owner = owner_of(L);
    m->anchor = NULL;
    m->anchor_len = 0;
    u = tki_udv(L->top - 1);
    anchor = tki_newtable(L, 16, 0);
    u->meta = anchor;
    tki_barrierobj(L->g, &u->h, &anchor->h);
    m->anchor = anchor;
    L->stack[L->ci->base + dst_reg] = *(L->top - 1);
    L->top = top_save;
    tka_gccheck(L);
    return m;
}

static void strmap_compact_anchor(tk_State *L, tka_StrMap *m)
{
    tki_Table *a = m->anchor;
    uint32_t cap = m->entries ? (m->mask + 1u) : 0u;
    uint32_t i, n = 0;
    if (m->count > a->asize) {
        uint32_t ns = a->asize ? a->asize : 16u;
        while (ns < m->count) ns <<= 1;
        tki_resize(L, a, ns, 0);
    }
    for (i = 0; i < cap; i++) {
        tki_String *ek = m->entries[i].key;
        if (ek != NULL && ek != TKA_SMAP_TOMB) {
            tki_setstr(&a->array[n++], ek);
            tki_barrierobj(L->g, &a->h, &ek->h);
        }
    }
    for (i = n; i < m->anchor_len && i < a->asize; i++)
        tki_setnil(&a->array[i]);
    m->anchor_len = n;
}

void tka_strmap_anchor_grow(tk_State *L, tka_StrMap *m, tki_String *k)
{
    tki_Table *a = m->anchor;
    if (m->anchor_len > m->count * 2u + 64u) {
        strmap_compact_anchor(L, m);
        return; /* k is already in m->entries and was just anchored by compaction */
    }
    tki_resize(L, a, a->asize ? a->asize * 2u : 32u, 0);
    tki_setstr(&a->array[m->anchor_len++], k);
    tki_barrierobj(L->g, &a->h, &k->h);
}

void tka_strmap_grow(tk_State *L, tka_StrMap *m)
{
    uint32_t ocap = m->entries ? (m->mask + 1u) : 0u;
    uint32_t ncap = 16u;
    uint32_t need = (m->count + 1u) * 2u;
    tka_StrMapEnt *ne;
    uint32_t i, nmask;
    while (ncap < need) {
        if (ncap >= (1u << 28))
            tki_throw(L, TK_ERRMEM);
        ncap <<= 1;
    }
    if ((uint64_t)ncap * sizeof(tka_StrMapEnt) > (size_t)-1)
        tki_throw(L, TK_ERRMEM);
    ne = (tka_StrMapEnt *)own_realloc(L, m->owner, NULL, 0, (size_t)ncap * sizeof(tka_StrMapEnt));
    memset(ne, 0, (size_t)ncap * sizeof(tka_StrMapEnt));
    nmask = ncap - 1u;
    for (i = 0; i < ocap; i++) {
        tki_String *ek = m->entries[i].key;
        if (ek != NULL && ek != TKA_SMAP_TOMB) {
            uint32_t idx = ek->hash & nmask;
            while (ne[idx].key != NULL)
                idx = (idx + 1u) & nmask;
            ne[idx].key = ek;
            ne[idx].val = m->entries[i].val;
        }
    }
    own_free(m->owner, m->entries, (size_t)ocap * sizeof(tka_StrMapEnt));
    m->entries = ne;
    m->mask = nmask;
    m->used = m->count;
    if (m->anchor_len > m->count * 2u + 64u)
        strmap_compact_anchor(L, m);
}
