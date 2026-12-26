/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** TIR specialization & scalar unboxing pass.
**
** 1. Runs sound CFG forward dataflow type inference per prototype over
**    the lattice { TOP -> DOUBLE/INT/BOOL/VECTOR/NIL/STRING/TABLE/PROTO/EXTERN/MATH -> ANY }.
** 2. Resolves intra-module direct calls (direct_proto), direct C host calls
**    (extern_id), and pure <math.h> calls (math_op).
** 3. Selects registers that are strictly single-scalar-typed across all defs
**    and never captured by reference (TKT_TIR_UPREF) for native C local unboxing.
** 4. Marks eligible typed prototypes with Dual-ABI fast entrypoints (has_fast_abi,
**    fast_needs_L, is_inline_leaf) and iterates to fixed point with effect analysis.
*/
#include <stdlib.h>
#include <string.h>

#include "aot.h"

enum {
    RV_TOP = 0,
    RV_TY,
    RV_PROTO,
    RV_EXTERN,
    RV_MATH,
    RV_REQUIRE,
    RV_KSTR,
    RV_MODULE,
    RV_STRUCT,
    RV_STRUCT_PTR,
    RV_PACKED_ARR,
    RV_PACKED_METHOD,
    RV_ANY
};

typedef struct RegVal {
    uint8_t kind;
    uint8_t ty;
    int32_t id;
} RegVal;

static RegVal rv_top(void) { RegVal r = { RV_TOP, TKT_TIR_ANY, -1 }; return r; }
static RegVal rv_any(void) { RegVal r = { RV_ANY, TKT_TIR_ANY, -1 }; return r; }
static RegVal rv_ty(uint8_t t)
{
    RegVal r;
    if (t == TKT_TIR_ANY)
        return rv_any();
    r.kind = RV_TY;
    r.ty = t;
    r.id = -1;
    return r;
}
static RegVal rv_proto(int32_t pid) { RegVal r = { RV_PROTO, TKT_TIR_ANY, pid }; return r; }
static RegVal rv_extern(int32_t eid) { RegVal r = { RV_EXTERN, TKT_TIR_ANY, eid }; return r; }
static RegVal rv_math(uint8_t mop) { RegVal r = { RV_MATH, TKT_TIR_ANY, (int32_t)mop }; return r; }
static RegVal rv_require(void) { RegVal r = { RV_REQUIRE, TKT_TIR_ANY, -1 }; return r; }
static RegVal rv_kstr(int32_t sidx) { RegVal r = { RV_KSTR, TKT_TIR_STRING, sidx }; return r; }
static RegVal rv_module(int32_t sidx) { RegVal r = { RV_MODULE, TKT_TIR_TABLE, sidx }; return r; }
static RegVal rv_struct(int32_t sid) { RegVal r = { RV_STRUCT, TKT_TIR_STRUCT, sid }; return r; }
static RegVal rv_struct_ptr(int32_t sid) { RegVal r = { RV_STRUCT_PTR, TKT_TIR_STRUCT, sid }; return r; }
static RegVal rv_packed_arr(int32_t sid) { RegVal r = { RV_PACKED_ARR, TKT_TIR_PACKED_ARRAY, sid }; return r; }
static RegVal rv_packed_method(uint8_t pop, int32_t sid) { RegVal r = { RV_PACKED_METHOD, pop, sid }; return r; }

static int rv_eq(RegVal a, RegVal b)
{
    return a.kind == b.kind && a.ty == b.ty && a.id == b.id;
}

static RegVal rv_join(RegVal a, RegVal b)
{
    if (a.kind == RV_TOP) return b;
    if (b.kind == RV_TOP) return a;
    if (rv_eq(a, b)) return a;
    return rv_any();
}

static int is_scalar_ty(uint8_t t)
{
    return t == TKT_TIR_DOUBLE || t == TKT_TIR_INT || t == TKT_TIR_BOOL || t == TKT_TIR_VECTOR;
}

static int is_fast_param_ty(uint8_t t)
{
    return is_scalar_ty(t) || t == TKT_TIR_STRUCT || t == TKT_TIR_PACKED_ARRAY;
}

static int is_fast_ret_ty(uint8_t t)
{
    return is_scalar_ty(t) || t == TKT_TIR_STRUCT;
}

static int16_t find_arr_hint(const tkt_TirModule *m, uint32_t line)
{
    uint32_t i;
    if (!m || line == 0)
        return -1;
    for (i = 0; i < m->narr_hints; i++) {
        if (m->arr_hints[i].line == line) {
            int16_t sid = m->arr_hints[i].struct_id;
            if (sid >= 0 && (uint32_t)sid < m->nstructs && m->structs[sid].is_value)
                return sid;
        }
    }
    return -1;
}

static int16_t match_value_struct_tmpl(const tkt_TirModule *m, const tkt_TirConst *kc)
{
    uint32_t si, fi, ti;
    if (!m || !kc || kc->kind != TKT_TIR_KTEMPLATE)
        return -1;
    for (si = 0; si < m->nstructs; si++) {
        const tkt_TirStruct *st = &m->structs[si];
        int all_ok = 1;
        if (!st->is_value || st->nfields != kc->u.tmpl.nfields)
            continue;
        for (ti = 0; ti < kc->u.tmpl.nfields; ti++) {
            const tkt_TirString *ks = &m->strings[kc->u.tmpl.fields[ti].key_str];
            int found = 0;
            for (fi = 0; fi < st->nfields; fi++) {
                if (st->fields[fi].name && strlen(st->fields[fi].name) == ks->len &&
                    memcmp(st->fields[fi].name, ks->data, ks->len) == 0) {
                    found = 1;
                    break;
                }
            }
            if (!found) {
                all_ok = 0;
                break;
            }
        }
        if (all_ok)
            return (int16_t)si;
    }
    return -1;
}

static int16_t find_struct_field(const tkt_TirStruct *st, const char *name, uint32_t len)
{
    uint32_t fi;
    if (!st || !name)
        return -1;
    for (fi = 0; fi < st->nfields; fi++) {
        if (st->fields[fi].name && strlen(st->fields[fi].name) == len &&
            memcmp(st->fields[fi].name, name, len) == 0)
            return (int16_t)fi;
    }
    return -1;
}

static int32_t find_struct_method(const tkt_TirStruct *st, const char *name, uint32_t len)
{
    uint32_t mi;
    if (!st || !name)
        return -1;
    for (mi = 0; mi < st->nmethods; mi++) {
        if (st->method_names[mi] && strlen(st->method_names[mi]) == len &&
            memcmp(st->method_names[mi], name, len) == 0)
            return st->method_protos[mi];
    }
    return -1;
}

static int is_extern_abi_ty(uint8_t t)
{
    return is_scalar_ty(t) || t == TKT_TIR_STRING;
}

static uint8_t match_math_name(const char *s, uint32_t len)
{
#define M(lit, op) if (len == sizeof(lit) - 1 && memcmp(s, lit, sizeof(lit) - 1) == 0) return (op)
    M("abs",     TKT_MATH_ABS);
    M("floor",   TKT_MATH_FLOOR);
    M("ceil",    TKT_MATH_CEIL);
    M("round",   TKT_MATH_ROUND);
    M("sqrt",    TKT_MATH_SQRT);
    M("sin",     TKT_MATH_SIN);
    M("cos",     TKT_MATH_COS);
    M("tan",     TKT_MATH_TAN);
    M("asin",    TKT_MATH_ASIN);
    M("acos",    TKT_MATH_ACOS);
    M("atan",    TKT_MATH_ATAN);
    M("atan2",   TKT_MATH_ATAN2);
    M("exp",     TKT_MATH_EXP);
    M("log",     TKT_MATH_LOG);
    M("pow",     TKT_MATH_POW);
    M("min",     TKT_MATH_MIN2);
    M("max",     TKT_MATH_MAX2);
    M("clamped", TKT_MATH_CLAMPED);
    M("sign",    TKT_MATH_SIGN);
#undef M
    return TKT_MATH_NONE;
}

static uint8_t math_op_arity(uint8_t mop)
{
    switch (mop) {
    case TKT_MATH_ATAN2:
    case TKT_MATH_POW:
    case TKT_MATH_MIN2:
    case TKT_MATH_MAX2:
        return 2;
    case TKT_MATH_CLAMPED:
        return 3;
    default:
        return 1;
    }
}

static int32_t find_extern(const tkt_TirModule *m, const char *mod, uint32_t modlen,
                           const char *mem, uint32_t memlen)
{
    uint32_t i;
    for (i = 0; i < m->nexterns; i++) {
        const tkt_TirExtern *ef = &m->externs[i];
        if (strlen(ef->module_name) == modlen && memcmp(ef->module_name, mod, modlen) == 0 &&
            strlen(ef->member_name) == memlen && memcmp(ef->member_name, mem, memlen) == 0)
            return (int32_t)i;
    }
    return -1;
}

static int extern_is_direct_eligible(const tkt_TirExtern *ef, uint8_t nargs, uint8_t c_res, int use_fast_params)
{
    uint8_t i;
    int c_ok = (c_res > 0) ? ((int)c_res - 1 <= 1) : (ef->nrets <= 1 && !use_fast_params);
    if (!c_ok)
        return 0;
    if (ef->nrets > 1)
        return 0;
    if (nargs != ef->nparams || ef->nreq != ef->nparams)
        return 0;
    for (i = 0; i < ef->nparams; i++) {
        if (!is_extern_abi_ty(ef->param_types[i]))
            return 0;
    }
    if (ef->nrets == 1 && !is_scalar_ty(ef->ret_type))
        return 0;
    return 1;
}

static uint8_t const_to_tir_ty(const tkt_TirConst *kc)
{
    switch (kc->kind) {
    case TKT_TIR_KNIL:      return TKT_TIR_NIL;
    case TKT_TIR_KFALSE:
    case TKT_TIR_KTRUE:     return TKT_TIR_BOOL;
    case TKT_TIR_KNUMBER:   return TKT_TIR_DOUBLE;
    case TKT_TIR_KINTEGER:  return TKT_TIR_INT;
    case TKT_TIR_KVECTOR:   return TKT_TIR_VECTOR;
    case TKT_TIR_KSTRING:   return TKT_TIR_STRING;
    case TKT_TIR_KTEMPLATE: return TKT_TIR_TABLE;
    default:                return TKT_TIR_ANY;
    }
}

/* Result type of binary arithmetic on two known types. */
static RegVal arith_result(uint16_t op, RegVal b, RegVal c)
{
    if (b.kind == RV_TY && c.kind == RV_TY) {
        if (b.ty == TKT_TIR_DOUBLE && c.ty == TKT_TIR_DOUBLE)
            return rv_ty(TKT_TIR_DOUBLE);
        if (b.ty == TKT_TIR_INT && c.ty == TKT_TIR_INT && op != TKT_TIROP_POW && op != TKT_TIROP_POWK)
            return rv_ty(TKT_TIR_INT);
        if (b.ty == TKT_TIR_VECTOR && c.ty == TKT_TIR_VECTOR &&
            op != TKT_TIROP_MOD && op != TKT_TIROP_POW && op != TKT_TIROP_MODK && op != TKT_TIROP_POWK)
            return rv_ty(TKT_TIR_VECTOR);
        if (((b.ty == TKT_TIR_VECTOR && c.ty == TKT_TIR_DOUBLE) ||
             (b.ty == TKT_TIR_DOUBLE && c.ty == TKT_TIR_VECTOR)) &&
            (op == TKT_TIROP_MUL || op == TKT_TIROP_DIV || op == TKT_TIROP_IDIV ||
             op == TKT_TIROP_MULK || op == TKT_TIROP_DIVK || op == TKT_TIROP_IDIVK ||
             op == TKT_TIROP_RDIVK))
            return rv_ty(TKT_TIR_VECTOR);
    }
    return rv_any();
}

typedef struct ProtoAnalysis {
    uint8_t upref_reg[256];      /* 1 if any child captures this reg via UPREF */
    uint8_t tainted_reg[256];    /* 1 if reg written by multret/vararg/non-scalar */
    uint8_t scalar_mask[256];    /* bitmask of scalar types written to reg r (1=D, 2=I, 4=B, 8=V) */
    RegVal  all_defs[256];       /* join of all definitions to reg r across entire proto */
    int16_t ptr_defs[256];       /* -2 unseen, -1 conflict, >= 0 single struct_id */
    int16_t val_defs[256];       /* -2 unseen, -1 conflict, >= 0 single struct_id */
    int16_t pa_defs[256];        /* -2 unseen, -1 conflict, >= 0 single struct_id for pa_rN */
    uint64_t val_mask[256];      /* bit sid: reg holds stack value struct s<sid>_r<r> */
    uint64_t ptr_mask[256];      /* bit sid: reg holds struct pointer p<sid>_r<r> */
    uint64_t boxed_struct_sids;  /* bit sid: struct sid escapes to boxed ops in this proto */
    uint32_t boxed_struct_line[64];
    uint16_t boxed_struct_op[64];
    RegVal  uv_in[256];          /* immutable UPVAL values inherited from parent proto */
} ProtoAnalysis;

static void mark_boxed_struct(ProtoAnalysis *pa, RegVal v, uint32_t line, uint16_t op)
{
    if ((v.kind == RV_STRUCT || v.kind == RV_STRUCT_PTR) && v.id >= 0 && v.id < 64) {
        uint64_t bit = (1ULL << (unsigned)v.id);
        if (!(pa->boxed_struct_sids & bit)) {
            pa->boxed_struct_line[v.id] = line;
            pa->boxed_struct_op[v.id] = op;
        }
        pa->boxed_struct_sids |= bit;
    }
}

static int struct_is_boxed(const ProtoAnalysis *pa, int16_t sid)
{
    return (sid >= 0 && sid < 64 && (pa->boxed_struct_sids & (1ULL << (unsigned)sid)) != 0);
}

static uint8_t scalar_bit(uint8_t ty)
{
    if (ty == TKT_TIR_DOUBLE) return 1u;
    if (ty == TKT_TIR_INT)    return 2u;
    if (ty == TKT_TIR_BOOL)   return 4u;
    if (ty == TKT_TIR_VECTOR) return 8u;
    return 0u;
}

static void record_sid(int16_t arr[256], uint8_t r, int16_t sid)
{
    if (arr[r] == -2)
        arr[r] = sid;
    else if (arr[r] != sid)
        arr[r] = -1;
}

static void record_def(ProtoAnalysis *pa, uint8_t r, RegVal v)
{
    if (pa->upref_reg[r]) {
        pa->all_defs[r] = rv_any();
        return;
    }
    /* Static callee handles and transient struct pointers live in their own locals
       or vanish in fast-ABI and never conflict with scalar results in the same reg. */
    if (v.kind == RV_PROTO || v.kind == RV_EXTERN || v.kind == RV_MATH ||
        v.kind == RV_REQUIRE || v.kind == RV_PACKED_METHOD)
        return;
    if (v.kind == RV_STRUCT_PTR) {
        record_sid(pa->ptr_defs, r, (int16_t)v.id);
        if (v.id >= 0 && v.id < 64)
            pa->ptr_mask[r] |= (1ULL << (unsigned)v.id);
        return;
    }
    if (v.kind == RV_STRUCT) {
        record_sid(pa->val_defs, r, (int16_t)v.id);
        if (v.id >= 0 && v.id < 64)
            pa->val_mask[r] |= (1ULL << (unsigned)v.id);
        pa->all_defs[r] = rv_join(pa->all_defs[r], v);
        return;
    }
    if (v.kind == RV_PACKED_ARR) {
        record_sid(pa->pa_defs, r, (int16_t)v.id);
        pa->all_defs[r] = rv_join(pa->all_defs[r], v);
        return;
    }
    if (v.kind == RV_TY && is_scalar_ty(v.ty))
        pa->scalar_mask[r] |= scalar_bit(v.ty);
    if (v.kind == RV_KSTR) {
        pa->all_defs[r] = rv_join(pa->all_defs[r], rv_ty(TKT_TIR_STRING));
        return;
    }
    if (v.kind == RV_MODULE) {
        pa->all_defs[r] = rv_join(pa->all_defs[r], rv_ty(TKT_TIR_TABLE));
        return;
    }
    pa->all_defs[r] = rv_join(pa->all_defs[r], v);
}

static void analyze_proto(tkt_TirModule *m, tkt_TirProto *p, ProtoAnalysis *all_pa, int use_fast_params)
{
    ProtoAnalysis *pa = &all_pa[p->id];
    uint32_t nbb = p->nblocks;
    RegVal (*in_st)[256] = (RegVal (*)[256])calloc(nbb, sizeof(*in_st));
    uint8_t *visited = (uint8_t *)calloc(nbb, 1);
    uint8_t *in_work = (uint8_t *)calloc(nbb, 1);
    uint32_t *work = (uint32_t *)malloc((size_t)(nbb + 1) * sizeof(uint32_t));
    uint32_t whead = 0, wtail = 0;
    uint32_t r, bi, ii;

    if (!in_st || !visited || !in_work || !work) {
        free(in_st); free(visited); free(in_work); free(work);
        return;
    }

    for (r = 0; r < 256; r++) {
        pa->all_defs[r] = rv_top();
        pa->ptr_defs[r] = -2;
        pa->val_defs[r] = -2;
        pa->pa_defs[r] = -2;
        pa->val_mask[r] = 0;
        pa->ptr_mask[r] = 0;
        pa->scalar_mask[r] = 0;
        pa->tainted_reg[r] = 0;
    }

    /* Seed entry block bb0 state. */
    for (r = 0; r < p->maxregs; r++) {
        if (r < p->nparams) {
            if (use_fast_params && !pa->upref_reg[r]) {
                if (is_scalar_ty(p->param_ty[r]))
                    in_st[0][r] = rv_ty(p->param_ty[r]);
                else if (p->param_ty[r] == TKT_TIR_STRUCT && p->param_struct[r] >= 0)
                    in_st[0][r] = rv_struct_ptr(p->param_struct[r]);
                else if (p->param_ty[r] == TKT_TIR_PACKED_ARRAY && p->param_struct[r] >= 0)
                    in_st[0][r] = rv_packed_arr(p->param_struct[r]);
                else
                    in_st[0][r] = rv_any();
            } else {
                in_st[0][r] = rv_any();
            }
        } else {
            in_st[0][r] = rv_top();
        }
        record_def(pa, (uint8_t)r, in_st[0][r]);
    }
    visited[0] = 1;
    in_work[0] = 1;
    work[wtail++] = 0;

    while (whead != wtail) {
        uint32_t b = work[whead];
        const tkt_TirBlock *blk = &p->blocks[b];
        RegVal st[256];
        int32_t succs[2];
        int si;

        whead = (whead + 1) % (nbb + 1);
        in_work[b] = 0;
        memcpy(st, in_st[b], sizeof st);

        for (ii = 0; ii < blk->ninsts; ii++) {
            tkt_TirInst *in = &p->insts[blk->first_inst + ii];
            uint8_t a = in->a;
            RegVal res = rv_any();
            int writes_a = 0;

            in->ty = TKT_TIR_ANY;
            in->direct_proto = -1;
            in->extern_id = -1;
            in->math_op = TKT_MATH_NONE;
            in->struct_id = -1;
            in->field_idx = -1;
            in->packed_op = TKT_PACKED_NONE;
            in->struct_is_ptr = 0;

            switch (in->op) {
            case TKT_TIROP_MOV:
                res = st[in->b];
                if (res.kind == RV_TY && is_scalar_ty(res.ty)) {
                    in->ty = res.ty;
                } else if (res.kind == RV_STRUCT && res.id >= 0) {
                    in->ty = TKT_TIR_STRUCT;
                    in->struct_id = (int16_t)res.id;
                } else if (res.kind == RV_STRUCT_PTR && res.id >= 0) {
                    in->ty = TKT_TIR_STRUCT;
                    in->struct_id = (int16_t)res.id;
                    in->struct_is_ptr = 1;
                } else if (res.kind == RV_PACKED_ARR && res.id >= 0) {
                    in->ty = TKT_TIR_PACKED_ARRAY;
                    in->struct_id = (int16_t)res.id;
                }
                if (res.kind == RV_PROTO || res.kind == RV_EXTERN || res.kind == RV_MATH)
                    pa->tainted_reg[in->b] = 1;
                writes_a = 1;
                break;
            case TKT_TIROP_KNIL:
                for (r = a; r <= (uint32_t)a + (uint32_t)in->b && r < p->maxregs; r++) {
                    st[r] = rv_ty(TKT_TIR_NIL);
                    record_def(pa, (uint8_t)r, st[r]);
                }
                break;
            case TKT_TIROP_KBOOL:
            case TKT_TIROP_NOT:
            case TKT_TIROP_ISTYPE:
            case TKT_TIROP_ISA:
                in->ty = TKT_TIR_BOOL;
                res = rv_ty(TKT_TIR_BOOL);
                writes_a = 1;
                break;
            case TKT_TIROP_KNUM:
                in->ty = TKT_TIR_DOUBLE;
                res = rv_ty(TKT_TIR_DOUBLE);
                writes_a = 1;
                break;
            case TKT_TIROP_KCONST:
                if (p->consts[in->imm].kind == TKT_TIR_KSTRING) {
                    res = rv_kstr((int32_t)p->consts[in->imm].u.str_idx);
                    in->ty = TKT_TIR_STRING;
                } else {
                    uint8_t kt = const_to_tir_ty(&p->consts[in->imm]);
                    res = rv_ty(kt);
                    in->ty = kt;
                }
                writes_a = 1;
                break;
            case TKT_TIROP_UGET:
                if (in->b < p->nupvals && p->upvals[in->b].kind == TKT_TIR_UPVAL &&
                    pa->uv_in[in->b].kind != RV_TOP) {
                    res = pa->uv_in[in->b];
                } else {
                    res = rv_any();
                }
                writes_a = 1;
                break;
            case TKT_TIROP_GPATH: {
                const tkt_TirConst *kc = &p->consts[in->imm];
                res = rv_any();
                if (kc->kind == TKT_TIR_KIMPORT && kc->u.imp.n == 2) {
                    const tkt_TirString *s0 = &m->strings[kc->u.imp.names[0]];
                    const tkt_TirString *s1 = &m->strings[kc->u.imp.names[1]];
                    int32_t eid = find_extern(m, s0->data, s0->len, s1->data, s1->len);
                    if (eid >= 0) {
                        res = rv_extern(eid);
                    } else if (s0->len == 4 && memcmp(s0->data, "Math", 4) == 0) {
                        uint8_t mop = match_math_name(s1->data, s1->len);
                        if (mop != TKT_MATH_NONE)
                            res = rv_math(mop);
                    }
                }
                writes_a = 1;
                break;
            }
            case TKT_TIROP_GGET: {
                const tkt_TirConst *kc = &p->consts[in->imm];
                res = rv_any();
                if (kc->kind == TKT_TIR_KSTRING) {
                    const tkt_TirString *s0 = &m->strings[kc->u.str_idx];
                    int32_t eid = find_extern(m, "", 0, s0->data, s0->len);
                    if (eid >= 0) {
                        res = rv_extern(eid);
                        in->extern_id = eid;
                    } else if (s0->len == 7 && memcmp(s0->data, "require", 7) == 0)
                        res = rv_require();
                    else if (use_fast_params && s0->len == 6 && memcmp(s0->data, "Vector", 6) == 0)
                        res = rv_require(); /* static handle; does not taint Vector result slot */
                }
                writes_a = 1;
                break;
            }
            case TKT_TIROP_TNEW: {
                int16_t sid = (!p->has_try && in->b == 0 && in->c == 0) ? find_arr_hint(m, in->line) : -1;
                if (sid >= 0) {
                    in->ty = TKT_TIR_PACKED_ARRAY;
                    in->struct_id = sid;
                    in->packed_op = TKT_PACKED_NEW;
                    res = rv_packed_arr(sid);
                } else {
                    res = rv_ty(TKT_TIR_TABLE);
                }
                writes_a = 1;
                break;
            }
            case TKT_TIROP_TCLONE:
            case TKT_TIROP_TCLONER:
                res = rv_ty(TKT_TIR_TABLE);
                writes_a = 1;
                break;
            case TKT_TIROP_TOBJ: {
                int16_t sid = (!p->has_try && !pa->upref_reg[a]) ? match_value_struct_tmpl(m, &p->consts[in->imm]) : -1;
                if (sid >= 0)
                    in->struct_id = sid;
                if (sid >= 0 && !struct_is_boxed(pa, sid)) {
                    in->ty = TKT_TIR_STRUCT;
                    res = rv_struct(sid);
                } else {
                    res = rv_ty(TKT_TIR_TABLE);
                }
                writes_a = 1;
                break;
            }
            case TKT_TIROP_CLOSURE: {
                uint32_t cid = p->children[in->imm];
                res = rv_proto((int32_t)cid);
                writes_a = 1;
                /* Propagate immutable UPVAL captures into child prototype. */
                {
                    const tkt_TirProto *ch = &m->protos[cid];
                    ProtoAnalysis *cpa = &all_pa[cid];
                    uint32_t u;
                    for (u = 0; u < ch->nupvals; u++) {
                        if (ch->upvals[u].kind == TKT_TIR_UPVAL) {
                            RegVal srcv = (ch->upvals[u].idx == a) ? rv_proto((int32_t)cid) : st[ch->upvals[u].idx];
                            if (pa->upref_reg[ch->upvals[u].idx])
                                srcv = rv_any();
                            cpa->uv_in[u] = rv_join(cpa->uv_in[u], srcv);
                        } else if (ch->upvals[u].kind == TKT_TIR_UPUP) {
                            RegVal srcv = pa->uv_in[ch->upvals[u].idx];
                            cpa->uv_in[u] = rv_join(cpa->uv_in[u], srcv);
                        }
                    }
                }
                break;
            }
            case TKT_TIROP_ADD:
            case TKT_TIROP_SUB:
            case TKT_TIROP_MUL:
            case TKT_TIROP_DIV:
            case TKT_TIROP_MOD:
            case TKT_TIROP_POW:
            case TKT_TIROP_IDIV:
                res = arith_result(in->op, st[in->b], st[in->c]);
                if (res.kind == RV_TY)
                    in->ty = res.ty;
                writes_a = 1;
                break;
            case TKT_TIROP_ADDK:
            case TKT_TIROP_SUBK:
            case TKT_TIROP_MULK:
            case TKT_TIROP_DIVK:
            case TKT_TIROP_MODK:
            case TKT_TIROP_POWK:
            case TKT_TIROP_IDIVK: {
                RegVal kv = rv_ty(const_to_tir_ty(&p->consts[in->c]));
                res = arith_result(in->op, st[in->b], kv);
                if (res.kind == RV_TY)
                    in->ty = res.ty;
                writes_a = 1;
                break;
            }
            case TKT_TIROP_RSUBK:
            case TKT_TIROP_RDIVK: {
                RegVal kv = rv_ty(const_to_tir_ty(&p->consts[in->c]));
                res = arith_result(in->op, kv, st[in->b]);
                if (res.kind == RV_TY)
                    in->ty = res.ty;
                writes_a = 1;
                break;
            }
            case TKT_TIROP_NEG:
                if (st[in->b].kind == RV_TY &&
                    (st[in->b].ty == TKT_TIR_DOUBLE || st[in->b].ty == TKT_TIR_INT || st[in->b].ty == TKT_TIR_VECTOR)) {
                    res = st[in->b];
                    in->ty = res.ty;
                } else {
                    res = rv_any();
                }
                writes_a = 1;
                break;
            case TKT_TIROP_LEN:
                if (st[in->b].kind == RV_PACKED_ARR && st[in->b].id >= 0) {
                    in->ty = TKT_TIR_DOUBLE;
                    in->struct_id = (int16_t)st[in->b].id;
                    in->packed_op = TKT_PACKED_COUNT;
                    res = rv_ty(TKT_TIR_DOUBLE);
                } else {
                    /* __len metamethod may return any type; keep boxed unless proven. */
                    res = rv_any();
                }
                writes_a = 1;
                break;
            case TKT_TIROP_CAT:
            case TKT_TIROP_ICAT:
                res = rv_ty(TKT_TIR_STRING);
                writes_a = 1;
                break;
            case TKT_TIROP_JT:
            case TKT_TIROP_JF:
            case TKT_TIROP_JNIL:
            case TKT_TIROP_JNNIL:
                if (st[in->a].kind == RV_TY && is_scalar_ty(st[in->a].ty))
                    in->ty = st[in->a].ty;
                break;
            case TKT_TIROP_JEQK:
            case TKT_TIROP_JNEK: {
                uint8_t kt = const_to_tir_ty(&p->consts[in->extra]);
                if (st[in->a].kind == RV_TY && st[in->a].ty == kt)
                    in->ty = kt;
                else
                    mark_boxed_struct(pa, st[in->a], in->line, in->op);
                break;
            }
            case TKT_TIROP_JEQ:
            case TKT_TIROP_JNE:
            case TKT_TIROP_JLT:
            case TKT_TIROP_JLE:
            case TKT_TIROP_JNLT:
            case TKT_TIROP_JNLE:
                if (st[in->a].kind == RV_TY && st[in->b].kind == RV_TY && st[in->a].ty == st[in->b].ty)
                    in->ty = st[in->a].ty;
                else {
                    mark_boxed_struct(pa, st[in->a], in->line, in->op);
                    mark_boxed_struct(pa, st[in->b], in->line, in->op);
                }
                break;
            case TKT_TIROP_TGET:
                if (st[in->b].kind == RV_PACKED_ARR && st[in->b].id >= 0 &&
                    !struct_is_boxed(pa, (int16_t)st[in->b].id) &&
                    st[in->c].kind == RV_TY && st[in->c].ty == TKT_TIR_DOUBLE) {
                    in->ty = TKT_TIR_STRUCT;
                    in->struct_id = (int16_t)st[in->b].id;
                    in->struct_is_ptr = 1;
                    res = rv_struct_ptr(st[in->b].id);
                } else {
                    res = rv_any();
                }
                writes_a = 1;
                break;
            case TKT_TIROP_TGETN:
                if (st[in->b].kind == RV_PACKED_ARR && st[in->b].id >= 0 &&
                    !struct_is_boxed(pa, (int16_t)st[in->b].id)) {
                    in->ty = TKT_TIR_STRUCT;
                    in->struct_id = (int16_t)st[in->b].id;
                    in->struct_is_ptr = 1;
                    res = rv_struct_ptr(st[in->b].id);
                } else {
                    res = rv_any();
                }
                writes_a = 1;
                break;
            case TKT_TIROP_TSET:
                if (st[in->b].kind == RV_PACKED_ARR && st[in->b].id >= 0 &&
                    st[in->c].kind == RV_TY && st[in->c].ty == TKT_TIR_DOUBLE &&
                    (st[in->a].kind == RV_STRUCT || st[in->a].kind == RV_STRUCT_PTR) &&
                    st[in->a].id == st[in->b].id) {
                    in->ty = TKT_TIR_STRUCT;
                    in->struct_id = (int16_t)st[in->b].id;
                    in->struct_is_ptr = (st[in->a].kind == RV_STRUCT_PTR) ? 1 : 0;
                } else {
                    mark_boxed_struct(pa, st[in->a], in->line, in->op);
                }
                break;
            case TKT_TIROP_TSETN:
                if (st[in->b].kind == RV_PACKED_ARR && st[in->b].id >= 0 &&
                    (st[in->a].kind == RV_STRUCT || st[in->a].kind == RV_STRUCT_PTR) &&
                    st[in->a].id == st[in->b].id) {
                    in->ty = TKT_TIR_STRUCT;
                    in->struct_id = (int16_t)st[in->b].id;
                    in->struct_is_ptr = (st[in->a].kind == RV_STRUCT_PTR) ? 1 : 0;
                } else {
                    mark_boxed_struct(pa, st[in->a], in->line, in->op);
                }
                break;
            case TKT_TIROP_TFILL: {
                uint32_t end = (in->b > 0) ? (uint32_t)a + (uint32_t)in->b : p->maxregs - 1u;
                for (r = (uint32_t)a + 1u; r <= end && r < p->maxregs; r++)
                    mark_boxed_struct(pa, st[r], in->line, in->op);
                break;
            }
            case TKT_TIROP_USET:
            case TKT_TIROP_GSET:
            case TKT_TIROP_THROW:
                mark_boxed_struct(pa, st[in->a], in->line, in->op);
                break;
            case TKT_TIROP_TGETF: {
                res = rv_any();
                if ((st[in->b].kind == RV_STRUCT || st[in->b].kind == RV_STRUCT_PTR) &&
                    st[in->b].id >= 0 && (uint32_t)st[in->b].id < m->nstructs &&
                    p->consts[in->imm].kind == TKT_TIR_KSTRING) {
                    const tkt_TirStruct *ts = &m->structs[st[in->b].id];
                    const tkt_TirString *fs = &m->strings[p->consts[in->imm].u.str_idx];
                    int16_t fi = find_struct_field(ts, fs->data, fs->len);
                    if (fi >= 0) {
                        const tkt_TirStructField *fld = &ts->fields[fi];
                        in->struct_id = (int16_t)st[in->b].id;
                        in->field_idx = fi;
                        in->struct_is_ptr = (st[in->b].kind == RV_STRUCT_PTR) ? 1 : 0;
                        in->ty = fld->ty;
                        if (fld->ty == TKT_TIR_STRUCT && fld->nested_sid >= 0)
                            res = rv_struct_ptr(fld->nested_sid);
                        else
                            res = rv_ty(fld->ty);
                    } else {
                        mark_boxed_struct(pa, st[in->b], in->line, in->op);
                    }
                } else if (st[in->b].kind == RV_TY && st[in->b].ty == TKT_TIR_VECTOR &&
                           p->consts[in->imm].kind == TKT_TIR_KSTRING) {
                    const tkt_TirString *fs = &m->strings[p->consts[in->imm].u.str_idx];
                    if (fs->len == 1 && (fs->data[0] == 'x' || fs->data[0] == 'y' || fs->data[0] == 'z')) {
                        in->struct_id = -2;
                        in->field_idx = (fs->data[0] == 'x') ? 0 : (fs->data[0] == 'y' ? 1 : 2);
                        in->ty = TKT_TIR_DOUBLE;
                        res = rv_ty(TKT_TIR_DOUBLE);
                    }
                } else if (st[in->b].kind == RV_MODULE && st[in->b].id >= 0 &&
                    (uint32_t)st[in->b].id < m->nstrings &&
                    p->consts[in->imm].kind == TKT_TIR_KSTRING) {
                    const tkt_TirString *ms = &m->strings[st[in->b].id];
                    const tkt_TirString *fs = &m->strings[p->consts[in->imm].u.str_idx];
                    int32_t eid = find_extern(m, ms->data, ms->len, fs->data, fs->len);
                    if (eid >= 0) {
                        res = rv_extern(eid);
                        in->extern_id = eid;
                    } else if (ms->len == 4 && memcmp(ms->data, "Math", 4) == 0) {
                        uint8_t mop = match_math_name(fs->data, fs->len);
                        if (mop != TKT_MATH_NONE) {
                            res = rv_math(mop);
                            in->math_op = mop;
                        }
                    }
                } else if (p->consts[in->imm].kind == TKT_TIR_KSTRING &&
                           m->strings[p->consts[in->imm].u.str_idx].len == 6 &&
                           memcmp(m->strings[p->consts[in->imm].u.str_idx].data, "__fill", 6) == 0) {
                    in->packed_op = TKT_PACKED_NOOP;
                    res = rv_packed_method(TKT_PACKED_NOOP, -1);
                } else if (p->consts[in->imm].kind == TKT_TIR_KSTRING &&
                           m->strings[p->consts[in->imm].u.str_idx].len == 6 &&
                           memcmp(m->strings[p->consts[in->imm].u.str_idx].data, "__copy", 6) == 0) {
                    in->packed_op = TKT_PACKED_NOOP;
                    res = rv_packed_method(TKT_PACKED_COPY, -1);
                }
                writes_a = 1;
                break;
            }
            case TKT_TIROP_TSETF:
                if ((st[in->b].kind == RV_STRUCT || st[in->b].kind == RV_STRUCT_PTR) &&
                    st[in->b].id >= 0 && (uint32_t)st[in->b].id < m->nstructs &&
                    p->consts[in->imm].kind == TKT_TIR_KSTRING) {
                    const tkt_TirStruct *ts = &m->structs[st[in->b].id];
                    const tkt_TirString *fs = &m->strings[p->consts[in->imm].u.str_idx];
                    int16_t fi = find_struct_field(ts, fs->data, fs->len);
                    int ok = 0;
                    if (fi >= 0) {
                        const tkt_TirStructField *fld = &ts->fields[fi];
                        int val_ok = 0;
                        if (fld->ty == TKT_TIR_STRUCT) {
                            val_ok = (st[in->a].kind == RV_STRUCT || st[in->a].kind == RV_STRUCT_PTR) &&
                                     st[in->a].id == fld->nested_sid;
                        } else {
                            val_ok = (st[in->a].kind == RV_TY && st[in->a].ty == fld->ty) ||
                                     (!use_fast_params && st[in->a].kind == RV_ANY);
                        }
                        if (val_ok) {
                            in->struct_id = (int16_t)st[in->b].id;
                            in->field_idx = fi;
                            in->struct_is_ptr = (uint8_t)(((st[in->b].kind == RV_STRUCT_PTR) ? 1u : 0u) |
                                ((fld->ty == TKT_TIR_STRUCT && st[in->a].kind == RV_STRUCT_PTR) ? 2u : 0u));
                            in->ty = fld->ty;
                            ok = 1;
                        }
                    }
                    if (!ok) {
                        mark_boxed_struct(pa, st[in->b], in->line, in->op);
                        mark_boxed_struct(pa, st[in->a], in->line, in->op);
                    }
                } else {
                    mark_boxed_struct(pa, st[in->a], in->line, in->op);
                }
                break;
            case TKT_TIROP_SELF:
                if (st[in->b].kind == RV_PACKED_ARR && st[in->b].id >= 0 &&
                    p->consts[in->imm].kind == TKT_TIR_KSTRING) {
                    const tkt_TirString *ms = &m->strings[p->consts[in->imm].u.str_idx];
                    int boxed_elem = struct_is_boxed(pa, (int16_t)st[in->b].id);
                    uint8_t pop = TKT_PACKED_NONE;
                    if (!boxed_elem && ms->len == 6 && memcmp(ms->data, "append", 6) == 0) pop = TKT_PACKED_APPEND;
                    else if (ms->len == 5 && memcmp(ms->data, "count", 5) == 0) pop = TKT_PACKED_COUNT;
                    else if (ms->len == 9 && memcmp(ms->data, "removeAll", 9) == 0) pop = TKT_PACKED_CLEAR;
                    else if (!boxed_elem && ms->len == 10 && memcmp(ms->data, "removeLast", 10) == 0) pop = TKT_PACKED_POPLAST;
                    if (pop != TKT_PACKED_NONE) {
                        in->packed_op = pop;
                        in->struct_id = (int16_t)st[in->b].id;
                        st[a] = rv_packed_method(pop, st[in->b].id);
                        if ((uint32_t)a + 1 < p->maxregs) {
                            st[a + 1] = st[in->b];
                            record_def(pa, (uint8_t)(a + 1), st[a + 1]);
                        }
                        break;
                    }
                } else if ((st[in->b].kind == RV_STRUCT || st[in->b].kind == RV_STRUCT_PTR) &&
                           st[in->b].id >= 0 && (uint32_t)st[in->b].id < m->nstructs &&
                           p->consts[in->imm].kind == TKT_TIR_KSTRING) {
                    const tkt_TirStruct *ts = &m->structs[st[in->b].id];
                    const tkt_TirString *ms = &m->strings[p->consts[in->imm].u.str_idx];
                    int32_t mpid = find_struct_method(ts, ms->data, ms->len);
                    if (mpid >= 0) {
                        in->direct_proto = mpid;
                        in->struct_id = (int16_t)st[in->b].id;
                        in->struct_is_ptr = (st[in->b].kind == RV_STRUCT_PTR) ? 1 : 0;
                        st[a] = rv_proto(mpid);
                        if ((uint32_t)a + 1 < p->maxregs) {
                            st[a + 1] = rv_struct_ptr(st[in->b].id);
                            record_def(pa, (uint8_t)(a + 1), st[a + 1]);
                        }
                        break;
                    } else {
                        mark_boxed_struct(pa, st[in->b], in->line, in->op);
                    }
                }
                st[a] = rv_any();
                record_def(pa, a, st[a]);
                if ((uint32_t)a + 1 < p->maxregs) {
                    st[a + 1] = st[in->b];
                    record_def(pa, (uint8_t)(a + 1), st[a + 1]);
                }
                break;
            case TKT_TIROP_RFORPREP:
                /* If a loop triplet has any non-DOUBLE slot at RFORPREP/NFORPREP, keep the whole triplet boxed. */
                if (!(st[a].kind == RV_TY && st[a].ty == TKT_TIR_DOUBLE &&
                      st[a + 1].kind == RV_TY && st[a + 1].ty == TKT_TIR_DOUBLE)) {
                    pa->tainted_reg[a] = 1;
                    pa->tainted_reg[a + 1] = 1;
                }
                st[a] = rv_ty(TKT_TIR_DOUBLE);
                record_def(pa, a, st[a]);
                if ((uint32_t)a + 1 < p->maxregs) {
                    st[a + 1] = rv_ty(TKT_TIR_DOUBLE);
                    record_def(pa, (uint8_t)(a + 1), st[a + 1]);
                }
                break;
            case TKT_TIROP_NFORPREP:
                if (!(st[a].kind == RV_TY && st[a].ty == TKT_TIR_DOUBLE &&
                      st[a + 1].kind == RV_TY && st[a + 1].ty == TKT_TIR_DOUBLE &&
                      st[a + 2].kind == RV_TY && st[a + 2].ty == TKT_TIR_DOUBLE)) {
                    pa->tainted_reg[a] = 1;
                    pa->tainted_reg[a + 1] = 1;
                    pa->tainted_reg[a + 2] = 1;
                }
                st[a] = rv_ty(TKT_TIR_DOUBLE);
                record_def(pa, a, st[a]);
                if ((uint32_t)a + 1 < p->maxregs) {
                    st[a + 1] = rv_ty(TKT_TIR_DOUBLE);
                    record_def(pa, (uint8_t)(a + 1), st[a + 1]);
                }
                if ((uint32_t)a + 2 < p->maxregs) {
                    st[a + 2] = rv_ty(TKT_TIR_DOUBLE);
                    record_def(pa, (uint8_t)(a + 2), st[a + 2]);
                }
                break;
            case TKT_TIROP_AFORPREP:
            case TKT_TIROP_GFORPREP:
                for (r = a; r < (uint32_t)a + 5 && r < p->maxregs; r++) {
                    st[r] = rv_any();
                    pa->tainted_reg[r] = 1;
                    record_def(pa, (uint8_t)r, rv_any());
                }
                break;
            case TKT_TIROP_AFORLOOP:
            case TKT_TIROP_GFORLOOP:
                for (r = (uint32_t)a + 3; r < (uint32_t)a + 5 && r < p->maxregs; r++) {
                    st[r] = rv_any();
                    pa->tainted_reg[r] = 1;
                    record_def(pa, (uint8_t)r, rv_any());
                }
                break;
            case TKT_TIROP_VARARG: {
                uint32_t end = (in->b == 0) ? p->maxregs : (uint32_t)a + (uint32_t)in->b - 1u;
                for (r = a; r < end && r < p->maxregs; r++) {
                    st[r] = rv_any();
                    pa->tainted_reg[r] = 1;
                    record_def(pa, (uint8_t)r, rv_any());
                }
                break;
            }
            case TKT_TIROP_VARPACK:
                res = rv_ty(TKT_TIR_TABLE);
                pa->tainted_reg[a] = 1;
                writes_a = 1;
                break;
            case TKT_TIROP_BUILTIN:
                /* Fast-path recognition of Vector(x, y, z) (TK_BI_VECTOR_CREATE == 20)
                   when all 3 args are Double (guarded by SAFEENV on fast-ABI entry). */
                if (use_fast_params && (in->extra & 0x7FFFu) == 20u && in->b == 4 && in->c == 2 &&
                    st[a + 1].kind == RV_TY && st[a + 1].ty == TKT_TIR_DOUBLE &&
                    st[a + 2].kind == RV_TY && st[a + 2].ty == TKT_TIR_DOUBLE &&
                    st[a + 3].kind == RV_TY && st[a + 3].ty == TKT_TIR_DOUBLE) {
                    in->ty = TKT_TIR_VECTOR;
                    st[a] = rv_ty(TKT_TIR_VECTOR);
                    record_def(pa, a, st[a]);
                    break;
                }
                /* BUILTIN skips CALL on fast path and writes results into a..a+c-2. */
                if (in->c == 0) {
                    for (r = a; r < p->maxregs; r++) {
                        st[r] = rv_any();
                        pa->tainted_reg[r] = 1;
                        record_def(pa, (uint8_t)r, rv_any());
                    }
                } else {
                    for (r = a; r < (uint32_t)a + (uint32_t)in->c - 1u && r < p->maxregs; r++) {
                        st[r] = rv_any();
                        record_def(pa, (uint8_t)r, rv_any());
                    }
                }
                break;
            case TKT_TIROP_CALL: {
                RegVal callee = st[a];
                int32_t lidx = (in->extra == TKT_TIR_NONE) ? -1 : (int32_t)in->extra;
                int resolved = 0;

                if (in->b > 0 && lidx < 0) {
                    uint8_t nargs = (uint8_t)(in->b - 1u);
                    uint8_t nres = (in->c > 0) ? (uint8_t)(in->c - 1u) : 0u;

                    if (callee.kind == RV_PROTO && callee.id >= 0 && (uint32_t)callee.id < m->nprotos) {
                        const tkt_TirProto *tp = &m->protos[callee.id];
                        int self_tentative = (use_fast_params && (uint32_t)callee.id == p->id &&
                                              !(tp->flags & TKT_TIR_PF_VARARG) && !tp->has_try &&
                                              tp->nparams <= 8 && tp->nrets <= 1 &&
                                              (tp->nrets == 0 || is_scalar_ty(tp->ret_ty)));
                        int c_ok = (in->c > 0) ? (nres <= 1) : (tp->nrets <= 1 && !use_fast_params);
                        if ((tp->has_fast_abi || self_tentative) && nargs == tp->nparams && c_ok) {
                            int args_ok = 1;
                            uint8_t arg_ptr_mask = 0;
                            uint8_t k;
                            for (k = 0; k < nargs; k++) {
                                RegVal av = st[a + 1 + k];
                                if (is_scalar_ty(tp->param_ty[k])) {
                                    if (use_fast_params) {
                                        if (!(av.kind == RV_TY && av.ty == tp->param_ty[k])) { args_ok = 0; break; }
                                    } else {
                                        /* Boxed caller emits runtime tag guard for RV_ANY scalar args. */
                                        if (av.kind == RV_TY && av.ty != tp->param_ty[k]) { args_ok = 0; break; }
                                        if (av.kind != RV_TY && av.kind != RV_ANY) { args_ok = 0; break; }
                                    }
                                } else if (tp->param_ty[k] == TKT_TIR_PACKED_ARRAY) {
                                    if (!(av.kind == RV_PACKED_ARR && av.id == tp->param_struct[k])) { args_ok = 0; break; }
                                } else if (tp->param_ty[k] == TKT_TIR_STRUCT) {
                                    if (!((av.kind == RV_STRUCT || av.kind == RV_STRUCT_PTR) && av.id == tp->param_struct[k])) { args_ok = 0; break; }
                                    if (av.kind == RV_STRUCT_PTR)
                                        arg_ptr_mask |= (uint8_t)(1u << k);
                                } else {
                                    args_ok = 0; break;
                                }
                            }
                            if (args_ok) {
                                in->direct_proto = callee.id;
                                in->ty = tp->ret_ty;
                                in->struct_id = tp->ret_struct;
                                in->struct_is_ptr = arg_ptr_mask;
                                resolved = 1;
                                if (in->c == 0) {
                                    pa->tainted_reg[a] = 1;
                                    st[a] = rv_any();
                                    record_def(pa, a, rv_any());
                                } else if (nres == 1) {
                                    if (tp->nrets == 1 && tp->ret_ty == TKT_TIR_STRUCT && tp->ret_struct >= 0)
                                        st[a] = rv_struct(tp->ret_struct);
                                    else
                                        st[a] = rv_ty(tp->nrets == 1 ? tp->ret_ty : TKT_TIR_NIL);
                                    record_def(pa, a, st[a]);
                                }
                            }
                        }
                    } else if (in->c > 0 && callee.kind == RV_PACKED_METHOD && callee.ty == TKT_PACKED_NOOP &&
                               nargs >= 1 && nres == 0 &&
                               (st[a + 1].kind == RV_STRUCT || st[a + 1].kind == RV_STRUCT_PTR)) {
                        /* Compiler-generated __fill(self, false) on stack struct: already initialized by tka_init_sN(). */
                        in->packed_op = TKT_PACKED_NOOP;
                        in->struct_id = (int16_t)st[a + 1].id;
                        resolved = 1;
                    } else if (in->c > 0 && callee.kind == RV_PACKED_METHOD && callee.ty == TKT_PACKED_COPY &&
                               nargs == 1 && nres <= 1 &&
                               (st[a + 1].kind == RV_STRUCT || st[a + 1].kind == RV_STRUCT_PTR) &&
                               !struct_is_boxed(pa, (int16_t)st[a + 1].id)) {
                        /* Compiler-generated T.__copy(src) on stack struct: direct C struct value copy. */
                        int16_t sid = (int16_t)st[a + 1].id;
                        in->packed_op = TKT_PACKED_COPY;
                        in->struct_id = sid;
                        in->struct_is_ptr = (st[a + 1].kind == RV_STRUCT_PTR) ? 1 : 0;
                        in->ty = TKT_TIR_STRUCT;
                        resolved = 1;
                        if (nres == 1) {
                            st[a] = rv_struct(sid);
                            record_def(pa, a, st[a]);
                        }
                    } else if (in->c > 0 && callee.kind == RV_PACKED_METHOD && callee.id >= 0) {
                        uint8_t pop = callee.ty;
                        int16_t sid = (int16_t)callee.id;
                        if (pop == TKT_PACKED_APPEND && nargs == 2 && nres == 0 &&
                            (st[a + 2].kind == RV_STRUCT || st[a + 2].kind == RV_STRUCT_PTR) &&
                            st[a + 2].id == sid) {
                            in->packed_op = TKT_PACKED_APPEND;
                            in->struct_id = sid;
                            in->struct_is_ptr = (st[a + 2].kind == RV_STRUCT_PTR) ? 1 : 0;
                            resolved = 1;
                        } else if (pop == TKT_PACKED_COUNT && nargs == 1 && nres <= 1) {
                            in->packed_op = TKT_PACKED_COUNT;
                            in->struct_id = sid;
                            in->ty = TKT_TIR_DOUBLE;
                            resolved = 1;
                            if (nres == 1) {
                                st[a] = rv_ty(TKT_TIR_DOUBLE);
                                record_def(pa, a, st[a]);
                            }
                        } else if (pop == TKT_PACKED_CLEAR && nargs == 1 && nres == 0) {
                            in->packed_op = TKT_PACKED_CLEAR;
                            in->struct_id = sid;
                            resolved = 1;
                        } else if (pop == TKT_PACKED_POPLAST && nargs == 1 && nres <= 1) {
                            in->packed_op = TKT_PACKED_POPLAST;
                            in->struct_id = sid;
                            in->ty = TKT_TIR_STRUCT;
                            resolved = 1;
                            if (nres == 1) {
                                st[a] = rv_struct(sid);
                                record_def(pa, a, st[a]);
                            }
                        }
                    } else if (callee.kind == RV_EXTERN && callee.id >= 0 && (uint32_t)callee.id < m->nexterns) {
                        const tkt_TirExtern *ef = &m->externs[callee.id];
                        if (extern_is_direct_eligible(ef, nargs, in->c, use_fast_params)) {
                            int args_ok = 1;
                            uint8_t k;
                            for (k = 0; k < nargs; k++) {
                                RegVal av = st[a + 1 + k];
                                if (!((av.kind == RV_TY || av.kind == RV_KSTR) && av.ty == ef->param_types[k])) {
                                    args_ok = 0;
                                    break;
                                }
                            }
                            if (args_ok) {
                                in->extern_id = callee.id;
                                in->ty = ef->ret_type;
                                resolved = 1;
                                if (in->c == 0) {
                                    pa->tainted_reg[a] = 1;
                                    st[a] = rv_any();
                                    record_def(pa, a, rv_any());
                                } else if (nres == 1) {
                                    st[a] = rv_ty(ef->nrets == 1 ? ef->ret_type : TKT_TIR_NIL);
                                    record_def(pa, a, st[a]);
                                }
                            }
                        }
                    } else if (callee.kind == RV_REQUIRE && nargs == 1 && nres == 1 &&
                               st[a + 1].kind == RV_KSTR && st[a + 1].id >= 0) {
                        /* `import Mod` compiles to `require("Mod")`: keep dynamic CALL
                           so the module initializes normally, but tag result as RV_MODULE. */
                        st[a] = rv_module(st[a + 1].id);
                        record_def(pa, a, st[a]);
                        resolved = 1;
                    } else if (callee.kind == RV_MATH && callee.id > 0 && nres <= 1) {
                        uint8_t mop = (uint8_t)callee.id;
                        if (nargs == math_op_arity(mop)) {
                            int args_ok = 1;
                            uint8_t k;
                            for (k = 0; k < nargs; k++) {
                                RegVal av = st[a + 1 + k];
                                if (!(av.kind == RV_TY && av.ty == TKT_TIR_DOUBLE)) {
                                    args_ok = 0;
                                    break;
                                }
                            }
                            if (args_ok) {
                                in->math_op = mop;
                                in->ty = TKT_TIR_DOUBLE;
                                resolved = 1;
                                if (nres == 1) {
                                    st[a] = rv_ty(TKT_TIR_DOUBLE);
                                    record_def(pa, a, st[a]);
                                }
                            }
                        }
                    }
                }

                if (!resolved) {
                    /* Dynamic call uses st[a] as a runtime value: taint a if it was a static callee reg. */
                    if (callee.kind == RV_PROTO || callee.kind == RV_EXTERN || callee.kind == RV_MATH)
                        pa->tainted_reg[a] = 1;
                    {
                        uint32_t aend = (in->b == 0) ? p->maxregs : (uint32_t)a + (uint32_t)in->b;
                        for (r = (uint32_t)a + 1u; r < aend && r < p->maxregs; r++)
                            mark_boxed_struct(pa, st[r], in->line, in->op);
                    }
                    if (in->c == 0) {
                        for (r = a; r < p->maxregs; r++) {
                            st[r] = rv_any();
                            pa->tainted_reg[r] = 1;
                            record_def(pa, (uint8_t)r, rv_any());
                        }
                    } else {
                        uint32_t end = (uint32_t)a + (uint32_t)in->c - 1u;
                        for (r = a; r < end && r < p->maxregs; r++) {
                            st[r] = rv_any();
                            record_def(pa, (uint8_t)r, rv_any());
                        }
                    }
                }
                break;
            }
            case TKT_TIROP_RET:
                if (in->b == 2 && (st[in->a].kind == RV_STRUCT || st[in->a].kind == RV_STRUCT_PTR) && st[in->a].id >= 0) {
                    in->ty = TKT_TIR_STRUCT;
                    in->struct_id = (int16_t)st[in->a].id;
                    in->struct_is_ptr = (st[in->a].kind == RV_STRUCT_PTR) ? 1u : 0u;
                }
                if (!use_fast_params && in->b != 1) {
                    uint32_t rend = (in->b == 0) ? p->maxregs : (uint32_t)in->a + (uint32_t)in->b - 1u;
                    for (r = in->a; r < rend && r < p->maxregs; r++)
                        mark_boxed_struct(pa, st[r], in->line, in->op);
                }
                break;
            default:
                break;
            }

            if (writes_a) {
                if (pa->upref_reg[a])
                    st[a] = rv_any();
                else
                    st[a] = res;
                record_def(pa, a, st[a]);
            }
        }

        /* Propagate state to CFG successors (including JTABLE multi-way targets and TRY handler). */
        succs[0] = blk->succ0;
        succs[1] = blk->succ1;
        /* When BUILTIN Vector(x,y,z) is specialized under SAFEENV, the fallback CALL block succ0 is dead in fast-ABI. */
        if (use_fast_params && blk->ninsts > 0) {
            const tkt_TirInst *last = &p->insts[blk->first_inst + blk->ninsts - 1];
            if (last->op == TKT_TIROP_BUILTIN && last->ty == TKT_TIR_VECTOR)
                succs[0] = -1;
        }
        for (si = 0; si < 2; si++) {
            int32_t sb = succs[si];
            int changed = 0;
            if (sb < 0 || (uint32_t)sb >= nbb)
                continue;
            if (!visited[sb]) {
                memcpy(in_st[sb], st, sizeof st);
                visited[sb] = 1;
                changed = 1;
            } else {
                for (r = 0; r < p->maxregs; r++) {
                    RegVal joined = rv_join(in_st[sb][r], st[r]);
                    if (!rv_eq(joined, in_st[sb][r])) {
                        in_st[sb][r] = joined;
                        changed = 1;
                    }
                }
            }
            if (changed && !in_work[sb]) {
                in_work[sb] = 1;
                work[wtail] = (uint32_t)sb;
                wtail = (wtail + 1) % (nbb + 1);
            }
        }
        if (blk->ninsts > 0) {
            const tkt_TirInst *last = &p->insts[blk->first_inst + blk->ninsts - 1];
            if (last->op == TKT_TIROP_JTABLE) {
                const tkt_TirConst *kc = &p->consts[last->imm];
                uint32_t je;
                for (je = 0; je < kc->u.jumps.nentries; je++) {
                    uint32_t sb = kc->u.jumps.entries[je].target_bb;
                    int changed = 0;
                    if (sb >= nbb)
                        continue;
                    if (!visited[sb]) {
                        memcpy(in_st[sb], st, sizeof st);
                        visited[sb] = 1;
                        changed = 1;
                    } else {
                        for (r = 0; r < p->maxregs; r++) {
                            RegVal joined = rv_join(in_st[sb][r], st[r]);
                            if (!rv_eq(joined, in_st[sb][r])) {
                                in_st[sb][r] = joined;
                                changed = 1;
                            }
                        }
                    }
                    if (changed && !in_work[sb]) {
                        in_work[sb] = 1;
                        work[wtail] = sb;
                        wtail = (wtail + 1) % (nbb + 1);
                    }
                }
            }
        }
        if (blk->handler_bb >= 0 && (uint32_t)blk->handler_bb < nbb) {
            uint32_t hb = (uint32_t)blk->handler_bb;
            int changed = 0;
            RegVal hst[256];
            memcpy(hst, st, sizeof st);
            hst[blk->try_reg] = rv_any();
            record_def(pa, blk->try_reg, rv_any());
            if (!visited[hb]) {
                memcpy(in_st[hb], hst, sizeof hst);
                visited[hb] = 1;
                changed = 1;
            } else {
                for (r = 0; r < p->maxregs; r++) {
                    RegVal joined = rv_join(in_st[hb][r], hst[r]);
                    if (!rv_eq(joined, in_st[hb][r])) {
                        in_st[hb][r] = joined;
                        changed = 1;
                    }
                }
            }
            if (changed && !in_work[hb]) {
                in_work[hb] = 1;
                work[wtail] = hb;
                wtail = (wtail + 1) % (nbb + 1);
            }
        }
    }

    /* Conservatively taint any register written inside unreachable (dead) blocks
       so emitted C code for dead blocks never references mismatched unboxed types.
       Skip dead CALL fallback blocks immediately following a specialized BUILTIN Vector(x,y,z). */
    for (bi = 0; bi < nbb; bi++) {
        const tkt_TirBlock *blk = &p->blocks[bi];
        if (visited[bi])
            continue;
        if (use_fast_params && blk->ninsts == 1 && p->insts[blk->first_inst].op == TKT_TIROP_CALL &&
            bi > 0 && p->blocks[bi - 1].ninsts > 0) {
            const tkt_TirInst *prev = &p->insts[p->blocks[bi - 1].first_inst + p->blocks[bi - 1].ninsts - 1];
            if (prev->op == TKT_TIROP_BUILTIN && prev->ty == TKT_TIR_VECTOR && prev->a == p->insts[blk->first_inst].a)
                continue;
        }
        for (ii = 0; ii < blk->ninsts; ii++) {
            const tkt_TirInst *in = &p->insts[blk->first_inst + ii];
            if (in->a < p->maxregs)
                pa->tainted_reg[in->a] = 1;
        }
    }

    /* Finalize per-register unboxing table.
       Disable scalar register unboxing inside has_try functions so C99 setjmp/longjmp
       can never leave non-volatile locals indeterminate on catch entry. */
    p->boxed_struct_sids = pa->boxed_struct_sids;
    memcpy(p->boxed_struct_line, pa->boxed_struct_line, sizeof p->boxed_struct_line);
    memcpy(p->boxed_struct_op, pa->boxed_struct_op, sizeof p->boxed_struct_op);
    for (r = 0; r < p->maxregs; r++) {
        p->reg_ptr_struct[r] = (!p->has_try && pa->ptr_defs[r] >= 0) ? pa->ptr_defs[r] : -1;
        p->reg_val_struct[r] = (!p->has_try && !pa->upref_reg[r] && pa->val_defs[r] >= 0) ? pa->val_defs[r] : -1;
        p->reg_pa_struct[r]  = (!p->has_try && !pa->upref_reg[r] && pa->pa_defs[r] >= 0) ? pa->pa_defs[r] : -1;
        p->reg_val_mask[r]   = (!p->has_try && !pa->upref_reg[r]) ? pa->val_mask[r] : 0ULL;
        p->reg_ptr_mask[r]   = (!p->has_try) ? pa->ptr_mask[r] : 0ULL;
        p->reg_scalar_mask[r] = (!p->has_try && !pa->upref_reg[r] && !pa->tainted_reg[r]) ? pa->scalar_mask[r] : 0;
        p->reg_struct[r] = -1;
        if (!p->has_try && !pa->upref_reg[r] && !pa->tainted_reg[r] &&
            pa->all_defs[r].kind == RV_TY && is_scalar_ty(pa->all_defs[r].ty)) {
            p->reg_ty[r] = pa->all_defs[r].ty;
            p->reg_is_unboxed[r] = 1;
        } else if (!p->has_try && !pa->upref_reg[r] && !pa->tainted_reg[r] &&
                   pa->all_defs[r].kind == RV_STRUCT && pa->all_defs[r].id >= 0) {
            p->reg_ty[r] = TKT_TIR_STRUCT;
            p->reg_struct[r] = (int16_t)pa->all_defs[r].id;
            p->reg_is_unboxed[r] = 1;
        } else if (!p->has_try && !pa->upref_reg[r] && !pa->tainted_reg[r] &&
                   pa->all_defs[r].kind == RV_PACKED_ARR && pa->all_defs[r].id >= 0) {
            p->reg_ty[r] = TKT_TIR_PACKED_ARRAY;
            p->reg_struct[r] = (int16_t)pa->all_defs[r].id;
            p->reg_is_unboxed[r] = 1;
        } else {
            p->reg_ty[r] = (pa->all_defs[r].kind == RV_TY) ? pa->all_defs[r].ty : TKT_TIR_ANY;
            p->reg_is_unboxed[r] = 0;
        }
    }

    /* Also infer single-scalar return type if checker didn't specify one. */
    if (p->ret_ty == TKT_TIR_ANY && p->nrets == 0) {
        RegVal rj = rv_top();
        int nret_kind = -1; /* -1 unseen, 0 void, 1 single, 2 multi */
        for (bi = 0; bi < nbb; bi++) {
            const tkt_TirBlock *blk = &p->blocks[bi];
            if (!visited[bi])
                continue;
            for (ii = 0; ii < blk->ninsts; ii++) {
                const tkt_TirInst *in = &p->insts[blk->first_inst + ii];
                if (in->op != TKT_TIROP_RET)
                    continue;
                if (in->b == 1) {
                    if (nret_kind == -1) nret_kind = 0;
                    else if (nret_kind != 0) nret_kind = 2;
                } else if (in->b == 2) {
                    if (nret_kind == -1) nret_kind = 1;
                    else if (nret_kind != 1) nret_kind = 2;
                    rj = rv_join(rj, pa->all_defs[in->a]);
                } else {
                    nret_kind = 2;
                }
            }
        }
        if (nret_kind == 0) {
            p->nrets = 0;
            p->ret_ty = TKT_TIR_NIL;
        } else if (nret_kind == 1 && rj.kind == RV_TY && is_scalar_ty(rj.ty)) {
            p->nrets = 1;
            p->ret_ty = rj.ty;
        } else if (nret_kind == 1 && (rj.kind == RV_STRUCT || rj.kind == RV_STRUCT_PTR) && rj.id >= 0) {
            p->nrets = 1;
            p->ret_ty = TKT_TIR_STRUCT;
            p->ret_struct = (int16_t)rj.id;
        } else if (nret_kind == 2) {
            p->nrets = 2;
        }
    }

    free(in_st);
    free(visited);
    free(in_work);
    free(work);
}

static int fast_reg_has_scalar(const tkt_TirProto *p, uint8_t r, uint8_t ty)
{
    uint8_t bit = scalar_bit(ty);
    return bit != 0 && (p->reg_scalar_mask[r] & bit) != 0;
}

static int reg_has_val_sid(const tkt_TirProto *p, uint8_t r, int16_t sid)
{
    return sid >= 0 && sid < 64 && (p->reg_val_mask[r] & (1ULL << (unsigned)sid)) != 0;
}

static int reg_has_ptr_sid(const tkt_TirProto *p, uint8_t r, int16_t sid)
{
    return sid >= 0 && sid < 64 && (p->reg_ptr_mask[r] & (1ULL << (unsigned)sid)) != 0;
}

static int fast_reg_has_ty(const tkt_TirProto *p, uint8_t r, uint8_t ty, int16_t sid)
{
    if (is_scalar_ty(ty))
        return fast_reg_has_scalar(p, r, ty);
    if (ty == TKT_TIR_STRUCT)
        return reg_has_val_sid(p, r, sid) || reg_has_ptr_sid(p, r, sid);
    if (ty == TKT_TIR_PACKED_ARRAY)
        return (sid >= 0 && p->reg_pa_struct[r] == sid);
    return 0;
}

static int compute_fast_abi(tkt_TirModule *m, tkt_TirProto *p, const ProtoAnalysis *pa)
{
    uint32_t i;
    int needs_L = 0;
    int has_any_scalar = 0;
    int uses_self_or_rec = 0;

    if (p->id == m->main_proto || (p->flags & TKT_TIR_PF_VARARG) ||
        p->has_try || p->nparams > 8 || p->nrets > 1)
        return 0;
    /* Allow may_yield ONLY if every yielding inst is a dead BUILTIN Vector fallback CALL. */
    if (p->may_yield) {
        for (i = 0; i < p->ninsts; i++) {
            if ((p->insts[i].flags & TKT_TIR_F_MAY_YIELD) != 0) {
                if (!(p->insts[i].op == TKT_TIROP_CALL && i > 0 &&
                      p->insts[i - 1].op == TKT_TIROP_BUILTIN &&
                      p->insts[i - 1].ty == TKT_TIR_VECTOR &&
                      p->insts[i - 1].a == p->insts[i].a))
                    return 0;
            }
        }
    }

    /* All parameters must be scalar, value struct, or packed array (not captured by UPREF). */
    for (i = 0; i < p->nparams; i++) {
        if (!is_fast_param_ty(p->param_ty[i]) || pa->upref_reg[i])
            return 0;
        if ((p->param_ty[i] == TKT_TIR_STRUCT || p->param_ty[i] == TKT_TIR_PACKED_ARRAY) &&
            p->param_struct[i] < 0)
            return 0;
        has_any_scalar = 1;
    }
    if (p->nrets == 1) {
        if (!is_fast_ret_ty(p->ret_ty))
            return 0;
        if (p->ret_ty == TKT_TIR_STRUCT && p->ret_struct < 0)
            return 0;
        has_any_scalar = 1;
    }
    if (!has_any_scalar)
        return 0;

    /* Check instructions: allow any non-upvalue-needing body; detect whether L is needed. */
    for (i = 0; i < p->ninsts; i++) {
        const tkt_TirInst *in = &p->insts[i];
        switch (in->op) {
        case TKT_TIROP_MOV:
            if (is_scalar_ty(in->ty) && fast_reg_has_scalar(p, in->a, in->ty) && fast_reg_has_scalar(p, in->b, in->ty))
                break;
            if (in->ty == TKT_TIR_PACKED_ARRAY && in->struct_id >= 0 &&
                p->reg_pa_struct[in->a] == in->struct_id && p->reg_pa_struct[in->b] == in->struct_id)
                break;
            if (in->ty == TKT_TIR_STRUCT && in->struct_id >= 0) {
                if (in->struct_is_ptr && reg_has_ptr_sid(p, in->a, in->struct_id) && reg_has_ptr_sid(p, in->b, in->struct_id))
                    break;
                if (!in->struct_is_ptr && reg_has_val_sid(p, in->a, in->struct_id) && reg_has_val_sid(p, in->b, in->struct_id))
                    break;
            }
            return 0;
        case TKT_TIROP_TOBJ:
            if (in->ty != TKT_TIR_STRUCT || !reg_has_val_sid(p, in->a, in->struct_id))
                return 0;
            break;
        case TKT_TIROP_TGET:
            if (in->ty != TKT_TIR_STRUCT || in->struct_id < 0 ||
                p->reg_pa_struct[in->b] != in->struct_id ||
                !fast_reg_has_scalar(p, in->c, TKT_TIR_DOUBLE) ||
                !reg_has_ptr_sid(p, in->a, in->struct_id))
                return 0;
            needs_L = 1; /* bounds check error uses L */
            break;
        case TKT_TIROP_TGETN:
            if (in->ty != TKT_TIR_STRUCT || in->struct_id < 0 ||
                p->reg_pa_struct[in->b] != in->struct_id ||
                !reg_has_ptr_sid(p, in->a, in->struct_id))
                return 0;
            needs_L = 1;
            break;
        case TKT_TIROP_TSET:
            if (in->ty != TKT_TIR_STRUCT || in->struct_id < 0 ||
                p->reg_pa_struct[in->b] != in->struct_id ||
                !fast_reg_has_scalar(p, in->c, TKT_TIR_DOUBLE))
                return 0;
            if (in->struct_is_ptr ? !reg_has_ptr_sid(p, in->a, in->struct_id) : !reg_has_val_sid(p, in->a, in->struct_id))
                return 0;
            needs_L = 1;
            break;
        case TKT_TIROP_TSETN:
            if (in->ty != TKT_TIR_STRUCT || in->struct_id < 0 ||
                p->reg_pa_struct[in->b] != in->struct_id)
                return 0;
            if (in->struct_is_ptr ? !reg_has_ptr_sid(p, in->a, in->struct_id) : !reg_has_val_sid(p, in->a, in->struct_id))
                return 0;
            needs_L = 1;
            break;
        case TKT_TIROP_TSETF: {
            int16_t fsid;
            if (in->struct_id < 0 || in->field_idx < 0)
                return 0;
            if ((in->struct_is_ptr & 1u) ? !reg_has_ptr_sid(p, in->b, in->struct_id) : !reg_has_val_sid(p, in->b, in->struct_id))
                return 0;
            fsid = m->structs[in->struct_id].fields[in->field_idx].nested_sid;
            if (in->ty == TKT_TIR_STRUCT) {
                if ((in->struct_is_ptr & 2u) ? !reg_has_ptr_sid(p, in->a, fsid) : !reg_has_val_sid(p, in->a, fsid))
                    return 0;
            } else if (!fast_reg_has_ty(p, in->a, in->ty, fsid)) {
                return 0;
            }
            break;
        }
        case TKT_TIROP_LEN:
            if (in->packed_op != TKT_PACKED_COUNT || p->reg_pa_struct[in->b] < 0 ||
                !fast_reg_has_scalar(p, in->a, TKT_TIR_DOUBLE))
                return 0;
            break;
        case TKT_TIROP_SELF:
            if (in->packed_op != TKT_PACKED_NONE) {
                if (p->reg_pa_struct[in->b] < 0)
                    return 0;
                break;
            }
            if (in->direct_proto >= 0 && in->struct_id >= 0)
                break;
            return 0;
        case TKT_TIROP_NOP:
        case TKT_TIROP_JMP:
            break;
        case TKT_TIROP_LOOP:
            if ((in->flags & TKT_TIR_F_MAY_YIELD) != 0)
                needs_L = 1;
            break;
        case TKT_TIROP_KBOOL:
            if (!fast_reg_has_scalar(p, in->a, TKT_TIR_BOOL))
                return 0;
            break;
        case TKT_TIROP_KNUM:
            if (!fast_reg_has_scalar(p, in->a, TKT_TIR_DOUBLE))
                return 0;
            break;
        case TKT_TIROP_JT:
        case TKT_TIROP_JF:
        case TKT_TIROP_JNIL:
        case TKT_TIROP_JNNIL:
            if (!is_scalar_ty(in->ty) || !fast_reg_has_scalar(p, in->a, in->ty))
                return 0;
            break;
        case TKT_TIROP_ISTYPE:
        case TKT_TIROP_NOT:
            if (!fast_reg_has_scalar(p, in->a, TKT_TIR_BOOL) || !p->reg_is_unboxed[in->b])
                return 0;
            break;
        case TKT_TIROP_RFORLOOP:
        case TKT_TIROP_RFORLOOPX:
            if (!fast_reg_has_scalar(p, in->a, TKT_TIR_DOUBLE) ||
                !fast_reg_has_scalar(p, (uint8_t)(in->a + 1), TKT_TIR_DOUBLE))
                return 0;
            if ((in->flags & TKT_TIR_F_MAY_YIELD) != 0)
                needs_L = 1;
            break;
        case TKT_TIROP_NFORLOOP:
            if (!fast_reg_has_scalar(p, in->a, TKT_TIR_DOUBLE) ||
                !fast_reg_has_scalar(p, (uint8_t)(in->a + 1), TKT_TIR_DOUBLE) ||
                !fast_reg_has_scalar(p, (uint8_t)(in->a + 2), TKT_TIR_DOUBLE))
                return 0;
            if ((in->flags & TKT_TIR_F_MAY_YIELD) != 0)
                needs_L = 1;
            break;
        case TKT_TIROP_KCONST: {
            uint8_t kt = const_to_tir_ty(&p->consts[in->imm]);
            if (!is_scalar_ty(kt) || !fast_reg_has_scalar(p, in->a, kt))
                return 0; /* fast-ABI body stays strictly scalar unboxed */
            break;
        }
        case TKT_TIROP_RFORPREP:
            if (!fast_reg_has_scalar(p, in->a, TKT_TIR_DOUBLE) ||
                !fast_reg_has_scalar(p, (uint8_t)(in->a + 1), TKT_TIR_DOUBLE))
                return 0;
            break;
        case TKT_TIROP_NFORPREP:
            if (!fast_reg_has_scalar(p, in->a, TKT_TIR_DOUBLE) ||
                !fast_reg_has_scalar(p, (uint8_t)(in->a + 1), TKT_TIR_DOUBLE) ||
                !fast_reg_has_scalar(p, (uint8_t)(in->a + 2), TKT_TIR_DOUBLE))
                return 0;
            break;
        case TKT_TIROP_ADD: case TKT_TIROP_SUB: case TKT_TIROP_MUL:
        case TKT_TIROP_DIV: case TKT_TIROP_MOD: case TKT_TIROP_POW:
        case TKT_TIROP_IDIV:
            if (!is_scalar_ty(in->ty) || !fast_reg_has_scalar(p, in->a, in->ty))
                return 0;
            if (in->ty == TKT_TIR_VECTOR && (in->op == TKT_TIROP_MUL || in->op == TKT_TIROP_DIV)) {
                if (!(fast_reg_has_scalar(p, in->b, TKT_TIR_VECTOR) || fast_reg_has_scalar(p, in->b, TKT_TIR_DOUBLE)) ||
                    !(fast_reg_has_scalar(p, in->c, TKT_TIR_VECTOR) || fast_reg_has_scalar(p, in->c, TKT_TIR_DOUBLE)))
                    return 0;
            } else if (!fast_reg_has_scalar(p, in->b, in->ty) || !fast_reg_has_scalar(p, in->c, in->ty)) {
                return 0;
            }
            if (in->ty == TKT_TIR_INT &&
                (in->op == TKT_TIROP_DIV || in->op == TKT_TIROP_IDIV || in->op == TKT_TIROP_MOD))
                needs_L = 1;
            break;
        case TKT_TIROP_ADDK: case TKT_TIROP_SUBK: case TKT_TIROP_MULK:
        case TKT_TIROP_DIVK: case TKT_TIROP_MODK: case TKT_TIROP_POWK:
        case TKT_TIROP_IDIVK:
        case TKT_TIROP_RSUBK: case TKT_TIROP_RDIVK:
        case TKT_TIROP_NEG:
            if (!is_scalar_ty(in->ty) || !fast_reg_has_scalar(p, in->a, in->ty) ||
                !fast_reg_has_scalar(p, in->b, in->ty))
                return 0; /* keep fast-ABI purely unboxed */
            if (in->ty == TKT_TIR_INT &&
                (in->op == TKT_TIROP_DIVK || in->op == TKT_TIROP_IDIVK || in->op == TKT_TIROP_MODK ||
                 in->op == TKT_TIROP_RDIVK))
                needs_L = 1; /* integer division by zero / INT64_MIN/-1 throws */
            break;
        case TKT_TIROP_JEQ: case TKT_TIROP_JNE:
        case TKT_TIROP_JLT: case TKT_TIROP_JLE:
        case TKT_TIROP_JNLT: case TKT_TIROP_JNLE:
            if (!is_scalar_ty(in->ty) ||
                !fast_reg_has_scalar(p, in->a, in->ty) ||
                !fast_reg_has_scalar(p, in->b, in->ty))
                return 0;
            if (in->ty == TKT_TIR_VECTOR && in->op != TKT_TIROP_JEQ && in->op != TKT_TIROP_JNE)
                return 0;
            break;
        case TKT_TIROP_JEQK: case TKT_TIROP_JNEK: {
            uint8_t kt = const_to_tir_ty(&p->consts[in->extra]);
            if (!is_scalar_ty(kt) || !fast_reg_has_scalar(p, in->a, kt))
                return 0;
            break;
        }
        case TKT_TIROP_RET:
            if (in->b == 0 || in->b > 2)
                return 0;
            if (p->nrets == 1) {
                if (in->b != 2) return 0;
                if (p->ret_ty == TKT_TIR_STRUCT) {
                    if (in->struct_is_ptr ? !reg_has_ptr_sid(p, in->a, p->ret_struct) : !reg_has_val_sid(p, in->a, p->ret_struct))
                        return 0;
                } else if (!fast_reg_has_ty(p, in->a, p->ret_ty, p->ret_struct)) {
                    return 0;
                }
            }
            if (p->nrets == 0 && in->b != 1)
                return 0;
            break;
        case TKT_TIROP_UGET:
            /* Allowed in fast-ABI ONLY if upvalue is an immutable RV_PROTO, RV_MODULE, or
               class table consumed solely by TOBJ :Struct / TGETF __fill. */
            if (in->b >= p->nupvals || p->upvals[in->b].kind != TKT_TIR_UPVAL)
                return 0;
            if ((pa->uv_in[in->b].kind == RV_PROTO || pa->uv_in[in->b].kind == RV_MODULE) && !pa->tainted_reg[in->a])
                break;
            if (pa->uv_in[in->b].kind == RV_TY && pa->uv_in[in->b].ty == TKT_TIR_TABLE &&
                i + 1 < p->ninsts &&
                ((p->insts[i + 1].op == TKT_TIROP_TOBJ && p->insts[i + 1].ty == TKT_TIR_STRUCT && p->insts[i + 1].b == in->a) ||
                 (p->insts[i + 1].op == TKT_TIROP_TGETF && p->insts[i + 1].packed_op == TKT_PACKED_NOOP && p->insts[i + 1].b == in->a)))
                break;
            return 0;
        case TKT_TIROP_TGETF:
            if (in->packed_op == TKT_PACKED_NOOP)
                break;
            if (in->struct_id == -2 && in->field_idx >= 0 && in->field_idx <= 2) {
                if (!fast_reg_has_scalar(p, in->b, TKT_TIR_VECTOR) ||
                    !fast_reg_has_scalar(p, in->a, TKT_TIR_DOUBLE))
                    return 0;
                break;
            }
            if (in->struct_id >= 0 && in->field_idx >= 0) {
                int16_t fsid;
                if (in->struct_is_ptr ? !reg_has_ptr_sid(p, in->b, in->struct_id) : !reg_has_val_sid(p, in->b, in->struct_id))
                    return 0;
                fsid = m->structs[in->struct_id].fields[in->field_idx].nested_sid;
                if (!fast_reg_has_ty(p, in->a, in->ty, fsid))
                    return 0;
                break;
            }
            /* Allowed in fast-ABI ONLY if TGETF loads a static Math or direct host C callee. */
            if (pa->tainted_reg[in->a] || (in->extern_id < 0 && in->math_op == TKT_MATH_NONE))
                return 0;
            break;
        case TKT_TIROP_GPATH:
            /* Allowed in fast-ABI ONLY if GPATH feeds a resolved Math/extern call! */
            if (pa->tainted_reg[in->a])
                return 0;
            break;
        case TKT_TIROP_GGET:
            /* Allowed in fast-ABI ONLY if it loads a direct host C callee or "Vector" for BUILTIN Vector(x,y,z). */
            if (!pa->tainted_reg[in->a] && in->extern_id >= 0)
                break;
            if (p->consts[in->imm].kind != TKT_TIR_KSTRING)
                return 0;
            {
                const tkt_TirString *gs = &m->strings[p->consts[in->imm].u.str_idx];
                if (gs->len != 6 || memcmp(gs->data, "Vector", 6) != 0)
                    return 0;
            }
            break;
        case TKT_TIROP_BUILTIN:
            if (in->ty != TKT_TIR_VECTOR || !fast_reg_has_scalar(p, in->a, TKT_TIR_VECTOR) ||
                !fast_reg_has_scalar(p, (uint8_t)(in->a + 1), TKT_TIR_DOUBLE) ||
                !fast_reg_has_scalar(p, (uint8_t)(in->a + 2), TKT_TIR_DOUBLE) ||
                !fast_reg_has_scalar(p, (uint8_t)(in->a + 3), TKT_TIR_DOUBLE))
                return 0;
            break;
        case TKT_TIROP_CALL:
            /* Skip dead CALL fallback right after a specialized BUILTIN Vector(x,y,z). */
            if (i > 0 && p->insts[i - 1].op == TKT_TIROP_BUILTIN &&
                p->insts[i - 1].ty == TKT_TIR_VECTOR && p->insts[i - 1].a == in->a)
                break;
            if (in->direct_proto >= 0) {
                const tkt_TirProto *tp = &m->protos[in->direct_proto];
                uint8_t k;
                for (k = 0; k < tp->nparams; k++) {
                    uint8_t ar = (uint8_t)(in->a + 1u + k);
                    if (tp->param_ty[k] == TKT_TIR_STRUCT) {
                        if ((in->struct_is_ptr & (1u << k)) ? !reg_has_ptr_sid(p, ar, tp->param_struct[k])
                                                            : !reg_has_val_sid(p, ar, tp->param_struct[k]))
                            return 0;
                    } else if (!fast_reg_has_ty(p, ar, tp->param_ty[k], tp->param_struct[k])) {
                        return 0;
                    }
                }
                if (in->c == 2 && tp->nrets == 1 &&
                    !fast_reg_has_ty(p, in->a, tp->ret_ty, tp->ret_struct))
                    return 0;
                if ((uint32_t)in->direct_proto == p->id)
                    uses_self_or_rec = 1;
                if (tp->fast_needs_L || tp->is_recursive)
                    needs_L = 1;
            } else if (in->packed_op != TKT_PACKED_NONE) {
                if (in->packed_op == TKT_PACKED_APPEND || in->packed_op == TKT_PACKED_POPLAST)
                    needs_L = 1;
            } else if (in->extern_id >= 0) {
                const tkt_TirExtern *ef = &m->externs[in->extern_id];
                uint8_t k;
                for (k = 0; k < ef->nparams; k++) {
                    if (!is_scalar_ty(ef->param_types[k]) ||
                        !fast_reg_has_scalar(p, (uint8_t)(in->a + 1u + k), ef->param_types[k]))
                        return 0;
                }
                if (in->c == 2 && ef->nrets == 1 &&
                    !fast_reg_has_scalar(p, in->a, ef->ret_type))
                    return 0;
                if (ef->pass_state || !ef->is_nothrow)
                    needs_L = 1;
            } else if (in->math_op != TKT_MATH_NONE) {
                uint8_t k, na = math_op_arity(in->math_op);
                for (k = 0; k < na; k++) {
                    if (!fast_reg_has_scalar(p, (uint8_t)(in->a + 1u + k), TKT_TIR_DOUBLE))
                        return 0;
                }
                if (in->c == 2 && !fast_reg_has_scalar(p, in->a, TKT_TIR_DOUBLE))
                    return 0;
            } else {
                return 0; /* dynamic call stays in boxed path */
            }
            break;
        default:
            return 0;
        }
    }

    if (uses_self_or_rec || p->is_recursive) {
        p->is_recursive = 1;
        needs_L = 1; /* keep L for clean stack-overflow guard */
    }
    p->fast_needs_L = (uint8_t)needs_L;
    p->is_inline_leaf = (!needs_L && !p->is_recursive && p->ninsts <= 48) ? 1 : 0;
    return 1;
}

void aot_specialize_module(tkt_TirModule *m, int interrupts_on)
{
    ProtoAnalysis *all_pa;
    uint32_t pi, j, u;
    int pass;

    if (!m || m->nprotos == 0)
        return;

    all_pa = (ProtoAnalysis *)calloc(m->nprotos, sizeof(ProtoAnalysis));
    if (!all_pa)
        return;

    /* Precompute which local slots in each prototype are captured by reference (UPREF). */
    for (pi = 0; pi < m->nprotos; pi++) {
        const tkt_TirProto *p = &m->protos[pi];
        for (j = 0; j < p->nchildren; j++) {
            const tkt_TirProto *ch = &m->protos[p->children[j]];
            for (u = 0; u < ch->nupvals; u++) {
                if (ch->upvals[u].kind == TKT_TIR_UPREF)
                    all_pa[pi].upref_reg[ch->upvals[u].idx] = 1;
            }
        }
    }

    /* Iterate specialization + fast-ABI discovery + effect pruning to fixed point (max 6 rounds). */
    for (pass = 0; pass < 6; pass++) {
        int changed = 0;
        uint64_t old_bs;

        /* Top-down / parent-before-child pass order: main_proto first, then all protos. */
        old_bs = all_pa[m->main_proto].boxed_struct_sids;
        analyze_proto(m, &m->protos[m->main_proto], all_pa, 0);
        if (all_pa[m->main_proto].boxed_struct_sids != old_bs)
            changed = 1;
        for (pi = 0; pi < m->nprotos; pi++) {
            if (pi == m->main_proto)
                continue;
            old_bs = all_pa[pi].boxed_struct_sids;
            analyze_proto(m, &m->protos[pi], all_pa, 1);
            if (all_pa[pi].boxed_struct_sids != old_bs)
                changed = 1;
        }

        /* Re-run effect pruning so functions calling only non-yielding fast callees lose may_yield. */
        aot_refine_effects(m, interrupts_on);

        for (pi = 0; pi < m->nprotos; pi++) {
            tkt_TirProto *p = &m->protos[pi];
            uint8_t old_fast = p->has_fast_abi;
            uint8_t old_needs_L = p->fast_needs_L;
            uint8_t new_fast = (uint8_t)compute_fast_abi(m, p, &all_pa[pi]);
            p->has_fast_abi = new_fast;
            if (new_fast != old_fast || p->fast_needs_L != old_needs_L)
                changed = 1;
        }
        if (!changed)
            break;
    }

    /* Final specialization pass with converged fast-ABI set:
       clear any tentative pass-0 escape marks on non-fast-ABI callers (whose callees
       may have gained has_fast_abi in later rounds), then re-analyze every proto using
       only confirmed tp->has_fast_abi, repeating if boxed_struct_sids grows. */
    for (pi = 0; pi < m->nprotos; pi++) {
        if (!m->protos[pi].has_fast_abi) {
            all_pa[pi].boxed_struct_sids = 0;
            memset(all_pa[pi].boxed_struct_line, 0, sizeof all_pa[pi].boxed_struct_line);
            memset(all_pa[pi].boxed_struct_op, 0, sizeof all_pa[pi].boxed_struct_op);
        }
    }
    for (pass = 0; pass < 3; pass++) {
        int grown = 0;
        uint64_t old_bs = all_pa[m->main_proto].boxed_struct_sids;
        analyze_proto(m, &m->protos[m->main_proto], all_pa, 0);
        if (all_pa[m->main_proto].boxed_struct_sids != old_bs)
            grown = 1;
        for (pi = 0; pi < m->nprotos; pi++) {
            tkt_TirProto *p = &m->protos[pi];
            if (pi == m->main_proto)
                continue;
            old_bs = all_pa[pi].boxed_struct_sids;
            analyze_proto(m, p, all_pa, p->has_fast_abi ? 1 : 0);
            if (all_pa[pi].boxed_struct_sids != old_bs)
                grown = 1;
        }
        if (!grown)
            break;
    }
    aot_refine_effects(m, interrupts_on);

    free(all_pa);
}
