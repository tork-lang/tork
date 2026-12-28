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
#include <stdio.h>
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
    RV_CLASS_TABLE,
    RV_STRUCT,
    RV_STRUCT_PTR,
    RV_STALE_PTR,
    RV_PACKED_ARR,
    RV_PACKED_METHOD,
    RV_ARRAY_CTOR,
    RV_STR_FORMAT,
    RV_ANY
};

typedef struct RegVal {
    uint8_t kind;
    uint8_t ty;
    int32_t id;
    int16_t src; /* for RV_STRUCT_PTR: local RV_STRUCT reg it borrows from, or -1 */
} RegVal;

static RegVal rv_top(void) { RegVal r = { RV_TOP, TKT_TIR_ANY, -1, -1 }; return r; }
static RegVal rv_any(void) { RegVal r = { RV_ANY, TKT_TIR_ANY, -1, -1 }; return r; }
static RegVal rv_ty(uint8_t t)
{
    RegVal r;
    if (t == TKT_TIR_ANY)
        return rv_any();
    r.kind = RV_TY;
    r.ty = t;
    r.id = -1;
    r.src = -1;
    return r;
}
/* A type table with no static handle of its own; `sid` records which declared
   type it belongs to, so constructors can be matched by identity. */
static RegVal rv_type_table(int32_t sid) { RegVal r = rv_ty(TKT_TIR_TABLE); r.id = sid; return r; }
static RegVal rv_proto(int32_t pid) { RegVal r = { RV_PROTO, TKT_TIR_ANY, pid, -1 }; return r; }
static RegVal rv_extern(int32_t eid) { RegVal r = { RV_EXTERN, TKT_TIR_ANY, eid, -1 }; return r; }
static RegVal rv_math(uint8_t mop) { RegVal r = { RV_MATH, TKT_TIR_ANY, (int32_t)mop, -1 }; return r; }
static RegVal rv_require(void) { RegVal r = { RV_REQUIRE, TKT_TIR_ANY, -1, -1 }; return r; }
static RegVal rv_kstr(int32_t sidx) { RegVal r = { RV_KSTR, TKT_TIR_STRING, sidx, -1 }; return r; }
static RegVal rv_module(int32_t sidx) { RegVal r = { RV_MODULE, TKT_TIR_TABLE, sidx, -1 }; return r; }
static RegVal rv_class_table(int32_t sid) { RegVal r = { RV_CLASS_TABLE, TKT_TIR_TABLE, sid, -1 }; return r; }
static RegVal rv_struct(int32_t sid) { RegVal r = { RV_STRUCT, TKT_TIR_STRUCT, sid, -1 }; return r; }
static RegVal rv_struct_ptr_from(int32_t sid, int16_t src) { RegVal r = { RV_STRUCT_PTR, TKT_TIR_STRUCT, sid, src }; return r; }
static RegVal rv_struct_ptr(int32_t sid) { return rv_struct_ptr_from(sid, -1); }
static RegVal rv_packed_arr(int32_t sid) { RegVal r = { RV_PACKED_ARR, TKT_TIR_PACKED_ARRAY, sid, -1 }; return r; }
static RegVal rv_packed_method(uint8_t pop, int32_t sid) { RegVal r = { RV_PACKED_METHOD, pop, sid, -1 }; return r; }
static RegVal rv_array_ctor(void) { RegVal r = { RV_ARRAY_CTOR, TKT_TIR_ANY, -1, -1 }; return r; }
static RegVal rv_str_format(void) { RegVal r = { RV_STR_FORMAT, TKT_TIR_ANY, -1, -1 }; return r; }

/* Verify a compile-time String(format: ...) literal only uses simple specifiers
   (%%, %d, %i, %s, %.Nf for 0<=N<=6) and return expected argument count. */
static int check_simple_fmt_lit(const char *s, uint32_t len, uint32_t *out_nargs)
{
    uint32_t i = 0, nargs = 0;
    while (i < len) {
        if (s[i] != '%') { i++; continue; }
        i++;
        if (i >= len) return 0;
        if (s[i] == '%') { i++; continue; }
        if (nargs >= 8u) return 0;
        if (s[i] == 'd' || s[i] == 'i' || s[i] == 's') {
            nargs++;
            i++;
        } else if (s[i] == '.' && i + 2u < len && s[i + 1u] >= '0' && s[i + 1u] <= '6' && s[i + 2u] == 'f') {
            nargs++;
            i += 3u;
        } else {
            return 0;
        }
    }
    if (out_nargs) *out_nargs = nargs;
    return nargs > 0;
}

static int rv_eq(RegVal a, RegVal b)
{
    return a.kind == b.kind && a.ty == b.ty && a.id == b.id && a.src == b.src;
}

static int is_struct_rv(RegVal v) { return v.kind == RV_STRUCT || v.kind == RV_STRUCT_PTR; }

static RegVal rv_join(RegVal a, RegVal b)
{
    if (a.kind == RV_TOP) return b;
    if (b.kind == RV_TOP) return a;
    if (rv_eq(a, b)) return a;
    if (a.kind == RV_STALE_PTR) return a;
    if (b.kind == RV_STALE_PTR) return b;
    if (a.kind == RV_STRUCT_PTR && b.kind == RV_STRUCT_PTR && a.id == b.id)
        return rv_struct_ptr_from(a.id, (a.src == b.src) ? a.src : -1);
    if (a.kind == RV_TY && b.kind == RV_TY && a.ty == b.ty)
        return rv_ty(a.ty); /* same type, different type-table identity */
    return rv_any();
}

static int is_scalar_ty(uint8_t t)
{
    return t == TKT_TIR_DOUBLE || t == TKT_TIR_INT || t == TKT_TIR_BOOL || t == TKT_TIR_VECTOR;
}

static int is_tkval_ty(uint8_t t)
{
    return t == TKT_TIR_ANY || t == TKT_TIR_TABLE;
}

static int is_fast_param_ty(uint8_t t)
{
    return is_scalar_ty(t) || t == TKT_TIR_STRUCT || t == TKT_TIR_PACKED_ARRAY || is_tkval_ty(t);
}

static int is_fast_ret_ty(uint8_t t)
{
    return is_scalar_ty(t) || t == TKT_TIR_STRUCT || is_tkval_ty(t);
}

static int is_ancestor(const tkt_TirModule *m, int16_t anc, int16_t sid)
{
    int steps = 0;
    if (anc < 0 || sid < 0 || (uint32_t)anc >= m->nstructs || (uint32_t)sid >= m->nstructs)
        return 0;
    while (sid >= 0 && (uint32_t)sid < m->nstructs && steps++ < 16) {
        if (sid == anc)
            return 1;
        sid = m->structs[sid].parent_sid;
    }
    return 0;
}

static int16_t find_class_by_line(const tkt_TirModule *m, uint32_t line, int want_sub)
{
    uint32_t si;
    if (!m || line == 0)
        return -1;
    for (si = 0; si < m->nstructs; si++) {
        const tkt_TirStruct *st = &m->structs[si];
        if (!st->is_flat_class || st->linedefined != line)
            continue;
        if (want_sub ? (st->parent_sid >= 0) : (st->parent_sid < 0))
            return (int16_t)si;
    }
    return -1;
}

static int is_direct_child(const tkt_TirProto *parent, uint32_t child_id)
{
    uint32_t i;
    for (i = 0; i < parent->nchildren; i++) {
        if (parent->children[i] == child_id)
            return 1;
    }
    return 0;
}

/* Exact compile-time mirror of aot_paramof/aot_bind_labels: returns 1 if
   labeled call arguments are already in 0..nargs-1 declaration order. */
static int tir_paramof(const char *s, const char *lb, size_t lblen, int *u)
{
    int pass, j;
    for (pass = (lb == NULL); pass < 2; pass++) {
        const char *q = s;
        for (j = 0; *q && *q != ')' && j < 255; j++) {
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
    return 255;
}

static int call_labels_in_order(const tkt_TirModule *m, const tkt_TirProto *tp,
                                const tkt_TirCallLabel *clb, uint8_t nargs)
{
    const char *name, *s, *q;
    int i, u = 0, extra = 0, skip;
    if (!tp || !clb || tp->name_str == 0 || tp->name_str > m->nstrings)
        return 0;
    name = m->strings[tp->name_str - 1].data;
    s = strchr(name, '(');
    if (!s)
        return 1;
    for (q = s + 1; *q && *q != ')'; q++)
        extra += (*q == ':');
    skip = (int)clb->has_recv;
    for (i = 0; i < (int)nargs; i++) {
        const char *lb = NULL;
        size_t lblen = 0;
        int slot;
        if (i >= skip && i - skip < (int)clb->nlabels) {
            uint32_t si = clb->labels[i - skip];
            if (si > 0 && si <= m->nstrings) {
                lb = m->strings[si - 1].data;
                lblen = m->strings[si - 1].len;
            }
        }
        slot = tir_paramof(s + 1, lb, lblen, &u);
        if (slot == 255 && extra < 255)
            slot = extra++;
        if (slot != i)
            return 0;
    }
    return 1;
}

static int16_t find_arr_hint(const tkt_TirModule *m, uint32_t line)
{
    uint32_t i;
    if (!m || line == 0)
        return -1;
    for (i = 0; i < m->narr_hints; i++) {
        if (m->arr_hints[i].line == line) {
            int16_t sid = m->arr_hints[i].struct_id;
            if (tkt_packed_is_scalar(sid))
                return sid;
            if (sid >= 0 && (uint32_t)sid < m->nstructs && m->structs[sid].is_value)
                return sid;
        }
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

/* Whether kc is the instance template of type sid: exactly its field names. */
static int tmpl_matches_type(const tkt_TirModule *m, const tkt_TirConst *kc, int16_t sid)
{
    uint32_t want = 0, ti;
    int16_t s;
    if (kc->kind != TKT_TIR_KTEMPLATE)
        return 0;
    for (s = sid; s >= 0; s = m->structs[s].parent_sid) {
        want += m->structs[s].nfields;
        if (m->structs[s].is_flat_class)
            break; /* flat classes already include inherited fields */
    }
    if (want != kc->u.tmpl.nfields)
        return 0;
    for (ti = 0; ti < kc->u.tmpl.nfields; ti++) {
        const tkt_TirString *ks = &m->strings[kc->u.tmpl.fields[ti].key_str];
        for (s = sid; s >= 0; s = m->structs[s].parent_sid) {
            if (find_struct_field(&m->structs[s], ks->data, ks->len) >= 0)
                break;
        }
        if (s < 0)
            return 0;
    }
    return 1;
}

/* The value struct instantiated by TOBJ `in`, or -1. Different types may have
   the same field names, so the type table in register b (or the constructor
   being compiled) decides; the field names alone decide only when a single
   declared type has them. */
static int16_t resolve_value_struct(const tkt_TirModule *m, const tkt_TirProto *p,
                                    const tkt_TirInst *in, RegVal table)
{
    const tkt_TirConst *kc = &p->consts[in->imm];
    int16_t sid = -1;
    uint32_t si;
    int n = 0;
    if (table.kind == RV_TY && table.ty == TKT_TIR_TABLE && table.id >= 0) {
        sid = (int16_t)table.id;
        return (m->structs[sid].is_value && tmpl_matches_type(m, kc, sid)) ? sid : -1;
    }
    if (in->b == 0 && p->ctor_tmpl_k >= 0) {
        for (si = 0; si < m->nstructs; si++) {
            if (m->structs[si].ctor_proto == (int32_t)p->id && tmpl_matches_type(m, kc, (int16_t)si)) {
                sid = (int16_t)si;
                n++;
            }
        }
        if (n == 1)
            return m->structs[sid].is_value ? sid : -1;
        n = 0;
    }
    for (si = 0; si < m->nstructs; si++) {
        if (tmpl_matches_type(m, kc, (int16_t)si)) {
            sid = (int16_t)si;
            n++;
        }
    }
    return (n == 1 && m->structs[sid].is_value) ? sid : -1;
}

/* The value struct whose declaration is the only one on this line, or -1. */
static int16_t find_value_struct_by_line(const tkt_TirModule *m, uint32_t line)
{
    int16_t sid = -1;
    uint32_t si;
    if (line == 0)
        return -1;
    for (si = 0; si < m->nstructs; si++) {
        if (m->structs[si].linedefined != line)
            continue;
        if (sid >= 0)
            return -1;
        sid = (int16_t)si;
    }
    return (sid >= 0 && m->structs[sid].is_value) ? sid : -1;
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

typedef struct SynthRecSite {
    uint32_t tnew_inst;
    uint32_t tfill_inst; /* TKT_TIR_NONE when is_tset == 1 */
    uint8_t  arr_reg;
    uint8_t  count;
    uint8_t  is_tset;    /* 1 for empty TNEW populated via homogeneous TSET(TCLONE+TSETF) */
    int16_t  sid;
} SynthRecSite;

typedef struct SynthTClone {
    uint32_t inst_idx;
    int16_t  sid;
} SynthTClone;

typedef struct ProtoAnalysis {
    uint8_t upref_reg[256];      /* 1 if any child captures this reg via UPREF, or paths merge a struct with another type in it: always boxed */
    uint8_t mixed;               /* 1 if paths merge different types in a register read afterwards */
    uint8_t tainted_reg[256];    /* 1 if reg written by multret/vararg/non-scalar */
    uint8_t scalar_mask[256];    /* bitmask of types written to reg r (1=D, 2=I, 4=B, 8=V, 16=tk_Value) */
    RegVal  all_defs[256];       /* join of all definitions to reg r across entire proto */
    int16_t ptr_defs[256];       /* -2 unseen, -1 conflict, >= 0 single struct_id */
    int16_t val_defs[256];       /* -2 unseen, -1 conflict, >= 0 single struct_id */
    int16_t pa_defs[256];        /* -2 unseen, -1 conflict, >= 0 single struct_id for pa_rN */
    uint64_t val_mask[256];      /* bit sid: reg holds stack value struct s<sid>_r<r> */
    uint64_t ptr_mask[256];      /* bit sid: reg holds struct pointer p<sid>_r<r> */
    uint64_t boxed_struct_sids;  /* bit sid: struct sid escapes to boxed ops in this proto */
    uint64_t heap_struct_sids;   /* bit sid: a call changes one through its heap object, so none is a C local */
    uint8_t settled;             /* the fast functions are known, so heap_struct_sids can be */
    uint32_t boxed_struct_line[64];
    uint16_t boxed_struct_op[64];
    uint8_t is_fast_pass;        /* 1 during fast-ABI specialization pass, 0 for boxed body */
    int16_t local_arr_kind[256]; /* -1=none, TKT_PACKED_SID_DOUBLE / DOUBLE0 for safe local TNEW */
    uint8_t filled_arr_bad[256]; /* 1 if reg cannot safely be lowered as packed scalar Array(repeating:count:) */
    uint8_t has_call_args;       /* 1 if any intra-module CALL targeted this proto */
    RegVal  call_args[16];       /* joined argument RegVals across intra-module call sites */
    uint8_t orig_any_param[16];  /* 1 if param_ty[k] was originally TKT_TIR_ANY before call-site propagation */
    RegVal  uv_in[256];          /* immutable UPVAL values inherited from parent proto */
    SynthRecSite synth_recs[8];  /* synthesized homogeneous record-array sites in this proto */
    uint8_t nsynth_recs;
    SynthTClone synth_tclones[64]; /* synthesized TCLONE instruction -> sid map for is_tset sites */
    uint8_t nsynth_tclones;
    int cur_pass;                  /* current fixed-point pass index */
} ProtoAnalysis;

static void mark_boxed_struct(ProtoAnalysis *pa, RegVal v, uint32_t line, uint16_t op)
{
    if ((v.kind == RV_STRUCT || v.kind == RV_STRUCT_PTR || v.kind == RV_STALE_PTR) && v.id >= 0 && v.id < 64) {
        uint64_t bit = (1ULL << (unsigned)v.id);
        if (!(pa->boxed_struct_sids & bit)) {
            pa->boxed_struct_line[v.id] = line;
            pa->boxed_struct_op[v.id] = op;
        }
        pa->boxed_struct_sids |= bit;
    }
}

/* Both sets only grow, so this tells whether either has. */
static int boxed_count(const ProtoAnalysis *pa)
{
    uint64_t a = pa->boxed_struct_sids, b = pa->heap_struct_sids;
    int n = 0;
    for (; a; a &= a - 1u)
        n++;
    for (; b; b &= b - 1u)
        n++;
    return n;
}

/* Values of struct sid live in the heap in this function, not in C locals. */
static int struct_in_heap(const tkt_TirProto *p, const ProtoAnalysis *pa, int32_t sid)
{
    return p->has_try || (sid >= 0 && sid < 64 && (pa->heap_struct_sids & (1ULL << (unsigned)sid)) != 0);
}

#define SRC_PARAM (-3)   /* RV_STRUCT_PTR.src: an argument, which the caller copied */
#define SRC_RESIZED (-4) /* RV_STALE_PTR.src: a packed array's element, and the array may have moved */

/* Instruction gidx uses R(r) as a struct: a stale pointer is fetched again
   when it can be (the backend repeats aot_ptr_chain), else its type is boxed. */
static void check_not_stale(const tkt_TirModule *m, const tkt_TirProto *p, ProtoAnalysis *pa, RegVal *st,
                            uint32_t gidx, uint32_t r)
{
    uint32_t chain[AOT_MAXCHAIN];
    int resized;
    if (st[r].kind != RV_STALE_PTR)
        return;
    if (st[r].src == SRC_RESIZED && aot_ptr_chain(m, p, gidx, (uint8_t)r, chain, &resized) > 0)
        st[r] = rv_struct_ptr(st[r].id);
    else
        mark_boxed_struct(pa, st[r], p->insts[gidx].line, p->insts[gidx].op);
}

/* Pointers to elements that instruction `in` may have moved become stale. */
static void stale_after_resize(const tkt_TirModule *m, const tkt_TirInst *in, RegVal *st, uint8_t maxregs)
{
    uint32_t k;
    for (k = 0; k < maxregs; k++) {
        if (st[k].kind == RV_STRUCT_PTR && st[k].src == -1 && st[k].id >= 0 && (uint32_t)st[k].id < m->nstructs &&
            (m->structs[st[k].id].is_value || m->structs[st[k].id].is_synth_record) &&
            aot_inst_resizes_sid(m, in, (int16_t)st[k].id)) {
            st[k].kind = RV_STALE_PTR;
            st[k].src = SRC_RESIZED;
        }
    }
}

/* Whether proto pid is a method, whose self may be an element of an array. */
static int is_struct_method(const tkt_TirModule *m, uint32_t pid)
{
    uint32_t si, k;
    for (si = 0; si < m->nstructs; si++)
        for (k = 0; k < m->structs[si].nmethods; k++)
            if (m->structs[si].method_protos[k] == (int32_t)pid)
                return 1;
    return 0;
}

/* Whether TSET's key is #array + 1, computed just before it in this block. */
int aot_key_is_append(const tkt_TirProto *p, uint32_t first, uint32_t gidx)
{
    const tkt_TirInst *in = &p->insts[gidx];
    uint32_t k;
    int plus1 = 0;
    for (k = gidx; k > first; k--) {
        const tkt_TirInst *pr = &p->insts[k - 1u];
        if (!aot_inst_writes_reg(pr, in->c))
            continue;
        if (!plus1 && pr->op == TKT_TIROP_ADDK && pr->b == in->c && p->consts[pr->c].kind == TKT_TIR_KNUMBER &&
            p->consts[pr->c].u.num == 1.0)
            plus1 = 1;
        else
            return plus1 && pr->op == TKT_TIROP_LEN && pr->b == in->b;
    }
    return 0;
}

static void invalidate_ptrs_to(const tkt_TirModule *m, RegVal st[256], uint8_t maxregs, uint8_t overwritten, int32_t sid)
{
    uint32_t k, fi;
    if (sid < 0 || (uint32_t)sid >= m->nstructs)
        return;
    for (k = 0; k < maxregs; k++) {
        if (k != overwritten && st[k].kind == RV_STRUCT_PTR && st[k].src == (int16_t)overwritten) {
            int hit = (st[k].id == sid);
            if (!hit) {
                const tkt_TirStruct *ost = &m->structs[sid];
                for (fi = 0; fi < ost->nfields; fi++) {
                    if (ost->fields[fi].ty == TKT_TIR_STRUCT && ost->fields[fi].nested_sid == st[k].id) {
                        hit = 1;
                        break;
                    }
                }
            }
            if (hit)
                st[k].kind = RV_STALE_PTR;
        }
    }
}

static int struct_is_boxed(const ProtoAnalysis *pa, int16_t sid)
{
    return (sid >= 0 && sid < 64 && (pa->boxed_struct_sids & (1ULL << (unsigned)sid)) != 0);
}

static int propagate_boxed_structs(const tkt_TirModule *m, ProtoAnalysis *all_pa)
{
    uint64_t nonval_mask = 0;
    uint64_t global_bs = 0;
    uint32_t pi, si, fi;
    int iter, changed = 0;

    /* Value structs (`is_value == 1`) use value semantics and track escaping per-proto;
       only reference flat classes and synthesized record arrays require global propagation. */
    for (si = 0; si < m->nstructs && si < 64; si++) {
        if (!m->structs[si].is_value)
            nonval_mask |= (1ULL << si);
    }
    if (nonval_mask == 0)
        return 0;

    for (pi = 0; pi < m->nprotos; pi++)
        global_bs |= (all_pa[pi].boxed_struct_sids & nonval_mask);

    for (iter = 0; iter < 8; iter++) {
        uint64_t next = global_bs;
        for (si = 0; si < m->nstructs && si < 64; si++) {
            const tkt_TirStruct *st = &m->structs[si];
            uint64_t sbit = 1ULL << si;
            if (st->is_value)
                continue;
            if (st->parent_sid >= 0 && st->parent_sid < 64 && !m->structs[st->parent_sid].is_value) {
                uint64_t pbit = 1ULL << (unsigned)st->parent_sid;
                if ((next & sbit) || (next & pbit))
                    next |= sbit | pbit;
            }
            for (fi = 0; fi < st->nfields; fi++) {
                int16_t nsid = st->fields[fi].nested_sid;
                if (nsid >= 0 && nsid < 64 && !m->structs[nsid].is_value &&
                    (next & (1ULL << (unsigned)nsid)))
                    next |= sbit;
            }
        }
        if (next == global_bs)
            break;
        global_bs = next;
    }

    for (pi = 0; pi < m->nprotos; pi++) {
        uint64_t merged = all_pa[pi].boxed_struct_sids | global_bs;
        if (all_pa[pi].boxed_struct_sids != merged) {
            all_pa[pi].boxed_struct_sids = merged;
            changed = 1;
        }
    }
    return changed;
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
    /* Static callee handles vanish in fast-ABI (no base[] slots), so they never
       conflict with scalar locals there. In a boxed body they DO write to base[r],
       so taint r via rv_any() to keep emit_sync_reg from overwriting base[r]. */
    if (v.kind == RV_PROTO || v.kind == RV_EXTERN || v.kind == RV_MATH ||
        v.kind == RV_REQUIRE || v.kind == RV_PACKED_METHOD || v.kind == RV_ARRAY_CTOR ||
        v.kind == RV_CLASS_TABLE || v.kind == RV_STR_FORMAT) {
        if (pa->is_fast_pass)
            return;
        pa->all_defs[r] = rv_any();
        return;
    }
    if (v.kind == RV_STRUCT_PTR) {
        record_sid(pa->ptr_defs, r, (int16_t)v.id);
        if (v.id >= 0 && v.id < 64)
            pa->ptr_mask[r] |= (1ULL << (unsigned)v.id);
        return;
    }
    if (v.kind == RV_STALE_PTR)
        return;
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
    if (v.kind == RV_ANY || (v.kind == RV_TY && v.ty == TKT_TIR_TABLE))
        pa->scalar_mask[r] |= 0x10u;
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

/* Local pre-scan helper: lightweight register classification for scan_local_packed_arrays.
   0=unknown, 1=proven_int, 2=proven_num, 3=other_non_num, 4=proven_str, 5=str_ctor_fn. */
static int scan_is_int_k(const tkt_TirConst *kc)
{
    if (kc->kind == TKT_TIR_KINTEGER)
        return 1;
    if (kc->kind == TKT_TIR_KNUMBER) {
        double d = kc->u.num;
        int64_t iv = (int64_t)d;
        return ((double)iv == d && d >= -4503599627370496.0 && d <= 4503599627370496.0);
    }
    return 0;
}

/* Zeroes the entries [from, end) of a register table, up to maxregs. */
static void clear_regs(uint8_t *tab, uint32_t from, uint32_t end, uint8_t maxregs)
{
    if (end > maxregs)
        end = maxregs;
    if (from < end)
        memset(tab + from, 0, end - from);
}

/* Pre-scan local non-escaping TNEW numeric arrays (`var t = [:]`, `var perm = [:]`),
   local non-escaping string arrays (`var parts = [:]`, `var strs = [:]`, `var f = [:]`),
   local non-escaping numeric/string hash maps (`var h = [:]`, `var m = [:]`),
   and unsafe uses of packed scalar arrays (`joined`, `TFILL`, non-numeric writes). */
static void scan_local_packed_arrays(const tkt_TirModule *m, const tkt_TirProto *p, ProtoAnalysis *pa)
{
    uint8_t cand[256];
    uint8_t scand[256];
    uint8_t nm_cand[256];
    uint8_t sm_cand[256];
    uint8_t str_tab[256]; /* non-escaping table holding only String or nil (e.g. [String?]) */
    uint8_t gfor_map_kind[256]; /* 1=NumMap, 2=StrMap for GFOR loop reg copied from map */
    uint8_t captured[256];
    uint8_t seen_tnew[256];
    uint8_t has_tset[256];
    uint8_t has_stset[256];
    uint8_t has_nm_tset[256];
    uint8_t has_nm_frac[256];
    uint8_t has_sm_tset[256];
    uint8_t uses_zero[256];
    uint8_t bad_scalar[256];
    uint8_t rkind[256]; /* 0=unk, 1=int, 2=num, 3=other, 4=str, 5=str_fn, 6=str_or_nil, 7=nil, 8=Array_ctor */
    uint32_t i, r;

    memset(cand, 0, sizeof cand);
    memset(scand, 0, sizeof scand);
    memset(nm_cand, 0, sizeof nm_cand);
    memset(sm_cand, 0, sizeof sm_cand);
    memset(str_tab, 0, sizeof str_tab);
    memset(gfor_map_kind, 0, sizeof gfor_map_kind);
    memset(captured, 0, sizeof captured);
    memset(seen_tnew, 0, sizeof seen_tnew);
    memset(has_tset, 0, sizeof has_tset);
    memset(has_stset, 0, sizeof has_stset);
    memset(has_nm_tset, 0, sizeof has_nm_tset);
    memset(has_nm_frac, 0, sizeof has_nm_frac);
    memset(has_sm_tset, 0, sizeof has_sm_tset);
    memset(uses_zero, 0, sizeof uses_zero);
    memset(bad_scalar, 0, sizeof bad_scalar);
    memset(rkind, 0, sizeof rkind);
    for (r = 0; r < 256; r++) {
        pa->local_arr_kind[r] = -1;
        pa->filled_arr_bad[r] = 0;
    }
    if (p->has_try)
        return;

    /* Identify registers captured by child UPVAL/UPREF. */
    for (i = 0; i < p->nchildren; i++) {
        const tkt_TirProto *ch = &m->protos[p->children[i]];
        uint32_t u;
        for (u = 0; u < ch->nupvals; u++) {
            if (ch->upvals[u].kind == TKT_TIR_UPREF || ch->upvals[u].kind == TKT_TIR_UPVAL) {
                captured[ch->upvals[u].idx] = 1;
                bad_scalar[ch->upvals[u].idx] = 1;
            }
        }
    }

    /* Check all instructions in p for disqualifying operations, value/key soundness, or 0-based indexing. */
    for (i = 0; i < p->ninsts; i++) {
        const tkt_TirInst *in = &p->insts[i];
        switch (in->op) {
        case TKT_TIROP_KNUM:
            cand[in->a] = scand[in->a] = nm_cand[in->a] = sm_cand[in->a] = str_tab[in->a] = 0;
            rkind[in->a] = 1;
            break;
        case TKT_TIROP_KCONST:
            cand[in->a] = scand[in->a] = nm_cand[in->a] = sm_cand[in->a] = str_tab[in->a] = 0;
            if (scan_is_int_k(&p->consts[in->imm]))
                rkind[in->a] = 1;
            else if (p->consts[in->imm].kind == TKT_TIR_KNUMBER)
                rkind[in->a] = 2;
            else if (p->consts[in->imm].kind == TKT_TIR_KSTRING)
                rkind[in->a] = 4;
            else if (p->consts[in->imm].kind == TKT_TIR_KNIL)
                rkind[in->a] = 7;
            else
                rkind[in->a] = 3;
            break;
        case TKT_TIROP_KNIL: {
            uint32_t k;
            for (k = in->a; k <= (uint32_t)in->a + (uint32_t)in->b && k < 256u; k++) {
                cand[k] = scand[k] = nm_cand[k] = sm_cand[k] = str_tab[k] = 0;
                rkind[k] = 7;
            }
            break;
        }
        case TKT_TIROP_CAT:
        case TKT_TIROP_ICAT:
            cand[in->a] = scand[in->a] = nm_cand[in->a] = sm_cand[in->a] = str_tab[in->a] = 0;
            rkind[in->a] = 4;
            break;
        case TKT_TIROP_KBOOL:
        case TKT_TIROP_TCLONE:
        case TKT_TIROP_TCLONER:
        case TKT_TIROP_TOBJ:
        case TKT_TIROP_CLOSURE:
        case TKT_TIROP_VARPACK:
            cand[in->a] = scand[in->a] = nm_cand[in->a] = sm_cand[in->a] = str_tab[in->a] = 0;
            rkind[in->a] = 3;
            break;
        case TKT_TIROP_TNEW:
            rkind[in->a] = 3;
            str_tab[in->a] = 0;
            if (!seen_tnew[in->a] && in->b == 0 && in->c == 0 &&
                !pa->upref_reg[in->a] && !captured[in->a] && find_arr_hint(m, in->line) < 0) {
                seen_tnew[in->a] = 1;
                cand[in->a] = 1;
                if (in->imm == 0) {
                    scand[in->a] = 1;
                    nm_cand[in->a] = 1;
                    sm_cand[in->a] = 1;
                }
            } else {
                cand[in->a] = scand[in->a] = nm_cand[in->a] = sm_cand[in->a] = 0;
            }
            break;
        case TKT_TIROP_GGET:
            cand[in->a] = scand[in->a] = nm_cand[in->a] = sm_cand[in->a] = str_tab[in->a] = 0;
            rkind[in->a] = 0;
            if (p->consts[in->imm].kind == TKT_TIR_KSTRING &&
                m->strings[p->consts[in->imm].u.str_idx].len == 5 &&
                memcmp(m->strings[p->consts[in->imm].u.str_idx].data, "Array", 5) == 0)
                rkind[in->a] = 8;
            break;
        case TKT_TIROP_GPATH:
            cand[in->a] = scand[in->a] = nm_cand[in->a] = sm_cand[in->a] = str_tab[in->a] = 0;
            rkind[in->a] = 0;
            if (p->consts[in->imm].kind == TKT_TIR_KIMPORT && p->consts[in->imm].u.imp.n == 2) {
                const tkt_TirString *s0 = &m->strings[p->consts[in->imm].u.imp.names[0]];
                const tkt_TirString *s1 = &m->strings[p->consts[in->imm].u.imp.names[1]];
                if (s0->len == 6 && memcmp(s0->data, "String", 6) == 0 &&
                    ((s1->len == 6 && memcmp(s1->data, "format", 6) == 0) ||
                     (s1->len == 5 && memcmp(s1->data, "bytes", 5) == 0)))
                    rkind[in->a] = 5;
            }
            break;
        case TKT_TIROP_ADD: case TKT_TIROP_SUB: case TKT_TIROP_MUL:
        case TKT_TIROP_IDIV: case TKT_TIROP_MOD:
            cand[in->a] = scand[in->a] = nm_cand[in->a] = sm_cand[in->a] = str_tab[in->a] = 0;
            if (rkind[in->b] == 1 && rkind[in->c] == 1)
                rkind[in->a] = 1;
            else
                rkind[in->a] = 2;
            break;
        case TKT_TIROP_DIV: case TKT_TIROP_POW:
            cand[in->a] = scand[in->a] = nm_cand[in->a] = sm_cand[in->a] = str_tab[in->a] = 0;
            rkind[in->a] = 2;
            break;
        case TKT_TIROP_ADDK: case TKT_TIROP_SUBK: case TKT_TIROP_MULK:
        case TKT_TIROP_MODK: case TKT_TIROP_IDIVK: case TKT_TIROP_RSUBK:
            cand[in->a] = scand[in->a] = nm_cand[in->a] = sm_cand[in->a] = str_tab[in->a] = 0;
            if (rkind[in->b] == 1 && scan_is_int_k(&p->consts[in->c]))
                rkind[in->a] = 1;
            else
                rkind[in->a] = 2;
            break;
        case TKT_TIROP_DIVK: case TKT_TIROP_POWK: case TKT_TIROP_RDIVK:
            cand[in->a] = scand[in->a] = nm_cand[in->a] = sm_cand[in->a] = str_tab[in->a] = 0;
            rkind[in->a] = 2;
            break;
        case TKT_TIROP_NEG:
            cand[in->a] = scand[in->a] = nm_cand[in->a] = sm_cand[in->a] = str_tab[in->a] = 0;
            rkind[in->a] = (rkind[in->b] == 1) ? 1 : 2;
            break;
        case TKT_TIROP_RFORPREP:
            if (rkind[in->a] != 1)
                rkind[in->a] = 2;
            break;
        case TKT_TIROP_TGET:
            if (in->nil_read == TKT_TIR_NIL_VALUE) {
                cand[in->b] = 0;
                bad_scalar[in->b] = 1;
            }
            cand[in->a] = scand[in->a] = nm_cand[in->a] = sm_cand[in->a] = str_tab[in->a] = 0;
            if (cand[in->b]) {
                if (rkind[in->c] != 1) {
                    cand[in->b] = 0;
                    bad_scalar[in->b] = 1;
                } else if (i > 0 && p->insts[i - 1].op == TKT_TIROP_KNUM &&
                           p->insts[i - 1].a == in->c && p->insts[i - 1].imm == 0) {
                    uses_zero[in->b] = 1;
                }
            }
            if (scand[in->b] && rkind[in->c] != 1)
                scand[in->b] = 0;
            if (nm_cand[in->b]) {
                if (rkind[in->c] != 1 && rkind[in->c] != 2)
                    nm_cand[in->b] = 0;
                else if (rkind[in->c] == 2)
                    has_nm_frac[in->b] = 1;
            }
            if (sm_cand[in->b] && rkind[in->c] != 4 && rkind[in->c] != 6)
                sm_cand[in->b] = 0;
            cand[in->c] = scand[in->c] = nm_cand[in->c] = sm_cand[in->c] = 0;
            if (str_tab[in->b])
                rkind[in->a] = 6; /* string or nil */
            else
                rkind[in->a] = cand[in->b] ? 2 : 0;
            break;
        case TKT_TIROP_TGETN:
            if (in->nil_read == TKT_TIR_NIL_VALUE) {
                cand[in->b] = 0;
                bad_scalar[in->b] = 1;
            }
            cand[in->a] = scand[in->a] = nm_cand[in->a] = sm_cand[in->a] = str_tab[in->a] = 0;
            nm_cand[in->b] = sm_cand[in->b] = 0;
            rkind[in->a] = str_tab[in->b] ? 6 : (cand[in->b] ? 2 : 0);
            break;
        case TKT_TIROP_TSET:
            cand[in->a] = cand[in->c] = scand[in->a] = scand[in->c] = 0;
            nm_cand[in->a] = nm_cand[in->c] = sm_cand[in->a] = sm_cand[in->c] = 0;
            if (str_tab[in->a] || str_tab[in->c]) { str_tab[in->a] = 0; str_tab[in->c] = 0; }
            if (str_tab[in->b] && rkind[in->a] != 4 && rkind[in->a] != 7)
                str_tab[in->b] = 0;
            if (cand[in->b] || !bad_scalar[in->b]) {
                if (rkind[in->a] != 1 && rkind[in->a] != 2) {
                    cand[in->b] = 0;
                    bad_scalar[in->b] = 1;
                }
                if (rkind[in->c] != 1) {
                    cand[in->b] = 0;
                    bad_scalar[in->b] = 1;
                }
                if (cand[in->b]) {
                    has_tset[in->b] = 1;
                    if (i > 0 && p->insts[i - 1].op == TKT_TIROP_KNUM &&
                        p->insts[i - 1].a == in->c && p->insts[i - 1].imm == 0)
                        uses_zero[in->b] = 1;
                    else if (i >= 2 && p->insts[i - 1].op == TKT_TIROP_RFORPREP &&
                             p->insts[i - 1].a == in->c) {
                        uint32_t k;
                        for (k = (i > 4 ? i - 4 : 0); k < i; k++) {
                            if (p->insts[k].op == TKT_TIROP_KNUM &&
                                p->insts[k].a == in->c && p->insts[k].imm == 0)
                                uses_zero[in->b] = 1;
                        }
                    }
                }
            }
            if (scand[in->b]) {
                if (rkind[in->a] != 4 || rkind[in->c] != 1)
                    scand[in->b] = 0;
                else
                    has_stset[in->b] = 1;
            }
            if (nm_cand[in->b]) {
                if ((rkind[in->a] != 1 && rkind[in->a] != 2 && rkind[in->a] != 7) ||
                    (rkind[in->c] != 1 && rkind[in->c] != 2)) {
                    nm_cand[in->b] = 0;
                } else {
                    has_nm_tset[in->b] = 1;
                    if (rkind[in->c] == 2)
                        has_nm_frac[in->b] = 1;
                }
            }
            if (sm_cand[in->b]) {
                if ((rkind[in->a] != 1 && rkind[in->a] != 2 && rkind[in->a] != 7) ||
                    (rkind[in->c] != 4 && rkind[in->c] != 6)) {
                    sm_cand[in->b] = 0;
                } else {
                    has_sm_tset[in->b] = 1;
                }
            }
            break;
        case TKT_TIROP_LEN:
            cand[in->a] = scand[in->a] = nm_cand[in->a] = sm_cand[in->a] = str_tab[in->a] = 0;
            nm_cand[in->b] = sm_cand[in->b] = 0;
            rkind[in->a] = 1;
            break;
        case TKT_TIROP_MOV:
            cand[in->a] = scand[in->a] = nm_cand[in->a] = sm_cand[in->a] = 0;
            scand[in->b] = 0;
            str_tab[in->a] = str_tab[in->b];
            rkind[in->a] = rkind[in->b];
            if (cand[in->b] || nm_cand[in->b] || sm_cand[in->b]) {
                int afor_copy = 0, gfor_copy = 0;
                uint32_t k;
                for (k = i + 1; k < p->ninsts && k <= i + 3; k++) {
                    if (p->insts[k].op == TKT_TIROP_AFORPREP && p->insts[k].a == in->a) {
                        afor_copy = 1;
                        break;
                    }
                    if (p->insts[k].op == TKT_TIROP_GFORPREP && p->insts[k].a == in->a) {
                        afor_copy = 1;
                        gfor_copy = 1;
                        break;
                    }
                }
                if (!afor_copy)
                    cand[in->b] = 0;
                if (!gfor_copy) {
                    nm_cand[in->b] = 0;
                    sm_cand[in->b] = 0;
                } else {
                    if (sm_cand[in->b]) gfor_map_kind[in->a] = 2;
                    else if (nm_cand[in->b]) gfor_map_kind[in->a] = 1;
                }
            }
            break;
        case TKT_TIROP_AFORPREP:
        case TKT_TIROP_AFORLOOP:
            scand[in->a] = nm_cand[in->a] = sm_cand[in->a] = 0;
            break;
        case TKT_TIROP_GFORPREP:
        case TKT_TIROP_GFORLOOP:
            scand[in->a] = 0;
            if (gfor_map_kind[in->a] == 2) {
                if ((uint32_t)in->a + 3u < 256u) rkind[in->a + 3u] = 4; /* StrMap key = String */
                if ((uint32_t)in->a + 4u < 256u) rkind[in->a + 4u] = 2; /* StrMap val = Double */
            } else if (gfor_map_kind[in->a] == 1) {
                if ((uint32_t)in->a + 3u < 256u) rkind[in->a + 3u] = 2; /* NumMap key = Double */
                if ((uint32_t)in->a + 4u < 256u) rkind[in->a + 4u] = 2; /* NumMap val = Double */
            }
            break;
        case TKT_TIROP_SELF: {
            int ok_method = 0;
            int ok_smethod = 0;
            if (p->consts[in->imm].kind == TKT_TIR_KSTRING) {
                const tkt_TirString *ms = &m->strings[p->consts[in->imm].u.str_idx];
                if ((ms->len == 6 && memcmp(ms->data, "append", 6) == 0) ||
                    (ms->len == 5 && memcmp(ms->data, "count", 5) == 0) ||
                    (ms->len == 9 && memcmp(ms->data, "removeAll", 9) == 0) ||
                    (ms->len == 10 && memcmp(ms->data, "removeLast", 10) == 0))
                    ok_method = 1;
                else if (ms->len == 4 && memcmp(ms->data, "sort", 4) == 0) {
                    if (i + 1 < p->ninsts && p->insts[i + 1].op == TKT_TIROP_CALL &&
                        p->insts[i + 1].a == in->a && p->insts[i + 1].b == 2 &&
                        p->insts[i + 1].c == 1 && p->insts[i + 1].extra == TKT_TIR_NONE) {
                        ok_method = 1;
                        ok_smethod = 1;
                    }
                } else if (ms->len == 6 && memcmp(ms->data, "joined", 6) == 0) {
                    uint32_t k = i + 1; /* only a call for one result has a direct form */
                    while (k < p->ninsts && !(p->insts[k].op == TKT_TIROP_CALL && p->insts[k].a == in->a))
                        k++;
                    ok_smethod = k < p->ninsts && p->insts[k].c == 2;
                }
            }
            if (!ok_method) {
                cand[in->b] = 0;
                bad_scalar[in->b] = 1;
            }
            if (!ok_smethod)
                scand[in->b] = 0;
            nm_cand[in->b] = sm_cand[in->b] = str_tab[in->b] = 0;
            cand[in->a] = scand[in->a] = nm_cand[in->a] = sm_cand[in->a] = str_tab[in->a] = 0;
            rkind[in->a] = 0;
            if ((uint32_t)in->a + 1u < 256u)
                rkind[in->a + 1u] = 0;
            break;
        }
        case TKT_TIROP_TFILL:
        case TKT_TIROP_TSEAL:
            cand[in->a] = scand[in->a] = nm_cand[in->a] = sm_cand[in->a] = str_tab[in->a] = 0;
            bad_scalar[in->a] = 1;
            break;
        case TKT_TIROP_TGETF:
        case TKT_TIROP_TSETF:
            cand[in->a] = cand[in->b] = scand[in->a] = scand[in->b] = 0;
            nm_cand[in->a] = nm_cand[in->b] = sm_cand[in->a] = sm_cand[in->b] = 0;
            str_tab[in->a] = str_tab[in->b] = 0;
            bad_scalar[in->b] = 1;
            if (in->op == TKT_TIROP_TGETF)
                rkind[in->a] = 0;
            break;
        case TKT_TIROP_RET: {
            uint32_t rend = (in->b == 0) ? p->maxregs : (uint32_t)in->a + (uint32_t)in->b - 1u;
            clear_regs(cand, in->a, rend, p->maxregs);
            clear_regs(scand, in->a, rend, p->maxregs);
            clear_regs(nm_cand, in->a, rend, p->maxregs);
            clear_regs(sm_cand, in->a, rend, p->maxregs);
            clear_regs(str_tab, in->a, rend, p->maxregs);
            break;
        }
        case TKT_TIROP_CALL: {
            uint8_t fn_k = rkind[in->a];
            uint8_t arg0_k = ((uint32_t)in->a + 1u < 256u) ? rkind[in->a + 1u] : 0;
            uint32_t aend = (in->b == 0) ? p->maxregs : (uint32_t)in->a + (uint32_t)in->b;
            clear_regs(cand, in->a, aend, p->maxregs);
            clear_regs(scand, in->a, aend, p->maxregs);
            clear_regs(nm_cand, in->a, aend, p->maxregs);
            clear_regs(sm_cand, in->a, aend, p->maxregs);
            clear_regs(str_tab, in->a, aend, p->maxregs);
            if (in->c == 0) {
                clear_regs(rkind, in->a, p->maxregs, p->maxregs);
            } else {
                clear_regs(rkind, in->a, (uint32_t)in->a + (uint32_t)in->c - 1u, p->maxregs);
                if (in->c == 2 && fn_k == 5)
                    rkind[in->a] = 4; /* String.format / String.bytes returns String */
                else if (in->c == 2 && fn_k == 8 && in->b == 3 && arg0_k == 7 && !captured[in->a])
                    str_tab[in->a] = 1; /* Array(repeating: nil, count: n) candidate [String?] */
            }
            break;
        }
        default:
            if (in->op == TKT_TIROP_USET || in->op == TKT_TIROP_GSET || in->op == TKT_TIROP_THROW ||
                in->op == TKT_TIROP_TSETN || in->op == TKT_TIROP_UGET ||
                in->op == TKT_TIROP_BUILTIN || in->op == TKT_TIROP_VARARG) {
                cand[in->a] = scand[in->a] = nm_cand[in->a] = sm_cand[in->a] = str_tab[in->a] = 0;
                if (in->op == TKT_TIROP_TSETN)
                    nm_cand[in->b] = sm_cand[in->b] = 0;
                rkind[in->a] = (in->op == TKT_TIROP_BUILTIN && rkind[in->a] == 5) ? 4 : 0;
            }
            break;
        }
    }

    /* Also detect 0-based index usage via any RFORPREP starting at KNUM 0 whose loop var indexes cand[r]. */
    for (i = 0; i < p->ninsts; i++) {
        const tkt_TirInst *in = &p->insts[i];
        if ((in->op == TKT_TIROP_TSET || in->op == TKT_TIROP_TGET) && (cand[in->b] || scand[in->b])) {
            uint32_t k;
            for (k = 0; k < p->ninsts; k++) {
                if (p->insts[k].op == TKT_TIROP_KNUM && p->insts[k].a == in->c && p->insts[k].imm == 0) {
                    uses_zero[in->b] = 1;
                    scand[in->b] = 0;
                    break;
                }
            }
        }
    }

    /* Disqualify 0-based candidates if iterated with AFOR/GFOR (which is 1-based) or sorted. */
    for (i = 0; i < p->ninsts; i++) {
        const tkt_TirInst *in = &p->insts[i];
        if (in->op == TKT_TIROP_MOV && cand[in->b] && uses_zero[in->b]) {
            uint32_t k;
            for (k = i + 1; k < p->ninsts && k <= i + 3; k++) {
                if ((p->insts[k].op == TKT_TIROP_AFORPREP || p->insts[k].op == TKT_TIROP_GFORPREP) &&
                    p->insts[k].a == in->a)
                    cand[in->b] = 0;
            }
        }
        if (in->op == TKT_TIROP_SELF && cand[in->b] && uses_zero[in->b] &&
            p->consts[in->imm].kind == TKT_TIR_KSTRING) {
            const tkt_TirString *ms = &m->strings[p->consts[in->imm].u.str_idx];
            if (ms->len == 4 && memcmp(ms->data, "sort", 4) == 0)
                cand[in->b] = 0;
        }
    }

    for (r = 0; r < p->maxregs; r++) {
        pa->filled_arr_bad[r] = bad_scalar[r];
        if (cand[r] && has_tset[r]) {
            pa->local_arr_kind[r] = uses_zero[r] ? TKT_PACKED_SID_DOUBLE0 : TKT_PACKED_SID_DOUBLE;
        } else if (scand[r] && has_stset[r]) {
            pa->local_arr_kind[r] = TKT_PACKED_SID_STRING;
        } else if (nm_cand[r] && has_nm_tset[r] && has_nm_frac[r]) {
            pa->local_arr_kind[r] = TKT_PACKED_SID_NUMMAP;
        } else if (sm_cand[r] && has_sm_tset[r]) {
            pa->local_arr_kind[r] = TKT_PACKED_SID_STRMAP;
        }
    }
}

static char *spec_dup_str(const char *s, uint32_t len)
{
    char *p = (char *)malloc((size_t)len + 1);
    if (p) {
        memcpy(p, s, len);
        p[len] = '\0';
    }
    return p;
}

static uint32_t spec_align_up(uint32_t off, uint32_t al)
{
    return (al <= 1) ? off : ((off + al - 1u) & ~(al - 1u));
}

static uint8_t simple_const_scalar_ty(const tkt_TirSimpleConst *sc)
{
    switch (sc->kind) {
    case TKT_TIR_KNUMBER:  return TKT_TIR_DOUBLE;
    case TKT_TIR_KINTEGER: return TKT_TIR_INT;
    case TKT_TIR_KTRUE:
    case TKT_TIR_KFALSE:   return TKT_TIR_BOOL;
    case TKT_TIR_KVECTOR:  return TKT_TIR_VECTOR;
    case TKT_TIR_KNIL:     return TKT_TIR_NIL;
    default:               return TKT_TIR_ANY;
    }
}

static int find_synth_site_for_inst(const ProtoAnalysis *pa, uint32_t gidx)
{
    uint8_t i;
    for (i = 0; i < pa->nsynth_recs; i++) {
        if (gidx >= pa->synth_recs[i].tnew_inst && gidx <= pa->synth_recs[i].tfill_inst)
            return (int)i;
    }
    return -1;
}

/* Synthesize packed C99 record-array element structs for non-escaping homogeneous
   table-array literals (`[ [x: ..., y: ...], ... ]`, e.g., nbody.tork). */
static int inst_touches_reg(const tkt_TirInst *in, uint8_t r)
{
    switch (in->op) {
    case TKT_TIROP_MOV: case TKT_TIROP_NEG: case TKT_TIROP_NOT: case TKT_TIROP_LEN:
    case TKT_TIROP_TGETN: case TKT_TIROP_TSETN: case TKT_TIROP_TGETF: case TKT_TIROP_TSETF:
    case TKT_TIROP_ISTYPE: case TKT_TIROP_JEQ: case TKT_TIROP_JNE: case TKT_TIROP_JLT:
    case TKT_TIROP_JLE: case TKT_TIROP_JNLT: case TKT_TIROP_JNLE:
    case TKT_TIROP_ADDK: case TKT_TIROP_SUBK: case TKT_TIROP_MULK: case TKT_TIROP_DIVK:
    case TKT_TIROP_MODK: case TKT_TIROP_POWK: case TKT_TIROP_IDIVK:
    case TKT_TIROP_RSUBK: case TKT_TIROP_RDIVK:
        return in->a == r || in->b == r;
    case TKT_TIROP_SELF:
        return in->a == r || (uint8_t)(in->a + 1u) == r || in->b == r;
    case TKT_TIROP_ADD: case TKT_TIROP_SUB: case TKT_TIROP_MUL: case TKT_TIROP_DIV:
    case TKT_TIROP_MOD: case TKT_TIROP_POW: case TKT_TIROP_IDIV:
    case TKT_TIROP_TGET: case TKT_TIROP_TSET: case TKT_TIROP_ISA:
        return in->a == r || in->b == r || in->c == r;
    case TKT_TIROP_CAT: case TKT_TIROP_ICAT:
        return in->a == r || (r >= in->b && r <= in->c);
    case TKT_TIROP_CALL:
    case TKT_TIROP_BUILTIN: {
        uint32_t aend = (in->b == 0) ? 256u : (uint32_t)in->a + (uint32_t)in->b;
        uint32_t rend = (in->c == 0) ? 256u : (uint32_t)in->a + (uint32_t)in->c - 1u;
        return (r >= in->a && r < aend) || (r >= in->a && r < rend);
    }
    case TKT_TIROP_RET: {
        uint32_t rend = (in->b == 0) ? 256u : (uint32_t)in->a + (uint32_t)in->b - 1u;
        return r >= in->a && r < rend;
    }
    case TKT_TIROP_TFILL: {
        uint32_t end = (in->c == 1) ? (uint32_t)in->a + (uint32_t)in->b : 255u;
        return r >= in->a && r <= end;
    }
    case TKT_TIROP_KNIL:
        return r >= in->a && r <= (uint32_t)in->a + (uint32_t)in->b;
    case TKT_TIROP_RFORPREP: case TKT_TIROP_RFORLOOP: case TKT_TIROP_RFORLOOPX:
        return r == in->a || r == (uint8_t)(in->a + 1u);
    case TKT_TIROP_NFORPREP: case TKT_TIROP_NFORLOOP:
        return r >= in->a && r <= (uint32_t)in->a + 2u;
    case TKT_TIROP_AFORPREP: case TKT_TIROP_AFORLOOP:
    case TKT_TIROP_GFORPREP: case TKT_TIROP_GFORLOOP:
        return r >= in->a && r < (uint32_t)in->a + 5u;
    case TKT_TIROP_NOP: case TKT_TIROP_JMP: case TKT_TIROP_LOOP:
    case TKT_TIROP_TRY: case TKT_TIROP_ENDTRY:
        return 0;
    default:
        return in->a == r;
    }
}

static int16_t find_synth_tclone_sid(const ProtoAnalysis *pa, uint32_t inst_idx)
{
    uint8_t i;
    for (i = 0; i < pa->nsynth_tclones; i++) {
        if (pa->synth_tclones[i].inst_idx == inst_idx)
            return pa->synth_tclones[i].sid;
    }
    return -1;
}

static int find_synth_tset_by_reg(const ProtoAnalysis *pa, uint8_t arr_r)
{
    uint8_t i;
    for (i = 0; i < pa->nsynth_recs; i++) {
        if (pa->synth_recs[i].is_tset && pa->synth_recs[i].arr_reg == arr_r)
            return (int)i;
    }
    return -1;
}

static int synthesize_record_arrays(tkt_TirModule *m, ProtoAnalysis *all_pa)
{
    uint32_t pi;
    int added = 0;

    for (pi = 0; pi < m->nprotos; pi++) {
        const tkt_TirProto *p = &m->protos[pi];
        ProtoAnalysis *pa = &all_pa[pi];
        uint32_t bi, ii;
        if (p->has_try || pa->nsynth_recs >= 8)
            continue;

        for (bi = 0; bi < p->nblocks && pa->nsynth_recs < 8 && m->nstructs < 64; bi++) {
            const tkt_TirBlock *blk = &p->blocks[bi];
            for (ii = 0; ii < blk->ninsts && pa->nsynth_recs < 8 && m->nstructs < 64; ii++) {
                uint32_t tnew_idx = blk->first_inst + ii;
                const tkt_TirInst *tn = &p->insts[tnew_idx];
                uint8_t arr_r;
                uint32_t tfill_idx = TKT_TIR_NONE, k, count;
                int16_t tmpl_k[64];
                uint8_t elem_seen[64];
                uint8_t field_ty[32];
                uint32_t field_key[32];
                uint32_t nfields = 0, fi, ei;
                int ok = 1;
                int alias_r = -1;

                if (tn->op != TKT_TIROP_TNEW || tn->b != 0 || tn->c != 0)
                    continue;
                arr_r = tn->a;
                if (pa->upref_reg[arr_r] || find_arr_hint(m, tn->line) >= 0)
                    continue;

                /* Case B: empty TNEW(imm == 0) populated by homogeneous TSET(TCLONE + scalar TSETF)
                   e.g. `var recs = [:]; recs[i] = [key: x % 1000, id: i]; recs.sort(by: { a, b in ... })`. */
                if (tn->imm == 0) {
                    uint32_t tclone_idxs[16];
                    uint32_t ntclones = 0;
                    uint32_t ntsets = 0;
                    uint32_t b2, i2;
                    if (tkt_packed_is_scalar(pa->local_arr_kind[arr_r]) || find_synth_tset_by_reg(pa, arr_r) >= 0)
                        continue;
                    /* Disqualify if arr_r is captured by any child proto. */
                    {
                        uint32_t ci, u;
                        for (ci = 0; ci < p->nchildren && ok; ci++) {
                            const tkt_TirProto *ch = &m->protos[p->children[ci]];
                            for (u = 0; u < ch->nupvals; u++) {
                                if ((ch->upvals[u].kind == TKT_TIR_UPREF || ch->upvals[u].kind == TKT_TIR_UPVAL) &&
                                    ch->upvals[u].idx == arr_r) {
                                    ok = 0;
                                    break;
                                }
                            }
                        }
                    }
                    /* Verify every instruction in p touching arr_r is a safe record-array op. */
                    for (b2 = 0; b2 < p->nblocks && ok; b2++) {
                        const tkt_TirBlock *cb = &p->blocks[b2];
                        for (i2 = 0; i2 < cb->ninsts && ok; i2++) {
                            uint32_t gi = cb->first_inst + i2;
                            const tkt_TirInst *in = &p->insts[gi];
                            if (!inst_touches_reg(in, arr_r))
                                continue;
                            if (in->op == TKT_TIROP_TNEW && gi == tnew_idx)
                                continue;
                            if (in->op == TKT_TIROP_LEN || in->op == TKT_TIROP_TGET || in->op == TKT_TIROP_TGETN) {
                                if (in->a == arr_r || (in->op == TKT_TIROP_TGET && in->c == arr_r)) ok = 0;
                                continue;
                            }
                            if (in->op == TKT_TIROP_SELF && in->b == arr_r && in->a != arr_r &&
                                p->consts[in->imm].kind == TKT_TIR_KSTRING) {
                                const tkt_TirString *ms = &m->strings[p->consts[in->imm].u.str_idx];
                                if ((ms->len == 5 && memcmp(ms->data, "count", 5) == 0) ||
                                    (ms->len == 9 && memcmp(ms->data, "removeAll", 9) == 0) ||
                                    (ms->len == 10 && memcmp(ms->data, "removeLast", 10) == 0) ||
                                    (ms->len == 4 && memcmp(ms->data, "sort", 4) == 0))
                                    continue;
                                ok = 0;
                                continue;
                            }
                            if (in->op == TKT_TIROP_TSET && in->b == arr_r && in->a != arr_r && in->c != arr_r) {
                                /* Walk back in current block to find TCLONE defining in->a and its TSETFs. */
                                uint32_t back, tcl_i = TKT_TIR_NONE;
                                uint32_t tsetf_mask = 0;
                                const tkt_TirConst *kc;
                                for (back = gi; back > cb->first_inst; back--) {
                                    const tkt_TirInst *pr = &p->insts[back - 1u];
                                    if (pr->op == TKT_TIROP_TCLONE && pr->a == in->a) {
                                        tcl_i = back - 1u;
                                        break;
                                    }
                                    if (pr->op == TKT_TIROP_TSETF && pr->b == in->a)
                                        continue;
                                    if (pr->a == in->a && pr->op != TKT_TIROP_TSET && pr->op != TKT_TIROP_TSETN &&
                                        pr->op != TKT_TIROP_TFILL) {
                                        break;
                                    }
                                }
                                if (tcl_i == TKT_TIR_NONE || ntclones >= 16) { ok = 0; break; }
                                kc = &p->consts[p->insts[tcl_i].imm];
                                if (kc->kind != TKT_TIR_KTEMPLATE || kc->u.tmpl.nfields == 0 || kc->u.tmpl.nfields > 32) {
                                    ok = 0; break;
                                }
                                if (nfields == 0) {
                                    nfields = kc->u.tmpl.nfields;
                                    for (fi = 0; fi < nfields; fi++) {
                                        field_key[fi] = kc->u.tmpl.fields[fi].key_str;
                                        field_ty[fi] = TKT_TIR_NIL;
                                    }
                                } else {
                                    if (kc->u.tmpl.nfields != nfields) { ok = 0; break; }
                                    for (fi = 0; fi < nfields; fi++) {
                                        uint32_t fj, match = nfields;
                                        for (fj = 0; fj < nfields; fj++) {
                                            if (field_key[fj] == kc->u.tmpl.fields[fi].key_str) { match = fj; break; }
                                        }
                                        if (match == nfields) { ok = 0; break; }
                                    }
                                }
                                /* Scan TSETFs between tcl_i and gi. */
                                for (k = tcl_i + 1u; k < gi && ok; k++) {
                                    const tkt_TirInst *stf = &p->insts[k];
                                    if (stf->op == TKT_TIROP_TSETF && stf->b == in->a) {
                                        const tkt_TirConst *fkc = &p->consts[stf->imm];
                                        uint8_t rty = TKT_TIR_ANY;
                                        uint32_t fj, match = nfields, bk2;
                                        for (bk2 = k; bk2 > cb->first_inst; bk2--) {
                                            const tkt_TirInst *def = &p->insts[bk2 - 1u];
                                            if (def->a == stf->a && def->op != TKT_TIROP_TSETF &&
                                                def->op != TKT_TIROP_TSET && def->op != TKT_TIROP_TSETN &&
                                                def->op != TKT_TIROP_TFILL) {
                                                if (is_scalar_ty(def->ty)) rty = def->ty;
                                                break;
                                            }
                                        }
                                        if (rty == TKT_TIR_ANY && pa->all_defs[stf->a].kind == RV_TY &&
                                            is_scalar_ty(pa->all_defs[stf->a].ty))
                                            rty = pa->all_defs[stf->a].ty;
                                        if (rty == TKT_TIR_ANY) {
                                            /* Loop counters from RFORPREP are guaranteed DOUBLE even when register is reused. */
                                            uint32_t li;
                                            for (li = 0; li < p->ninsts; li++) {
                                                if (p->insts[li].op == TKT_TIROP_RFORPREP && p->insts[li].a == stf->a) {
                                                    rty = TKT_TIR_DOUBLE;
                                                    break;
                                                }
                                            }
                                        }
                                        if (fkc->kind != TKT_TIR_KSTRING || !is_scalar_ty(rty)) { ok = 0; break; }
                                        for (fj = 0; fj < nfields; fj++) {
                                            if (field_key[fj] == fkc->u.str_idx) { match = fj; break; }
                                        }
                                        if (match == nfields) { ok = 0; break; }
                                        tsetf_mask |= (1u << match);
                                        if (field_ty[match] == TKT_TIR_NIL) field_ty[match] = rty;
                                        else if (field_ty[match] != rty) { ok = 0; break; }
                                    } else if (inst_touches_reg(stf, in->a)) {
                                        ok = 0;
                                    }
                                }
                                /* Merge non-overwritten template fields. */
                                for (fi = 0; ok && fi < kc->u.tmpl.nfields; fi++) {
                                    uint32_t fj, match = nfields;
                                    uint8_t ft = simple_const_scalar_ty(&kc->u.tmpl.fields[fi].val);
                                    for (fj = 0; fj < nfields; fj++) {
                                        if (field_key[fj] == kc->u.tmpl.fields[fi].key_str) { match = fj; break; }
                                    }
                                    if (match == nfields) { ok = 0; break; }
                                    if (tsetf_mask & (1u << match)) continue;
                                    if (!is_scalar_ty(ft)) { ok = 0; break; }
                                    if (field_ty[match] == TKT_TIR_NIL) field_ty[match] = ft;
                                    else if (field_ty[match] != ft) { ok = 0; break; }
                                }
                                if (ok) {
                                    tclone_idxs[ntclones++] = tcl_i;
                                    ntsets++;
                                }
                                continue;
                            }
                            ok = 0;
                        }
                    }
                    for (fi = 0; ok && fi < nfields; fi++) {
                        if (!is_scalar_ty(field_ty[fi])) ok = 0;
                    }
                    if (!ok || ntsets == 0 || nfields == 0 || pa->nsynth_tclones + ntclones > 64)
                        continue;

                    {
                        tkt_TirStruct *ns = (tkt_TirStruct *)realloc(m->structs, (size_t)(m->nstructs + 1u) * sizeof(tkt_TirStruct));
                        tkt_TirStruct *st;
                        char nm[32];
                        uint32_t off = 0, max_al = 1;
                        int16_t sid;
                        if (!ns)
                            continue;
                        m->structs = ns;
                        sid = (int16_t)m->nstructs;
                        st = &m->structs[m->nstructs++];
                        memset(st, 0, sizeof *st);
                        snprintf(nm, sizeof nm, "_rec_%d", (int)sid);
                        st->name = spec_dup_str(nm, (uint32_t)strlen(nm));
                        st->parent_sid = -1;
                        st->ctor_proto = -1;
                        st->is_synth_record = 1;
                        st->is_leaf = 1;
                        st->fields = (tkt_TirStructField *)calloc(nfields, sizeof(tkt_TirStructField));
                        if (!st->fields) { m->nstructs--; continue; }
                        st->nfields = nfields;
                        for (fi = 0; fi < nfields; fi++) {
                            const tkt_TirString *ks = &m->strings[field_key[fi]];
                            tkt_TirStructField *df = &st->fields[fi];
                            uint32_t fsz = (field_ty[fi] == TKT_TIR_BOOL) ? 4u : (field_ty[fi] == TKT_TIR_VECTOR ? 12u : 8u);
                            uint32_t fal = (field_ty[fi] == TKT_TIR_BOOL || field_ty[fi] == TKT_TIR_VECTOR) ? 4u : 8u;
                            df->name = spec_dup_str(ks->data, ks->len);
                            df->ty = field_ty[fi];
                            df->nested_sid = -1;
                            off = spec_align_up(off, fal);
                            df->c_offset = off;
                            off += fsz;
                            if (fal > max_al) max_al = fal;
                        }
                        st->c_align = max_al;
                        st->c_size = spec_align_up(off, max_al);

                        pa->synth_recs[pa->nsynth_recs].tnew_inst = tnew_idx;
                        pa->synth_recs[pa->nsynth_recs].tfill_inst = TKT_TIR_NONE;
                        pa->synth_recs[pa->nsynth_recs].arr_reg = arr_r;
                        pa->synth_recs[pa->nsynth_recs].count = 0;
                        pa->synth_recs[pa->nsynth_recs].is_tset = 1;
                        pa->synth_recs[pa->nsynth_recs].sid = sid;
                        pa->nsynth_recs++;
                        for (k = 0; k < ntclones; k++) {
                            pa->synth_tclones[pa->nsynth_tclones].inst_idx = tclone_idxs[k];
                            pa->synth_tclones[pa->nsynth_tclones].sid = sid;
                            pa->nsynth_tclones++;
                        }
                        added = 1;
                    }
                    continue;
                }

                if (tn->imm <= 0)
                    continue;

                /* Find matching fixed-count TFILL(a=arr_r, c=1, imm=0) in the same block. */
                for (k = tnew_idx + 1; k < blk->first_inst + blk->ninsts; k++) {
                    const tkt_TirInst *in = &p->insts[k];
                    if (in->op == TKT_TIROP_TFILL && in->a == arr_r && in->c == 1 && in->imm == 0 && in->b > 0) {
                        tfill_idx = k;
                        break;
                    }
                    if (in->op == TKT_TIROP_TNEW && in->a == arr_r)
                        break;
                }
                if (tfill_idx == TKT_TIR_NONE)
                    continue;
                count = p->insts[tfill_idx].b;
                if (count == 0 || count > 64 || (uint32_t)arr_r + count >= p->maxregs)
                    continue;

                memset(elem_seen, 0, sizeof elem_seen);
                for (ei = 0; ei < count; ei++) tmpl_k[ei] = -1;

                /* Check every TCLONE / TSETF between TNEW and TFILL.
                   Note: Tork table-literal templates pre-populate runtime-computed fields
                   with KFALSE placeholders that are overwritten by TSETF before TFILL. */
                {
                    uint32_t tsetf_mask[64];
                    memset(tsetf_mask, 0, sizeof tsetf_mask);
                    /* First pass over TCLONEs: collect field keys and verify identical shapes. */
                    for (k = tnew_idx + 1; k < tfill_idx && ok; k++) {
                        const tkt_TirInst *in = &p->insts[k];
                        if (in->op == TKT_TIROP_TCLONE && in->a > arr_r && in->a <= (uint8_t)(arr_r + count)) {
                            uint32_t slot = (uint32_t)(in->a - arr_r - 1u);
                            const tkt_TirConst *kc = &p->consts[in->imm];
                            if (elem_seen[slot] || kc->kind != TKT_TIR_KTEMPLATE ||
                                kc->u.tmpl.nfields == 0 || kc->u.tmpl.nfields > 32) {
                                ok = 0;
                                break;
                            }
                            elem_seen[slot] = 1;
                            tmpl_k[slot] = (int16_t)in->imm;
                            if (nfields == 0) {
                                nfields = kc->u.tmpl.nfields;
                                for (fi = 0; fi < nfields; fi++) {
                                    field_key[fi] = kc->u.tmpl.fields[fi].key_str;
                                    field_ty[fi] = TKT_TIR_NIL;
                                }
                            } else {
                                if (kc->u.tmpl.nfields != nfields) { ok = 0; break; }
                                for (fi = 0; fi < nfields; fi++) {
                                    uint32_t ks = kc->u.tmpl.fields[fi].key_str;
                                    uint32_t fj, match = nfields;
                                    for (fj = 0; fj < nfields; fj++) {
                                        if (field_key[fj] == ks) { match = fj; break; }
                                    }
                                    if (match == nfields) { ok = 0; break; }
                                }
                            }
                        } else if (in->op == TKT_TIROP_TSETF && in->b > arr_r && in->b <= (uint8_t)(arr_r + count)) {
                            uint32_t slot = (uint32_t)(in->b - arr_r - 1u);
                            const tkt_TirConst *kc = &p->consts[in->imm];
                            uint8_t rty = TKT_TIR_ANY;
                            uint32_t match = nfields, fj, back;
                            for (back = k; back > blk->first_inst; back--) {
                                const tkt_TirInst *def = &p->insts[back - 1u];
                                if (def->a == in->a && def->op != TKT_TIROP_TSETF && def->op != TKT_TIROP_TSET &&
                                    def->op != TKT_TIROP_TSETN && def->op != TKT_TIROP_TFILL) {
                                    if (is_scalar_ty(def->ty))
                                        rty = def->ty;
                                    break;
                                }
                            }
                            if (rty == TKT_TIR_ANY && pa->all_defs[in->a].kind == RV_TY && is_scalar_ty(pa->all_defs[in->a].ty))
                                rty = pa->all_defs[in->a].ty;
                            if (kc->kind != TKT_TIR_KSTRING || !is_scalar_ty(rty)) {
                                ok = 0;
                                break;
                            }
                            for (fj = 0; fj < nfields; fj++) {
                                if (field_key[fj] == kc->u.str_idx) { match = fj; break; }
                            }
                            if (match == nfields) { ok = 0; break; }
                            tsetf_mask[slot] |= (1u << match);
                            if (field_ty[match] == TKT_TIR_NIL) field_ty[match] = rty;
                            else if (field_ty[match] != rty) { ok = 0; break; }
                        } else if (in->a == arr_r) {
                            ok = 0;
                        }
                    }
                    /* Second pass: merge non-overwritten template field types. */
                    for (ei = 0; ok && ei < count; ei++) {
                        const tkt_TirConst *kc;
                        if (!elem_seen[ei] || tmpl_k[ei] < 0) { ok = 0; break; }
                        kc = &p->consts[tmpl_k[ei]];
                        for (fi = 0; fi < kc->u.tmpl.nfields; fi++) {
                            uint32_t ks = kc->u.tmpl.fields[fi].key_str;
                            uint8_t ft = simple_const_scalar_ty(&kc->u.tmpl.fields[fi].val);
                            uint32_t fj, match = nfields;
                            for (fj = 0; fj < nfields; fj++) {
                                if (field_key[fj] == ks) { match = fj; break; }
                            }
                            if (match == nfields) { ok = 0; break; }
                            if (tsetf_mask[ei] & (1u << match))
                                continue; /* placeholder overwritten by TSETF */
                            if (!is_scalar_ty(ft)) { ok = 0; break; }
                            if (field_ty[match] == TKT_TIR_NIL) field_ty[match] = ft;
                            else if (field_ty[match] != ft) { ok = 0; break; }
                        }
                    }
                }
                for (fi = 0; ok && fi < nfields; fi++) {
                    if (!is_scalar_ty(field_ty[fi])) ok = 0;
                }
                if (!ok)
                    continue;

                /* Optional immediate MOV dst, arr_r (e.g. `var bodies = [ ... ]`). */
                if (tfill_idx + 1u < blk->first_inst + blk->ninsts &&
                    p->insts[tfill_idx + 1u].op == TKT_TIROP_MOV &&
                    p->insts[tfill_idx + 1u].b == arr_r &&
                    !pa->upref_reg[p->insts[tfill_idx + 1u].a]) {
                    alias_r = (int)p->insts[tfill_idx + 1u].a;
                }

                /* Verify the array register (alias_r if moved immediately, else arr_r)
                   does not escape in p via unsupported ops after construction. */
                {
                    uint8_t tracked_r = (alias_r >= 0) ? (uint8_t)alias_r : arr_r;
                    uint32_t start_k = (alias_r >= 0) ? (tfill_idx + 2u) : (tfill_idx + 1u);
                    if (alias_r >= 0) {
                        for (k = 0; k <= tfill_idx && ok; k++) {
                            if (inst_touches_reg(&p->insts[k], tracked_r))
                                ok = 0;
                        }
                    }
                    for (k = start_k; k < p->ninsts && ok; k++) {
                        const tkt_TirInst *in = &p->insts[k];
                        if (!inst_touches_reg(in, tracked_r))
                            continue;
                        switch (in->op) {
                        case TKT_TIROP_LEN:
                        case TKT_TIROP_TGET:
                        case TKT_TIROP_TGETN:
                        case TKT_TIROP_SELF:
                            if (in->a == tracked_r) ok = 0;
                            break;
                        default:
                            ok = 0;
                            break;
                        }
                    }
                }
                if (!ok)
                    continue;

                /* Append synthesized flat record struct to m->structs[]. */
                {
                    tkt_TirStruct *ns = (tkt_TirStruct *)realloc(m->structs, (size_t)(m->nstructs + 1u) * sizeof(tkt_TirStruct));
                    tkt_TirStruct *st;
                    char nm[32];
                    uint32_t off = 0, max_al = 1;
                    int16_t sid;
                    if (!ns)
                        continue;
                    m->structs = ns;
                    sid = (int16_t)m->nstructs;
                    st = &m->structs[m->nstructs++];
                    memset(st, 0, sizeof *st);
                    snprintf(nm, sizeof nm, "_rec_%d", (int)sid);
                    st->name = spec_dup_str(nm, (uint32_t)strlen(nm));
                    st->parent_sid = -1;
                    st->ctor_proto = -1;
                    st->is_synth_record = 1;
                    st->is_leaf = 1;
                    st->fields = (tkt_TirStructField *)calloc(nfields, sizeof(tkt_TirStructField));
                    if (!st->fields) {
                        m->nstructs--;
                        continue;
                    }
                    st->nfields = nfields;
                    for (fi = 0; fi < nfields; fi++) {
                        const tkt_TirString *ks = &m->strings[field_key[fi]];
                        tkt_TirStructField *df = &st->fields[fi];
                        uint32_t fsz = (field_ty[fi] == TKT_TIR_BOOL) ? 4u : (field_ty[fi] == TKT_TIR_VECTOR ? 12u : 8u);
                        uint32_t fal = (field_ty[fi] == TKT_TIR_BOOL || field_ty[fi] == TKT_TIR_VECTOR) ? 4u : 8u;
                        df->name = spec_dup_str(ks->data, ks->len);
                        df->ty = field_ty[fi];
                        df->nested_sid = -1;
                        off = spec_align_up(off, fal);
                        df->c_offset = off;
                        off += fsz;
                        if (fal > max_al) max_al = fal;
                    }
                    st->c_align = max_al;
                    st->c_size = spec_align_up(off, max_al);

                    pa->synth_recs[pa->nsynth_recs].tnew_inst = tnew_idx;
                    pa->synth_recs[pa->nsynth_recs].tfill_inst = tfill_idx;
                    pa->synth_recs[pa->nsynth_recs].arr_reg = arr_r;
                    pa->synth_recs[pa->nsynth_recs].count = (uint8_t)count;
                    pa->synth_recs[pa->nsynth_recs].sid = sid;
                    pa->nsynth_recs++;
                    added = 1;
                }
            }
        }
    }
    return added;
}

/* A packed array's method is not loaded when its call is specialized; a call
   that stayed dynamic (an untyped argument) needs the method. The first CALL
   at the method's register is the one that uses it. */
static void pair_packed_calls(tkt_TirProto *p)
{
    uint32_t i, j;
    for (i = 0; i < p->ninsts; i++) {
        tkt_TirInst *in = &p->insts[i];
        if (in->op != TKT_TIROP_SELF || in->packed_op == TKT_PACKED_NONE)
            continue;
        for (j = i + 1; j < p->ninsts; j++) {
            if (p->insts[j].op == TKT_TIROP_CALL && p->insts[j].a == in->a)
                break;
        }
        if (j == p->ninsts || p->insts[j].packed_op == TKT_PACKED_NONE)
            in->packed_op = TKT_PACKED_NONE;
    }
}

/* A flat struct cannot hold a boxed one: a path through it must reach the
   object itself. Boxes the structs that contain a boxed struct. */
static void box_containers(const tkt_TirModule *m, ProtoAnalysis *pa)
{
    uint32_t si, fi;
    int grew = pa->boxed_struct_sids != 0;
    while (grew) {
        grew = 0;
        for (si = 0; si < m->nstructs && si < 64; si++) {
            const tkt_TirStruct *st = &m->structs[si];
            if (pa->boxed_struct_sids & (1ULL << si))
                continue;
            for (fi = 0; fi < st->nfields; fi++) {
                int16_t in = st->fields[fi].nested_sid;
                if (st->fields[fi].ty == TKT_TIR_STRUCT && in >= 0 && in < 64 &&
                    (pa->boxed_struct_sids & (1ULL << in))) {
                    mark_boxed_struct(pa, rv_struct((int32_t)si), pa->boxed_struct_line[in], pa->boxed_struct_op[in]);
                    grew = 1;
                    break;
                }
            }
        }
    }
}

typedef struct RegSet { uint64_t w[4]; } RegSet;

static int rs_has(const RegSet *s, uint32_t r) { return (int)((s->w[r >> 6] >> (r & 63u)) & 1u); }

static void rs_put(RegSet *s, uint32_t from, uint32_t to, int on)
{
    for (; from < to && from < 256; from++) {
        if (on) s->w[from >> 6] |= 1ULL << (from & 63u);
        else s->w[from >> 6] &= ~(1ULL << (from & 63u));
    }
}

/* Steps the live registers back over one instruction. */
static void live_before(const tkt_TirModule *m, const tkt_TirProto *p, const tkt_TirInst *in, RegSet *live)
{
    uint32_t a = in->a, b = in->b, c = in->c, top = p->maxregs, u;
    switch (in->op) {
    case TKT_TIROP_NOP: case TKT_TIROP_JMP: case TKT_TIROP_LOOP: case TKT_TIROP_UCLOSE:
    case TKT_TIROP_TRY: case TKT_TIROP_ENDTRY: case TKT_TIROP_COUNT:
        break;
    case TKT_TIROP_KNIL:
        rs_put(live, a, a + b + 1u, 0);
        break;
    case TKT_TIROP_KBOOL: case TKT_TIROP_KNUM: case TKT_TIROP_KCONST: case TKT_TIROP_UGET:
    case TKT_TIROP_GGET: case TKT_TIROP_GPATH: case TKT_TIROP_TNEW: case TKT_TIROP_TCLONE:
    case TKT_TIROP_TCLONER: case TKT_TIROP_VARPACK:
        rs_put(live, a, a + 1u, 0);
        break;
    case TKT_TIROP_CLOSURE: {
        const tkt_TirProto *ch = &m->protos[p->children[in->imm]];
        rs_put(live, a, a + 1u, 0);
        for (u = 0; u < ch->nupvals; u++)
            if (ch->upvals[u].kind != TKT_TIR_UPUP)
                rs_put(live, ch->upvals[u].idx, ch->upvals[u].idx + 1u, 1);
        break;
    }
    case TKT_TIROP_VARARG:
        rs_put(live, a, b ? a + b - 1u : top, 0);
        break;
    case TKT_TIROP_MOV: case TKT_TIROP_TOBJ: case TKT_TIROP_TGETN: case TKT_TIROP_TGETF:
    case TKT_TIROP_ADDK: case TKT_TIROP_SUBK: case TKT_TIROP_MULK: case TKT_TIROP_DIVK:
    case TKT_TIROP_MODK: case TKT_TIROP_POWK: case TKT_TIROP_IDIVK: case TKT_TIROP_RSUBK:
    case TKT_TIROP_RDIVK: case TKT_TIROP_NEG: case TKT_TIROP_NOT: case TKT_TIROP_LEN:
    case TKT_TIROP_ISTYPE:
        rs_put(live, a, a + 1u, 0);
        rs_put(live, b, b + 1u, 1);
        break;
    case TKT_TIROP_TGET: case TKT_TIROP_ADD: case TKT_TIROP_SUB: case TKT_TIROP_MUL:
    case TKT_TIROP_DIV: case TKT_TIROP_MOD: case TKT_TIROP_POW: case TKT_TIROP_IDIV:
    case TKT_TIROP_ISA:
        rs_put(live, a, a + 1u, 0);
        rs_put(live, b, b + 1u, 1);
        rs_put(live, c, c + 1u, 1);
        break;
    case TKT_TIROP_CAT: case TKT_TIROP_ICAT:
        rs_put(live, a, a + 1u, 0);
        rs_put(live, b, c + 1u, 1);
        break;
    case TKT_TIROP_SELF:
        rs_put(live, a, a + 2u, 0);
        rs_put(live, b, b + 1u, 1);
        break;
    case TKT_TIROP_CALL:
        rs_put(live, a, c ? a + c - 1u : top, 0);
        rs_put(live, a, b ? a + b : top, 1);
        break;
    case TKT_TIROP_BUILTIN: /* falls through to the CALL when it does not apply */
        rs_put(live, a, b ? a + b : top, 1);
        break;
    case TKT_TIROP_RET:
        rs_put(live, a, b ? a + b - 1u : top, 1);
        break;
    case TKT_TIROP_TFILL:
        rs_put(live, a, c ? a + b + 1u : top, 1);
        break;
    case TKT_TIROP_TSET:
        rs_put(live, a, a + 1u, 1);
        rs_put(live, b, b + 1u, 1);
        rs_put(live, c, c + 1u, 1);
        break;
    case TKT_TIROP_TSETN: case TKT_TIROP_TSETF: case TKT_TIROP_JEQ: case TKT_TIROP_JNE:
    case TKT_TIROP_JLT: case TKT_TIROP_JLE: case TKT_TIROP_JNLT: case TKT_TIROP_JNLE:
        rs_put(live, a, a + 1u, 1);
        rs_put(live, b, b + 1u, 1);
        break;
    case TKT_TIROP_NFORPREP: case TKT_TIROP_NFORLOOP: case TKT_TIROP_RFORPREP: case TKT_TIROP_RFORLOOP:
    case TKT_TIROP_RFORLOOPX: case TKT_TIROP_AFORPREP: case TKT_TIROP_GFORPREP:
        rs_put(live, a, a + 3u, 1);
        break;
    case TKT_TIROP_AFORLOOP: case TKT_TIROP_GFORLOOP:
        rs_put(live, a + 3u, a + 5u, 0);
        rs_put(live, a, a + 3u, 1);
        break;
    default: /* USET GSET TSEAL UNWRAP JT JF JNIL JNNIL JEQK JNEK JTABLE THROW */
        rs_put(live, a, a + 1u, 1);
        break;
    }
}

/* The successors of block b, the targets of a jump table included. */
static uint32_t block_succs(const tkt_TirProto *p, uint32_t b, uint32_t i, int64_t *to)
{
    const tkt_TirBlock *blk = &p->blocks[b];
    const tkt_TirInst *last = blk->ninsts ? &p->insts[blk->first_inst + blk->ninsts - 1u] : NULL;
    *to = -1;
    if (i < 2)
        *to = i ? blk->succ1 : blk->succ0;
    else if (last && last->op == TKT_TIROP_JTABLE && i - 2u < p->consts[last->imm].u.jumps.nentries)
        *to = p->consts[last->imm].u.jumps.entries[i - 2u].target_bb;
    else
        return 0;
    return 1;
}

/* Whether R(r) may be read from block b on before it is written. */
static int live_from(const tkt_TirModule *m, const tkt_TirProto *p, uint32_t b, uint32_t r, uint8_t *seen)
{
    const tkt_TirBlock *blk = &p->blocks[b];
    uint32_t i;
    int64_t to;
    if (seen[b])
        return 0;
    seen[b] = 1;
    for (i = 0; i < blk->ninsts; i++) {
        const tkt_TirInst *in = &p->insts[blk->first_inst + i];
        RegSet none = {{0, 0, 0, 0}}, all = {{~0ULL, ~0ULL, ~0ULL, ~0ULL}};
        live_before(m, p, in, &none);
        if (rs_has(&none, r))
            return 1;
        live_before(m, p, in, &all);
        if (!rs_has(&all, r))
            return 0;
    }
    for (i = 0; block_succs(p, b, i, &to); i++) {
        if (to >= 0 && live_from(m, p, (uint32_t)to, r, seen))
            return 1;
    }
    return 0;
}

/* Whether a test for nil can see the value instruction gidx of block b loads. */
static int reaches_nil_test(const tkt_TirModule *m, const tkt_TirProto *p, uint32_t b, uint32_t gidx)
{
    RegSet *in_set = (RegSet *)calloc(p->nblocks, sizeof *in_set);
    uint8_t *todo = (uint8_t *)calloc(p->nblocks, 1);
    uint32_t bi = b, i = gidx + 1u - p->blocks[b].first_inst, w, r;
    int found = 0, more = in_set && todo;
    RegSet s = {{0, 0, 0, 0}};
    rs_put(&s, p->insts[gidx].a, p->insts[gidx].a + 1u, 1);
    while (more && !found) {
        const tkt_TirBlock *blk = &p->blocks[bi];
        int64_t to;
        for (; i < blk->ninsts; i++) {
            const tkt_TirInst *in = &p->insts[blk->first_inst + i];
            RegSet kept = {{~0ULL, ~0ULL, ~0ULL, ~0ULL}};
            int moves = in->op == TKT_TIROP_MOV && rs_has(&s, in->b);
            if ((in->op == TKT_TIROP_JNIL || in->op == TKT_TIROP_JNNIL || in->op == TKT_TIROP_JT ||
                 in->op == TKT_TIROP_JF || in->op == TKT_TIROP_NOT) &&
                rs_has(&s, in->op == TKT_TIROP_NOT ? in->b : in->a)) {
                found = 1;
                break;
            }
            live_before(m, p, in, &kept);
            for (r = 0; r < p->maxregs; r++) {
                if (!rs_has(&kept, r) || aot_inst_writes_reg(in, (uint8_t)r) ||
                    (in->op == TKT_TIROP_CALL && r >= in->a))
                    rs_put(&s, r, r + 1u, 0);
            }
            if (in->op == TKT_TIROP_MOV)
                rs_put(&s, in->a, in->a + 1u, moves);
        }
        for (i = 0; block_succs(p, bi, i, &to); i++) {
            for (w = 0; to >= 0 && w < 4; w++) {
                if (s.w[w] & ~in_set[to].w[w]) {
                    in_set[to].w[w] |= s.w[w];
                    todo[to] = 1;
                }
            }
        }
        for (more = 0, bi = 0; bi < p->nblocks && !more; bi++)
            more = todo[bi];
        if (more) {
            todo[--bi] = 0;
            s = in_set[bi];
            i = 0;
        }
    }
    free(in_set);
    free(todo);
    return found;
}

/* Finds the array reads whose result the code tests for nil (tkt_TirNilRead). */
static void mark_nil_reads(const tkt_TirModule *m, tkt_TirProto *p, const ProtoAnalysis *pa)
{
    uint32_t b, i;
    int tests = 0;
    for (i = 0; i < p->ninsts; i++) {
        uint16_t op = p->insts[i].op;
        p->insts[i].nil_read = TKT_TIR_NIL_NONE;
        tests |= op == TKT_TIROP_JNIL || op == TKT_TIROP_JNNIL || op == TKT_TIROP_JT || op == TKT_TIROP_JF ||
                 op == TKT_TIROP_NOT;
    }
    if (!tests)
        return;
    for (b = 0; b < p->nblocks; b++) {
        const tkt_TirBlock *blk = &p->blocks[b];
        for (i = 0; i < blk->ninsts; i++) {
            uint32_t gidx = blk->first_inst + i;
            tkt_TirInst *in = &p->insts[gidx], *next = in + 1;
            if (in->op != TKT_TIROP_TGET && in->op != TKT_TIROP_TGETN)
                continue;
            if (i + 2u == blk->ninsts && (next->op == TKT_TIROP_JNIL || next->op == TKT_TIROP_JNNIL) &&
                next->a == in->a && !pa->upref_reg[in->a] && b + 1u < p->nblocks) {
                uint32_t to = next->op == TKT_TIROP_JNIL ? (uint32_t)next->imm : b + 1u;
                uint8_t *seen = (uint8_t *)calloc(p->nblocks, 1);
                if (seen && !live_from(m, p, to, in->a, seen))
                    in->nil_read = TKT_TIR_NIL_BRANCH;
                free(seen);
            }
            if (in->nil_read == TKT_TIR_NIL_NONE && (pa->upref_reg[in->a] || reaches_nil_test(m, p, b, gidx)))
                in->nil_read = TKT_TIR_NIL_VALUE;
        }
    }
}

/* Registers in which paths merge different types, and that are read
   afterwards, must be boxed on every path: the register is for a value struct
   (upref_reg), the type is for a flat class, whose references must agree, and
   a fast function, which keeps scalars in C locals only, cannot be one.
   Returns whether something new must be boxed; merged[b] holds the candidates
   at the start of block b, structs those with a value struct, and classes the
   flat classes in each of its registers. */
static int box_merged(const tkt_TirModule *m, const tkt_TirProto *p, ProtoAnalysis *pa, const RegSet *merged,
                      const RegSet *structs, const uint64_t (*classes)[256])
{
    RegSet *in;
    uint32_t bi, i, r;
    int changed = 1, found = 0;
    for (bi = 0; bi < p->nblocks && !found; bi++)
        found = (merged[bi].w[0] | merged[bi].w[1] | merged[bi].w[2] | merged[bi].w[3]) != 0;
    if (!found)
        return 0;
    in = (RegSet *)calloc(p->nblocks, sizeof *in);
    if (!in)
        return 0;
    while (changed) {
        changed = 0;
        for (bi = p->nblocks; bi-- > 0;) {
            const tkt_TirBlock *blk = &p->blocks[bi];
            RegSet live = {{0, 0, 0, 0}};
            if (blk->succ0 >= 0) for (i = 0; i < 4; i++) live.w[i] |= in[blk->succ0].w[i];
            if (blk->succ1 >= 0) for (i = 0; i < 4; i++) live.w[i] |= in[blk->succ1].w[i];
            if (blk->ninsts && p->insts[blk->first_inst + blk->ninsts - 1u].op == TKT_TIROP_JTABLE) {
                const tkt_TirConst *kc = &p->consts[p->insts[blk->first_inst + blk->ninsts - 1u].imm];
                for (r = 0; r < kc->u.jumps.nentries; r++)
                    if (kc->u.jumps.entries[r].target_bb < p->nblocks)
                        for (i = 0; i < 4; i++) live.w[i] |= in[kc->u.jumps.entries[r].target_bb].w[i];
            }
            for (i = blk->ninsts; i-- > 0;)
                live_before(m, p, &p->insts[blk->first_inst + i], &live);
            if (blk->handler_bb >= 0) for (i = 0; i < 4; i++) live.w[i] |= in[blk->handler_bb].w[i];
            if (memcmp(&live, &in[bi], sizeof live) != 0) {
                in[bi] = live;
                changed = 1;
            }
        }
    }
    found = 0;
    for (bi = 0; bi < p->nblocks; bi++)
        for (r = 0; r < p->maxregs; r++)
            if (rs_has(&merged[bi], r) && rs_has(&in[bi], r)) {
                uint64_t boxed = pa->boxed_struct_sids;
                pa->mixed = 1;
                for (i = 0; classes[bi][r] >> i; i++) {
                    if ((classes[bi][r] >> i) & 1u)
                        mark_boxed_struct(pa, rv_struct((int32_t)i), p->insts[p->blocks[bi].first_inst].line,
                                          p->insts[p->blocks[bi].first_inst].op);
                    if (i == 63)
                        break;
                }
                if (pa->boxed_struct_sids != boxed)
                    found = 1;
                if (rs_has(&structs[bi], r) && !pa->upref_reg[r]) {
                    pa->upref_reg[r] = 1;
                    found = 1;
                }
            }
    free(in);
    return found;
}

static RegVal merge_reg(const tkt_TirModule *m, RegSet *merged, RegSet *structs, uint64_t *classes, uint32_t r,
                        RegVal a, RegVal b)
{
    RegVal j = rv_join(a, b);
    RegVal side[2];
    int i;
    if (j.kind != RV_ANY)
        return j;
    if (a.kind != RV_ANY || b.kind != RV_ANY)
        rs_put(merged, r, r + 1u, 1);
    side[0] = a;
    side[1] = b;
    for (i = 0; i < 2; i++) {
        if (!is_struct_rv(side[i]))
            continue;
        if (side[i].id >= 0 && side[i].id < 64 && (uint32_t)side[i].id < m->nstructs &&
            m->structs[side[i].id].is_flat_class)
            classes[r] |= 1ULL << (unsigned)side[i].id;
        else
            rs_put(structs, r, r + 1u, 1);
    }
    return j;
}

/* Returns 1 when more registers turned out to need boxing: analyze again. */
static int analyze_proto_once(tkt_TirModule *m, tkt_TirProto *p, ProtoAnalysis *all_pa, int use_fast_params)
{
    ProtoAnalysis *pa = &all_pa[p->id];
    uint32_t nbb = p->nblocks;
    RegVal (*in_st)[256] = (RegVal (*)[256])calloc(nbb, sizeof(*in_st));
    uint8_t *visited = (uint8_t *)calloc(nbb, 1);
    uint8_t *in_work = (uint8_t *)calloc(nbb, 1);
    uint32_t *work = (uint32_t *)malloc((size_t)(nbb + 1) * sizeof(uint32_t));
    uint32_t whead = 0, wtail = 0;
    uint32_t r, bi, ii;
    RegVal ret_st_join = rv_top();
    RegSet *merged = (RegSet *)calloc((size_t)nbb * 2u, sizeof *merged);
    uint64_t (*classes)[256] = (uint64_t (*)[256])calloc(nbb, sizeof *classes);
    int again;

    if (!in_st || !visited || !in_work || !work || !merged || !classes) {
        free(in_st); free(visited); free(in_work); free(work); free(merged); free(classes);
        return 0;
    }

    pa->is_fast_pass = (uint8_t)(use_fast_params != 0);
    pa->mixed = 0;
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
                    in_st[0][r] = rv_struct_ptr_from(p->param_struct[r], r == 0 && is_struct_method(m, p->id) ? -1 : SRC_PARAM);
                else if (p->param_ty[r] == TKT_TIR_PACKED_ARRAY && tkt_packed_is_valid(p->param_struct[r]))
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
            uint32_t gidx = blk->first_inst + ii;
            tkt_TirInst *in = &p->insts[gidx];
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
                check_not_stale(m, p, pa, st, gidx, in->b);
                res = st[in->b];
                if (res.kind == RV_TY && is_scalar_ty(res.ty)) {
                    in->ty = res.ty;
                } else if (res.kind == RV_STRUCT && res.id >= 0) {
                    in->ty = TKT_TIR_STRUCT;
                    in->struct_id = (int16_t)res.id;
                    if ((uint32_t)res.id < m->nstructs && m->structs[res.id].is_flat_class) {
                        /* Preserve class reference semantics: MOV borrows a pointer to local sN_rB. */
                        in->struct_is_ptr = 2;
                        res = rv_struct_ptr_from(res.id, (int16_t)in->b);
                    }
                } else if (res.kind == RV_STRUCT_PTR && res.id >= 0) {
                    in->ty = TKT_TIR_STRUCT;
                    in->struct_id = (int16_t)res.id;
                    in->struct_is_ptr = 1;
                } else if (res.kind == RV_PACKED_ARR && tkt_packed_is_any(res.id)) {
                    in->ty = TKT_TIR_PACKED_ARRAY;
                    in->struct_id = (int16_t)res.id;
                } else if (res.kind == RV_TY && res.ty == TKT_TIR_TABLE) {
                    in->ty = TKT_TIR_TABLE;
                } else if (res.kind == RV_ANY) {
                    in->ty = TKT_TIR_ANY;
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
                in->ty = TKT_TIR_BOOL;
                res = rv_ty(TKT_TIR_BOOL);
                writes_a = 1;
                break;
            case TKT_TIROP_ISA:
                mark_boxed_struct(pa, st[in->b], in->line, in->op);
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
                        in->extern_id = eid;
                    } else if (s0->len == 4 && memcmp(s0->data, "Math", 4) == 0) {
                        uint8_t mop = match_math_name(s1->data, s1->len);
                        if (mop != TKT_MATH_NONE) {
                            res = rv_math(mop);
                            in->math_op = mop;
                        }
                    } else if (s0->len == 6 && memcmp(s0->data, "String", 6) == 0 &&
                               s1->len == 6 && memcmp(s1->data, "format", 6) == 0) {
                        res = rv_str_format();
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
                    else if (s0->len == 5 && memcmp(s0->data, "Array", 5) == 0)
                        res = rv_array_ctor();
                    else if (use_fast_params && s0->len == 6 && memcmp(s0->data, "Vector", 6) == 0)
                        res = rv_require(); /* static handle; does not taint Vector result slot */
                }
                writes_a = 1;
                break;
            }
            case TKT_TIROP_TNEW: {
                int sidx = find_synth_site_for_inst(pa, gidx);
                int16_t sid = -1;
                if (sidx >= 0 && pa->synth_recs[sidx].tnew_inst == gidx &&
                    !struct_is_boxed(pa, pa->synth_recs[sidx].sid)) {
                    sid = pa->synth_recs[sidx].sid;
                } else if (!p->has_try && in->b == 0 && in->c == 0) {
                    sid = find_arr_hint(m, in->line);
                }
                if (tkt_packed_is_scalar(sid) && pa->filled_arr_bad[a])
                    sid = -1;
                if (sid == -1 && !p->has_try && in->b == 0 && in->c == 0 &&
                    tkt_packed_is_any(pa->local_arr_kind[a]))
                    sid = pa->local_arr_kind[a];
                if (tkt_packed_is_any(sid)) {
                    in->ty = TKT_TIR_PACKED_ARRAY;
                    in->struct_id = sid;
                    in->packed_op = tkt_packed_is_zero_based(sid) ? TKT_PACKED_NEW0 : TKT_PACKED_NEW;
                    res = rv_packed_arr(sid);
                } else {
                    int16_t csid = (!p->has_try) ? find_class_by_line(m, in->line, 0) : -1;
                    if (csid >= 0 && !struct_is_boxed(pa, csid))
                        res = rv_class_table(csid);
                    else
                        res = rv_ty(TKT_TIR_TABLE);
                }
                writes_a = 1;
                break;
            }
            case TKT_TIROP_TCLONE: {
                int sidx = find_synth_site_for_inst(pa, gidx);
                int16_t tsid = find_synth_tclone_sid(pa, gidx);
                if (tsid >= 0 && !struct_is_boxed(pa, tsid)) {
                    in->ty = TKT_TIR_STRUCT;
                    in->struct_id = tsid;
                    res = rv_struct(tsid);
                } else if (sidx >= 0 && !pa->synth_recs[sidx].is_tset &&
                    gidx > pa->synth_recs[sidx].tnew_inst && gidx < pa->synth_recs[sidx].tfill_inst &&
                    a > pa->synth_recs[sidx].arr_reg &&
                    a <= (uint8_t)(pa->synth_recs[sidx].arr_reg + pa->synth_recs[sidx].count) &&
                    !struct_is_boxed(pa, pa->synth_recs[sidx].sid)) {
                    int16_t sid = pa->synth_recs[sidx].sid;
                    in->ty = TKT_TIR_STRUCT;
                    in->struct_id = sid;
                    res = rv_struct(sid);
                } else {
                    res = rv_ty(TKT_TIR_TABLE);
                }
                writes_a = 1;
                break;
            }
            case TKT_TIROP_TCLONER:
                res = rv_ty(TKT_TIR_TABLE);
                writes_a = 1;
                break;
            case TKT_TIROP_TOBJ: {
                int16_t sid = -1;
                in->copy_sid = resolve_value_struct(m, p, in, st[in->b]);
                if (in->copy_sid >= 64)
                    in->copy_sid = -1;
                if (st[in->b].kind == RV_CLASS_TABLE && st[in->b].id >= 0 &&
                    (uint32_t)st[in->b].id < m->nstructs &&
                    m->structs[st[in->b].id].is_flat_class &&
                    !p->has_try && !pa->upref_reg[a] && !struct_is_boxed(pa, (int16_t)st[in->b].id)) {
                    const tkt_TirStruct *ts = &m->structs[st[in->b].id];
                    const tkt_TirConst *kc = &p->consts[in->imm];
                    int tmpl_ok = (kc->kind == TKT_TIR_KTEMPLATE && !ts->runs_defaults);
                    uint32_t ti;
                    for (ti = 0; tmpl_ok && ti < kc->u.tmpl.nfields; ti++) {
                        const tkt_TirString *ks = &m->strings[kc->u.tmpl.fields[ti].key_str];
                        int16_t fi = find_struct_field(ts, ks->data, ks->len);
                        uint8_t kty = simple_const_scalar_ty(&kc->u.tmpl.fields[ti].val);
                        if (fi < 0 || (kty != TKT_TIR_NIL && kty != ts->fields[fi].ty))
                            tmpl_ok = 0;
                    }
                    if (tmpl_ok) {
                        sid = (int16_t)st[in->b].id;
                        in->struct_id = sid;
                        in->ty = TKT_TIR_STRUCT;
                        res = rv_struct(sid);
                    } else {
                        mark_boxed_struct(pa, rv_struct(st[in->b].id), in->line, in->op);
                        res = rv_ty(TKT_TIR_TABLE);
                    }
                } else {
                    int16_t sub_csid = (!p->has_try && st[in->b].kind != RV_CLASS_TABLE)
                                       ? find_class_by_line(m, in->line, 1) : -1;
                    if (sub_csid >= 0 && !struct_is_boxed(pa, sub_csid)) {
                        res = rv_class_table(sub_csid);
                    } else {
                        sid = (!p->has_try && !pa->upref_reg[a]) ? resolve_value_struct(m, p, in, st[in->b]) : -1;
                        if (sid >= 0)
                            in->struct_id = sid;
                        if (sid >= 0 && m->structs[sid].runs_defaults)
                            mark_boxed_struct(pa, rv_struct(sid), in->line, in->op); /* __fill runs them */
                        if (sid >= 0 && !struct_is_boxed(pa, sid)) {
                            in->ty = TKT_TIR_STRUCT;
                            res = rv_struct(sid);
                        } else if (sid < 0 && in->b != 0) {
                            /* Possibly the type table a declaration creates. */
                            int16_t dsid = find_value_struct_by_line(m, in->line);
                            res = (dsid >= 0 && !tmpl_matches_type(m, &p->consts[in->imm], dsid))
                                      ? rv_type_table(dsid) : rv_ty(TKT_TIR_TABLE);
                        } else {
                            res = rv_ty(TKT_TIR_TABLE);
                        }
                    }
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
                            if (is_struct_rv(srcv) || srcv.kind == RV_STALE_PTR) {
                                /* The closure holds the heap object, not a C struct. */
                                mark_boxed_struct(pa, srcv, in->line, in->op);
                                srcv = rv_any();
                            }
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
                mark_boxed_struct(pa, st[in->b], in->line, in->op);
                mark_boxed_struct(pa, st[in->c], in->line, in->op);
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
                mark_boxed_struct(pa, st[in->b], in->line, in->op);
                res = arith_result(in->op, st[in->b], kv);
                if (res.kind == RV_TY)
                    in->ty = res.ty;
                writes_a = 1;
                break;
            }
            case TKT_TIROP_RSUBK:
            case TKT_TIROP_RDIVK: {
                RegVal kv = rv_ty(const_to_tir_ty(&p->consts[in->c]));
                mark_boxed_struct(pa, st[in->b], in->line, in->op);
                res = arith_result(in->op, kv, st[in->b]);
                if (res.kind == RV_TY)
                    in->ty = res.ty;
                writes_a = 1;
                break;
            }
            case TKT_TIROP_NEG:
                mark_boxed_struct(pa, st[in->b], in->line, in->op);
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
                if (st[in->b].kind == RV_PACKED_ARR &&
                    (tkt_packed_is_valid(st[in->b].id) || tkt_packed_is_strarr(st[in->b].id))) {
                    in->ty = TKT_TIR_DOUBLE;
                    in->struct_id = (int16_t)st[in->b].id;
                    in->packed_op = TKT_PACKED_COUNT;
                    res = rv_ty(TKT_TIR_DOUBLE);
                } else {
                    mark_boxed_struct(pa, st[in->b], in->line, in->op);
                    /* __len metamethod may return any type; keep boxed unless proven. */
                    res = rv_any();
                }
                writes_a = 1;
                break;
            case TKT_TIROP_CAT:
            case TKT_TIROP_ICAT:
                for (r = in->b; r <= in->c && r < p->maxregs; r++)
                    mark_boxed_struct(pa, st[r], in->line, in->op);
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
                if (in->nil_read == TKT_TIR_NIL_VALUE && st[in->b].kind == RV_PACKED_ARR &&
                    (st[in->b].id >= 0 || tkt_packed_is_scalar(st[in->b].id))) {
                    res = rv_any();
                } else if (st[in->b].kind == RV_PACKED_ARR && st[in->b].id >= 0 &&
                    !struct_is_boxed(pa, (int16_t)st[in->b].id) &&
                    st[in->c].kind == RV_TY && st[in->c].ty == TKT_TIR_DOUBLE) {
                    in->ty = TKT_TIR_STRUCT;
                    in->struct_id = (int16_t)st[in->b].id;
                    in->struct_is_ptr = 1;
                    res = rv_struct_ptr(st[in->b].id);
                } else if (st[in->b].kind == RV_PACKED_ARR && tkt_packed_is_scalar(st[in->b].id) &&
                           ((st[in->c].kind == RV_TY && (st[in->c].ty == TKT_TIR_DOUBLE || st[in->c].ty == TKT_TIR_INT)) ||
                            (!use_fast_params && st[in->c].kind == RV_ANY))) {
                    uint8_t ety = tkt_packed_is_int(st[in->b].id) ? TKT_TIR_INT : TKT_TIR_DOUBLE;
                    in->ty = ety;
                    in->struct_id = (int16_t)st[in->b].id;
                    res = rv_ty(ety);
                } else if (st[in->b].kind == RV_PACKED_ARR && tkt_packed_is_map(st[in->b].id)) {
                    in->ty = TKT_TIR_ANY;
                    in->struct_id = (int16_t)st[in->b].id;
                    res = rv_any();
                } else if (st[in->b].kind == RV_PACKED_ARR && tkt_packed_is_strarr(st[in->b].id)) {
                    in->ty = TKT_TIR_ANY;
                    in->struct_id = TKT_PACKED_SID_STRING;
                    res = rv_any();
                } else {
                    res = rv_any();
                }
                writes_a = 1;
                break;
            case TKT_TIROP_TGETN:
                if (in->nil_read == TKT_TIR_NIL_VALUE && st[in->b].kind == RV_PACKED_ARR &&
                    (st[in->b].id >= 0 || tkt_packed_is_scalar(st[in->b].id))) {
                    res = rv_any();
                } else if (st[in->b].kind == RV_PACKED_ARR && st[in->b].id >= 0 &&
                    !struct_is_boxed(pa, (int16_t)st[in->b].id)) {
                    in->ty = TKT_TIR_STRUCT;
                    in->struct_id = (int16_t)st[in->b].id;
                    in->struct_is_ptr = 1;
                    res = rv_struct_ptr(st[in->b].id);
                } else if (st[in->b].kind == RV_PACKED_ARR && tkt_packed_is_scalar(st[in->b].id)) {
                    uint8_t ety = tkt_packed_is_int(st[in->b].id) ? TKT_TIR_INT : TKT_TIR_DOUBLE;
                    in->ty = ety;
                    in->struct_id = (int16_t)st[in->b].id;
                    res = rv_ty(ety);
                } else if (st[in->b].kind == RV_PACKED_ARR && tkt_packed_is_map(st[in->b].id)) {
                    in->ty = TKT_TIR_ANY;
                    in->struct_id = (int16_t)st[in->b].id;
                    res = rv_any();
                } else if (st[in->b].kind == RV_PACKED_ARR && tkt_packed_is_strarr(st[in->b].id)) {
                    in->ty = TKT_TIR_ANY;
                    in->struct_id = TKT_PACKED_SID_STRING;
                    res = rv_any();
                } else {
                    res = rv_any();
                }
                writes_a = 1;
                break;
            case TKT_TIROP_TSET:
                if (st[in->b].kind == RV_PACKED_ARR && tkt_packed_is_map(st[in->b].id)) {
                    in->struct_id = (int16_t)st[in->b].id;
                    in->ty = (st[in->a].kind == RV_TY && st[in->a].ty == TKT_TIR_NIL) ? TKT_TIR_NIL : TKT_TIR_DOUBLE;
                } else if (st[in->b].kind == RV_PACKED_ARR && tkt_packed_is_strarr(st[in->b].id)) {
                    in->ty = TKT_TIR_STRING;
                    in->struct_id = TKT_PACKED_SID_STRING;
                    in->flags |= TKT_TIR_F_GROW_SET;
                    /* Fuse immediately preceding CAT or literal String(format:) directly into string arena
                       when its result register in->a is dead after this TSET. */
                    if (gidx > blk->first_inst) {
                        tkt_TirInst *prev = &p->insts[gidx - 1u];
                        int dead_after = 1;
                        uint32_t fk;
                        for (fk = gidx + 1u; fk < blk->first_inst + blk->ninsts; fk++) {
                            const tkt_TirInst *nx = &p->insts[fk];
                            if (nx->op == TKT_TIROP_RFORLOOP || nx->op == TKT_TIROP_RFORLOOPX ||
                                nx->op == TKT_TIROP_NFORLOOP || nx->op == TKT_TIROP_JMP)
                                break;
                            if (nx->a == in->a && (nx->op == TKT_TIROP_KNUM || nx->op == TKT_TIROP_KCONST ||
                                                   nx->op == TKT_TIROP_TCLONE || nx->op == TKT_TIROP_TNEW ||
                                                   nx->op == TKT_TIROP_GPATH || nx->op == TKT_TIROP_GGET ||
                                                   nx->op == TKT_TIROP_MOV))
                                break;
                            if (inst_touches_reg(nx, in->a)) {
                                dead_after = 0;
                                break;
                            }
                        }
                        if (dead_after && prev->op == TKT_TIROP_CAT && prev->a == in->a) {
                            prev->packed_op = TKT_PACKED_NOOP;
                            in->packed_op = TKT_PACKED_STR_CAT;
                        } else if (dead_after && prev->op == TKT_TIROP_CALL &&
                                   (prev->flags & TKT_TIR_F_FMT_LIT) && prev->a == in->a) {
                            prev->packed_op = TKT_PACKED_NOOP;
                            in->packed_op = TKT_PACKED_STR_FMT;
                        }
                    }
                } else if (st[in->b].kind == RV_PACKED_ARR && st[in->b].id >= 0 &&
                    ((st[in->c].kind == RV_TY && st[in->c].ty == TKT_TIR_DOUBLE) ||
                     (!use_fast_params && st[in->c].kind == RV_ANY)) &&
                    (st[in->a].kind == RV_STRUCT || st[in->a].kind == RV_STRUCT_PTR) &&
                    st[in->a].id == st[in->b].id) {
                    in->ty = TKT_TIR_STRUCT;
                    in->struct_id = (int16_t)st[in->b].id;
                    in->struct_is_ptr = (st[in->a].kind == RV_STRUCT_PTR) ? 1 : 0;
                    if (find_synth_tset_by_reg(pa, in->b) >= 0 || in->b >= p->nparams ||
                        aot_key_is_append(p, blk->first_inst, gidx))
                        in->flags |= TKT_TIR_F_GROW_SET;
                } else if (st[in->b].kind == RV_PACKED_ARR && tkt_packed_is_scalar(st[in->b].id) &&
                           ((st[in->c].kind == RV_TY && (st[in->c].ty == TKT_TIR_DOUBLE || st[in->c].ty == TKT_TIR_INT)) ||
                            (!use_fast_params && st[in->c].kind == RV_ANY)) &&
                           ((st[in->a].kind == RV_TY && st[in->a].ty == (tkt_packed_is_int(st[in->b].id) ? TKT_TIR_INT : TKT_TIR_DOUBLE)) ||
                            (!use_fast_params && st[in->a].kind == RV_ANY))) {
                    in->ty = tkt_packed_is_int(st[in->b].id) ? TKT_TIR_INT : TKT_TIR_DOUBLE;
                    in->struct_id = (int16_t)st[in->b].id;
                    if (tkt_packed_is_scalar(pa->local_arr_kind[in->b]) || aot_key_is_append(p, blk->first_inst, gidx))
                        in->flags |= TKT_TIR_F_GROW_SET;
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
                } else if (st[in->b].kind == RV_PACKED_ARR && tkt_packed_is_scalar(st[in->b].id) &&
                           st[in->a].kind == RV_TY &&
                           st[in->a].ty == (tkt_packed_is_int(st[in->b].id) ? TKT_TIR_INT : TKT_TIR_DOUBLE)) {
                    in->ty = st[in->a].ty;
                    in->struct_id = (int16_t)st[in->b].id;
                } else {
                    mark_boxed_struct(pa, st[in->a], in->line, in->op);
                }
                break;
            case TKT_TIROP_TFILL: {
                int sidx = find_synth_site_for_inst(pa, gidx);
                if (sidx >= 0 && pa->synth_recs[sidx].tfill_inst == gidx &&
                    !struct_is_boxed(pa, pa->synth_recs[sidx].sid) &&
                    st[in->a].kind == RV_PACKED_ARR && st[in->a].id == pa->synth_recs[sidx].sid) {
                    in->packed_op = TKT_PACKED_TFILL;
                    in->struct_id = pa->synth_recs[sidx].sid;
                    break;
                }
                {
                    uint32_t end = (in->b > 0) ? (uint32_t)a + (uint32_t)in->b : p->maxregs - 1u;
                    for (r = (uint32_t)a + 1u; r <= end && r < p->maxregs; r++)
                        mark_boxed_struct(pa, st[r], in->line, in->op);
                }
                break;
            }
            case TKT_TIROP_USET:
            case TKT_TIROP_GSET:
            case TKT_TIROP_THROW:
                mark_boxed_struct(pa, st[in->a], in->line, in->op);
                break;
            case TKT_TIROP_TGETF: {
                check_not_stale(m, p, pa, st, gidx, in->b);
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
                        if (fld->ty == TKT_TIR_STRUCT && fld->nested_sid >= 0) {
                            int16_t src_r = (st[in->b].kind == RV_STRUCT) ? (int16_t)in->b : st[in->b].src;
                            res = rv_struct_ptr_from(fld->nested_sid, src_r);
                        } else {
                            res = rv_ty(fld->ty);
                        }
                    } else {
                        mark_boxed_struct(pa, st[in->b], in->line, in->op);
                    }
                } else if (st[in->b].kind == RV_CLASS_TABLE && st[in->b].id >= 0 &&
                           (uint32_t)st[in->b].id < m->nstructs &&
                           p->consts[in->imm].kind == TKT_TIR_KSTRING) {
                    const tkt_TirStruct *ts = &m->structs[st[in->b].id];
                    const tkt_TirString *fs = &m->strings[p->consts[in->imm].u.str_idx];
                    int32_t mpid = find_struct_method(ts, fs->data, fs->len);
                    if (mpid >= 0) {
                        in->direct_proto = mpid;
                        in->struct_id = (int16_t)st[in->b].id;
                        res = rv_proto(mpid);
                    } else {
                        mark_boxed_struct(pa, rv_struct(st[in->b].id), in->line, in->op);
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
                        } else if ((fs->len == 2 && memcmp(fs->data, "pi", 2) == 0) ||
                                   (fs->len == 1 && fs->data[0] == 'e') ||
                                   (fs->len == 3 && memcmp(fs->data, "tau", 3) == 0) ||
                                   (fs->len == 3 && memcmp(fs->data, "inf", 3) == 0)) {
                            in->ty = TKT_TIR_DOUBLE;
                            res = rv_ty(TKT_TIR_DOUBLE);
                        }
                    }
                } else if (p->consts[in->imm].kind == TKT_TIR_KSTRING &&
                           m->strings[p->consts[in->imm].u.str_idx].len == 6 &&
                           memcmp(m->strings[p->consts[in->imm].u.str_idx].data, "__fill", 6) == 0) {
                    in->packed_op = TKT_PACKED_NOOP;
                    res = rv_packed_method(TKT_PACKED_NOOP, -1);
                }
                writes_a = 1;
                break;
            }
            case TKT_TIROP_TSETF:
                in->copy_sid = -1;
                if (in->a == in->b && p->consts[in->imm].kind == TKT_TIR_KSTRING &&
                    m->strings[p->consts[in->imm].u.str_idx].len == 7 &&
                    memcmp(m->strings[p->consts[in->imm].u.str_idx].data, "__index", 7) == 0) {
                    /* A type table under construction. */
                    in->copy_sid = find_value_struct_by_line(m, in->line);
                    if (in->copy_sid >= 64)
                        in->copy_sid = -1;
                    if (in->copy_sid >= 0 && st[in->b].kind == RV_TY && st[in->b].ty == TKT_TIR_TABLE &&
                        !pa->upref_reg[in->b])
                        st[in->b] = rv_type_table(in->copy_sid);
                }
                check_not_stale(m, p, pa, st, gidx, in->b);
                check_not_stale(m, p, pa, st, gidx, in->a);
                if (st[in->b].kind == RV_CLASS_TABLE && st[in->b].id >= 0 &&
                    (uint32_t)st[in->b].id < m->nstructs &&
                    p->consts[in->imm].kind == TKT_TIR_KSTRING) {
                    const tkt_TirStruct *ts = &m->structs[st[in->b].id];
                    const tkt_TirString *fs = &m->strings[p->consts[in->imm].u.str_idx];
                    int setup_ok = 0;
                    if ((fs->len == 7 && memcmp(fs->data, "__index", 7) == 0) ||
                        (fs->len == 7 && memcmp(fs->data, "__super", 7) == 0)) {
                        setup_ok = 1;
                    } else if (st[in->a].kind == RV_PROTO &&
                               st[in->a].id == find_struct_method(ts, fs->data, fs->len)) {
                        setup_ok = 1;
                    }
                    if (!setup_ok)
                        mark_boxed_struct(pa, rv_struct(st[in->b].id), in->line, in->op);
                    break;
                }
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
                            /* Assigning an aliased class reference into a nested field requires heap identity. */
                            if (val_ok && fld->nested_sid >= 0 && (uint32_t)fld->nested_sid < m->nstructs &&
                                m->structs[fld->nested_sid].is_flat_class && st[in->a].kind == RV_STRUCT_PTR)
                                val_ok = 0;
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
                check_not_stale(m, p, pa, st, gidx, in->b);
                if (st[in->b].kind == RV_PACKED_ARR &&
                    (tkt_packed_is_valid(st[in->b].id) || tkt_packed_is_strarr(st[in->b].id)) &&
                    p->consts[in->imm].kind == TKT_TIR_KSTRING) {
                    const tkt_TirString *ms = &m->strings[p->consts[in->imm].u.str_idx];
                    int boxed_elem = (st[in->b].id >= 0) ? struct_is_boxed(pa, (int16_t)st[in->b].id) : 0;
                    uint8_t pop = TKT_PACKED_NONE;
                    if (tkt_packed_is_strarr(st[in->b].id)) {
                        if (ms->len == 6 && memcmp(ms->data, "joined", 6) == 0) pop = TKT_PACKED_STR_JOINED;
                        else if (ms->len == 4 && memcmp(ms->data, "sort", 4) == 0) pop = TKT_PACKED_SORT;
                    } else if (!boxed_elem && ms->len == 6 && memcmp(ms->data, "append", 6) == 0) pop = TKT_PACKED_APPEND;
                    else if (ms->len == 5 && memcmp(ms->data, "count", 5) == 0) pop = TKT_PACKED_COUNT;
                    else if (ms->len == 9 && memcmp(ms->data, "removeAll", 9) == 0) pop = TKT_PACKED_CLEAR;
                    else if (!boxed_elem && ms->len == 10 && memcmp(ms->data, "removeLast", 10) == 0) pop = TKT_PACKED_POPLAST;
                    else if (ms->len == 4 && memcmp(ms->data, "sort", 4) == 0) {
                        if (tkt_packed_is_scalar(st[in->b].id) && !tkt_packed_is_zero_based(st[in->b].id))
                            pop = TKT_PACKED_SORT;
                        else if (st[in->b].id >= 0 && !boxed_elem)
                            pop = TKT_PACKED_SORT_BY;
                    }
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
                        int16_t src_r = (st[in->b].kind == RV_STRUCT) ? (int16_t)in->b : st[in->b].src;
                        int32_t bsid = st[in->b].id;
                        in->direct_proto = mpid;
                        in->struct_id = (int16_t)bsid;
                        in->struct_is_ptr = (st[in->b].kind == RV_STRUCT_PTR) ? 1 : 0;
                        st[a] = rv_proto(mpid);
                        if ((uint32_t)a + 1 < p->maxregs) {
                            st[a + 1] = rv_struct_ptr_from(bsid, src_r);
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
                if (st[a].kind == RV_PACKED_ARR && tkt_packed_is_scalar(st[a].id) &&
                    !tkt_packed_is_zero_based(st[a].id)) {
                    uint8_t ety = tkt_packed_is_int(st[a].id) ? TKT_TIR_INT : TKT_TIR_DOUBLE;
                    in->packed_op = TKT_PACKED_AFOR;
                    in->struct_id = (int16_t)st[a].id;
                    in->ty = ety;
                    if (in->extra) {
                        if ((uint32_t)a + 3 < p->maxregs) { st[a + 3] = rv_ty(TKT_TIR_DOUBLE); record_def(pa, (uint8_t)(a + 3), st[a + 3]); }
                        if ((uint32_t)a + 4 < p->maxregs) { st[a + 4] = rv_ty(ety); record_def(pa, (uint8_t)(a + 4), st[a + 4]); }
                    } else {
                        if ((uint32_t)a + 3 < p->maxregs) { st[a + 3] = rv_ty(ety); record_def(pa, (uint8_t)(a + 3), st[a + 3]); }
                    }
                    break;
                }
                for (r = a; r < (uint32_t)a + 5 && r < p->maxregs; r++) {
                    st[r] = rv_any();
                    pa->tainted_reg[r] = 1;
                    record_def(pa, (uint8_t)r, rv_any());
                }
                break;
            case TKT_TIROP_GFORPREP:
                if (st[a].kind == RV_PACKED_ARR && tkt_packed_is_scalar(st[a].id) &&
                    !tkt_packed_is_zero_based(st[a].id)) {
                    uint8_t ety = tkt_packed_is_int(st[a].id) ? TKT_TIR_INT : TKT_TIR_DOUBLE;
                    in->packed_op = TKT_PACKED_AFOR;
                    in->struct_id = (int16_t)st[a].id;
                    in->ty = ety;
                    if ((uint32_t)a + 3 < p->maxregs) { st[a + 3] = rv_ty(TKT_TIR_DOUBLE); record_def(pa, (uint8_t)(a + 3), st[a + 3]); }
                    if ((uint32_t)a + 4 < p->maxregs) { st[a + 4] = rv_ty(ety); record_def(pa, (uint8_t)(a + 4), st[a + 4]); }
                    break;
                }
                if (st[a].kind == RV_PACKED_ARR && tkt_packed_is_map(st[a].id)) {
                    uint8_t kty = tkt_packed_is_strmap(st[a].id) ? TKT_TIR_STRING : TKT_TIR_DOUBLE;
                    in->packed_op = TKT_PACKED_AFOR;
                    in->struct_id = (int16_t)st[a].id;
                    in->ty = TKT_TIR_DOUBLE;
                    if ((uint32_t)a + 3 < p->maxregs) { st[a + 3] = rv_ty(kty); record_def(pa, (uint8_t)(a + 3), st[a + 3]); }
                    if ((uint32_t)a + 4 < p->maxregs) { st[a + 4] = rv_ty(TKT_TIR_DOUBLE); record_def(pa, (uint8_t)(a + 4), st[a + 4]); }
                    break;
                }
                for (r = a; r < (uint32_t)a + 5 && r < p->maxregs; r++) {
                    st[r] = rv_any();
                    pa->tainted_reg[r] = 1;
                    record_def(pa, (uint8_t)r, rv_any());
                }
                break;
            case TKT_TIROP_AFORLOOP:
                if (st[a].kind == RV_PACKED_ARR && tkt_packed_is_scalar(st[a].id) &&
                    !tkt_packed_is_zero_based(st[a].id)) {
                    uint8_t ety = tkt_packed_is_int(st[a].id) ? TKT_TIR_INT : TKT_TIR_DOUBLE;
                    in->packed_op = TKT_PACKED_AFOR;
                    in->struct_id = (int16_t)st[a].id;
                    in->ty = ety;
                    if (in->extra) {
                        if ((uint32_t)a + 3 < p->maxregs) { st[a + 3] = rv_ty(TKT_TIR_DOUBLE); record_def(pa, (uint8_t)(a + 3), st[a + 3]); }
                        if ((uint32_t)a + 4 < p->maxregs) { st[a + 4] = rv_ty(ety); record_def(pa, (uint8_t)(a + 4), st[a + 4]); }
                    } else {
                        if ((uint32_t)a + 3 < p->maxregs) { st[a + 3] = rv_ty(ety); record_def(pa, (uint8_t)(a + 3), st[a + 3]); }
                    }
                    break;
                }
                for (r = (uint32_t)a + 3; r < (uint32_t)a + 5 && r < p->maxregs; r++) {
                    st[r] = rv_any();
                    pa->tainted_reg[r] = 1;
                    record_def(pa, (uint8_t)r, rv_any());
                }
                break;
            case TKT_TIROP_GFORLOOP:
                if (st[a].kind == RV_PACKED_ARR && tkt_packed_is_scalar(st[a].id) &&
                    !tkt_packed_is_zero_based(st[a].id)) {
                    uint8_t ety = tkt_packed_is_int(st[a].id) ? TKT_TIR_INT : TKT_TIR_DOUBLE;
                    in->packed_op = TKT_PACKED_AFOR;
                    in->struct_id = (int16_t)st[a].id;
                    in->ty = ety;
                    if ((uint32_t)a + 3 < p->maxregs) { st[a + 3] = rv_ty(TKT_TIR_DOUBLE); record_def(pa, (uint8_t)(a + 3), st[a + 3]); }
                    if ((uint32_t)a + 4 < p->maxregs) { st[a + 4] = rv_ty(ety); record_def(pa, (uint8_t)(a + 4), st[a + 4]); }
                    break;
                }
                if (st[a].kind == RV_PACKED_ARR && tkt_packed_is_map(st[a].id)) {
                    uint8_t kty = tkt_packed_is_strmap(st[a].id) ? TKT_TIR_STRING : TKT_TIR_DOUBLE;
                    in->packed_op = TKT_PACKED_AFOR;
                    in->struct_id = (int16_t)st[a].id;
                    in->ty = TKT_TIR_DOUBLE;
                    if ((uint32_t)a + 3 < p->maxregs) { st[a + 3] = rv_ty(kty); record_def(pa, (uint8_t)(a + 3), st[a + 3]); }
                    if ((uint32_t)a + 4 < p->maxregs) { st[a + 4] = rv_ty(TKT_TIR_DOUBLE); record_def(pa, (uint8_t)(a + 4), st[a + 4]); }
                    break;
                }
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

                /* Record intra-module call-site argument types for unannotated/Any parameter propagation. */
                if (in->b > 0 && lidx < 0 && callee.kind == RV_PROTO &&
                    callee.id >= 0 && (uint32_t)callee.id < m->nprotos) {
                    const tkt_TirProto *tp = &m->protos[callee.id];
                    uint8_t nargs = (uint8_t)(in->b - 1u);
                    if (nargs == tp->nparams && nargs <= 16) {
                        ProtoAnalysis *cpa = &all_pa[callee.id];
                        uint8_t k;
                        if (!cpa->has_call_args) {
                            for (k = 0; k < nargs; k++)
                                cpa->call_args[k] = st[a + 1 + k];
                            cpa->has_call_args = 1;
                        } else {
                            for (k = 0; k < nargs; k++)
                                cpa->call_args[k] = rv_join(cpa->call_args[k], st[a + 1 + k]);
                        }
                    }
                }

                /* Recognize `Array(repeating: val, count: n)` for scalar Double/Int packed arrays. */
                if (callee.kind == RV_ARRAY_CTOR && in->b == 3 && in->c == 2 && lidx >= 0 &&
                    (uint32_t)lidx < p->ncall_labels && !pa->filled_arr_bad[a] && !p->has_try) {
                    const tkt_TirCallLabel *clb = &p->call_labels[lidx];
                    if (!clb->has_recv && clb->nlabels == 2 &&
                        clb->labels[0] > 0 && clb->labels[1] > 0 &&
                        clb->labels[0] - 1 < m->nstrings && clb->labels[1] - 1 < m->nstrings) {
                        const tkt_TirString *l0 = &m->strings[clb->labels[0] - 1];
                        const tkt_TirString *l1 = &m->strings[clb->labels[1] - 1];
                        if (l0->len == 9 && memcmp(l0->data, "repeating", 9) == 0 &&
                            l1->len == 5 && memcmp(l1->data, "count", 5) == 0 &&
                            st[a + 1].kind == RV_TY &&
                            (st[a + 1].ty == TKT_TIR_DOUBLE || st[a + 1].ty == TKT_TIR_INT) &&
                            st[a + 2].kind == RV_TY &&
                            (st[a + 2].ty == TKT_TIR_DOUBLE || st[a + 2].ty == TKT_TIR_INT)) {
                            int16_t sid = (st[a + 1].ty == TKT_TIR_INT) ? TKT_PACKED_SID_INT : TKT_PACKED_SID_DOUBLE;
                            in->packed_op = TKT_PACKED_FILLED;
                            in->struct_id = sid;
                            in->ty = TKT_TIR_PACKED_ARRAY;
                            st[a] = rv_packed_arr(sid);
                            record_def(pa, a, st[a]);
                            resolved = 1;
                        }
                    }
                }

                /* Also resolve b == 0 (multret arg feed from immediately preceding 1-ret direct CALL). */
                uint8_t eff_nargs = 0;
                int has_eff_nargs = 0;
                if (in->b > 0) {
                    eff_nargs = (uint8_t)(in->b - 1u);
                    has_eff_nargs = 1;
                } else if (ii > 0) {
                    const tkt_TirInst *prev = &p->insts[gidx - 1u];
                    if (prev->op == TKT_TIROP_CALL && prev->c == 0 && prev->direct_proto >= 0 &&
                        (uint32_t)prev->direct_proto < m->nprotos &&
                        m->protos[prev->direct_proto].nrets == 1 && prev->a > a) {
                        eff_nargs = (uint8_t)(prev->a - a);
                        has_eff_nargs = 1;
                    }
                }
                if (has_eff_nargs) {
                    for (r = (uint32_t)a + 1u; r <= (uint32_t)a + (uint32_t)eff_nargs && r < p->maxregs; r++)
                        check_not_stale(m, p, pa, st, gidx, r);
                }

                if (!resolved && has_eff_nargs) {
                    uint8_t nargs = eff_nargs;
                    uint8_t nres = (in->c > 0) ? (uint8_t)(in->c - 1u) : 0u;

                    if (callee.kind == RV_PROTO && callee.id >= 0 && (uint32_t)callee.id < m->nprotos &&
                        (lidx < 0 || ((uint32_t)lidx < p->ncall_labels &&
                                      call_labels_in_order(m, &m->protos[callee.id], &p->call_labels[lidx], nargs)))) {
                        const tkt_TirProto *tp = &m->protos[callee.id];
                        int self_tentative = (use_fast_params && (uint32_t)callee.id == p->id &&
                                              !(tp->flags & TKT_TIR_PF_VARARG) && !tp->has_try &&
                                              tp->nparams <= 8 && tp->nrets <= 1 &&
                                              (tp->nrets == 0 || is_fast_ret_ty(tp->ret_ty)));
                        int next_is_tfill0 = (in->c == 0 && gidx + 1u < p->ninsts &&
                                              p->insts[gidx + 1u].op == TKT_TIROP_TFILL &&
                                              p->insts[gidx + 1u].c == 0 &&
                                              p->insts[gidx + 1u].a < a);
                        int c_ok = (in->c > 0) ? (nres <= 1 && tp->nrets <= 1)
                                               : (tp->nrets <= 1 && (!use_fast_params || (tp->nrets == 1 && next_is_tfill0)));
                        int uvs_ok = 1;
                        if (tp->nfast_uvs > 0 && (uint32_t)callee.id != p->id) {
                            if (!is_direct_child(p, tp->id)) {
                                uvs_ok = 0;
                            } else {
                                uint8_t fi;
                                for (fi = 0; fi < tp->nfast_uvs; fi++) {
                                    uint8_t u = tp->fast_uv_idx[fi];
                                    uint8_t cap_r = tp->upvals[u].idx;
                                    if (u >= tp->nupvals || tp->upvals[u].kind != TKT_TIR_UPVAL ||
                                        st[cap_r].kind != RV_PACKED_ARR || st[cap_r].id != tp->fast_uv_sid[fi] ||
                                        pa->pa_defs[cap_r] != tp->fast_uv_sid[fi]) {
                                        uvs_ok = 0;
                                        break;
                                    }
                                }
                            }
                        }
                        if ((tp->has_fast_abi || self_tentative) && nargs == tp->nparams && c_ok && uvs_ok) {
                            int args_ok = !(tp->nrets == 1 && tp->ret_ty == TKT_TIR_STRUCT &&
                                            struct_in_heap(p, pa, tp->ret_struct));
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
                                    if (!((av.kind == RV_STRUCT || av.kind == RV_STRUCT_PTR) &&
                                          av.id >= 0 &&
                                          (m->structs[av.id].is_value || !struct_is_boxed(pa, (int16_t)av.id)) &&
                                          (av.id == tp->param_struct[k] || is_ancestor(m, tp->param_struct[k], (int16_t)av.id)))) {
                                        args_ok = 0;
                                        break;
                                    }
                                    if (av.kind == RV_STRUCT_PTR)
                                        arg_ptr_mask |= (uint8_t)(1u << k);
                                } else if (is_tkval_ty(tp->param_ty[k])) {
                                    if (av.kind == RV_STRUCT || av.kind == RV_STRUCT_PTR || av.kind == RV_STALE_PTR) {
                                        args_ok = 0;
                                        break;
                                    }
                                    if (use_fast_params && av.kind != RV_ANY && !(av.kind == RV_TY && av.ty == TKT_TIR_TABLE)) {
                                        args_ok = 0;
                                        break;
                                    }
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
                                if (in->c == 0 && !next_is_tfill0) {
                                    pa->tainted_reg[a] = 1;
                                    st[a] = (tp->nrets == 1 && tp->ret_ty == TKT_TIR_TABLE) ? rv_ty(TKT_TIR_TABLE) : rv_any();
                                    record_def(pa, a, st[a]);
                                } else if (nres == 1 || next_is_tfill0) {
                                    if (tp->nrets == 1 && tp->ret_ty == TKT_TIR_STRUCT && tp->ret_struct >= 0) {
                                        invalidate_ptrs_to(m, st, p->maxregs, a, tp->ret_struct);
                                        st[a] = rv_struct(tp->ret_struct);
                                    } else if (tp->nrets == 1 && tp->ret_ty == TKT_TIR_TABLE)
                                        st[a] = rv_ty(TKT_TIR_TABLE);
                                    else if (tp->nrets == 1 && tp->ret_ty == TKT_TIR_ANY)
                                        st[a] = rv_any();
                                    else
                                        st[a] = rv_ty(tp->nrets == 1 ? tp->ret_ty : TKT_TIR_NIL);
                                    record_def(pa, a, st[a]);
                                }
                            }
                        }
                    } else if (in->b > 0 && lidx < 0 && in->c > 0 && callee.kind == RV_PACKED_METHOD && callee.ty == TKT_PACKED_NOOP &&
                               nargs >= 1 && nres == 0 &&
                               (st[a + 1].kind == RV_STRUCT || st[a + 1].kind == RV_STRUCT_PTR)) {
                        /* Compiler-generated __fill(self, false) on stack struct: already initialized by tka_init_sN(). */
                        in->packed_op = TKT_PACKED_NOOP;
                        in->struct_id = (int16_t)st[a + 1].id;
                        resolved = 1;
                    } else if (in->b > 0 && in->c > 0 && callee.kind == RV_PACKED_METHOD &&
                               tkt_packed_is_strarr(callee.id)) {
                        uint8_t pop = callee.ty;
                        if (pop == TKT_PACKED_SORT && lidx < 0 && nargs == 1 && nres == 0) {
                            in->packed_op = TKT_PACKED_SORT;
                            in->struct_id = TKT_PACKED_SID_STRING;
                            resolved = 1;
                        } else if (pop == TKT_PACKED_STR_JOINED && nres <= 1 && (nargs == 1 || nargs == 2)) {
                            int lbl_ok = (lidx < 0);
                            if (lidx >= 0 && nargs == 2 && (uint32_t)lidx < p->ncall_labels) {
                                const tkt_TirCallLabel *ld = &p->call_labels[lidx];
                                if (ld->has_recv && ld->nlabels == 1 && ld->labels[0] > 0 &&
                                    m->strings[ld->labels[0] - 1u].len == 9 &&
                                    memcmp(m->strings[ld->labels[0] - 1u].data, "separator", 9) == 0)
                                    lbl_ok = 1;
                            }
                            if (lbl_ok) {
                                in->packed_op = TKT_PACKED_STR_JOINED;
                                in->struct_id = TKT_PACKED_SID_STRING;
                                in->ty = TKT_TIR_STRING;
                                resolved = 1;
                                if (nres == 1) {
                                    st[a] = rv_ty(TKT_TIR_STRING);
                                    record_def(pa, a, st[a]);
                                }
                            }
                        }
                    } else if (in->b > 0 && lidx < 0 && in->c == 2 && callee.kind == RV_STR_FORMAT &&
                               nargs >= 2 && st[a + 1].kind == RV_KSTR && st[a + 1].id >= 0) {
                        const tkt_TirString *fs = &m->strings[st[a + 1].id];
                        uint32_t exp_args = 0;
                        if (check_simple_fmt_lit(fs->data, fs->len, &exp_args) && exp_args + 1u == nargs) {
                            in->flags |= TKT_TIR_F_FMT_LIT;
                            in->imm = st[a + 1].id; /* string index in m->strings[] */
                            in->ty = TKT_TIR_STRING;
                            st[a] = rv_ty(TKT_TIR_STRING);
                            record_def(pa, a, st[a]);
                            resolved = 1;
                        }
                    } else if (in->b > 0 && in->c > 0 && callee.kind == RV_PACKED_METHOD && tkt_packed_is_valid(callee.id)) {
                        uint8_t pop = callee.ty;
                        int16_t sid = (int16_t)callee.id;
                        if (pop == TKT_PACKED_SORT_BY && nargs == 2 && nres == 0 && sid >= 0 && !struct_is_boxed(pa, sid)) {
                            int lbl_ok = (lidx < 0);
                            if (lidx >= 0 && (uint32_t)lidx < p->ncall_labels) {
                                const tkt_TirCallLabel *ld = &p->call_labels[lidx];
                                if (ld->has_recv && ld->nlabels == 1 && ld->labels[0] > 0 &&
                                    m->strings[ld->labels[0] - 1u].len == 2 &&
                                    memcmp(m->strings[ld->labels[0] - 1u].data, "by", 2) == 0)
                                    lbl_ok = 1;
                            }
                            if (lbl_ok && st[a + 2].kind == RV_PROTO && st[a + 2].id >= 0 &&
                                (uint32_t)st[a + 2].id < m->nprotos) {
                                int32_t cpid = st[a + 2].id;
                                const tkt_TirProto *tp = &m->protos[cpid];
                                if (tp->nparams == 2 && tp->nupvals == 0 && !(tp->flags & TKT_TIR_PF_VARARG) && !tp->has_try) {
                                    ProtoAnalysis *cpa = &all_pa[cpid];
                                    RegVal ptr_arg = rv_struct_ptr(sid);
                                    if (!cpa->has_call_args) {
                                        cpa->call_args[0] = ptr_arg;
                                        cpa->call_args[1] = ptr_arg;
                                        cpa->has_call_args = 1;
                                    } else {
                                        cpa->call_args[0] = rv_join(cpa->call_args[0], ptr_arg);
                                        cpa->call_args[1] = rv_join(cpa->call_args[1], ptr_arg);
                                    }
                                    if (tp->has_fast_abi && !tp->fast_needs_L && tp->nrets == 1 &&
                                        tp->ret_ty == TKT_TIR_BOOL &&
                                        tp->param_ty[0] == TKT_TIR_STRUCT && tp->param_ty[1] == TKT_TIR_STRUCT &&
                                        tp->param_struct[0] == sid && tp->param_struct[1] == sid) {
                                        in->packed_op = TKT_PACKED_SORT_BY;
                                        in->struct_id = sid;
                                        in->direct_proto = cpid;
                                        resolved = 1;
                                    } else if (pa->cur_pass >= 4) {
                                        mark_boxed_struct(pa, rv_struct(sid), in->line, in->op);
                                    }
                                } else {
                                    mark_boxed_struct(pa, rv_struct(sid), in->line, in->op);
                                }
                            } else {
                                mark_boxed_struct(pa, rv_struct(sid), in->line, in->op);
                            }
                        } else if (lidx < 0 && pop == TKT_PACKED_SORT && nargs == 1 && nres == 0 &&
                                   tkt_packed_is_scalar(sid) && !tkt_packed_is_zero_based(sid)) {
                            in->packed_op = TKT_PACKED_SORT;
                            in->struct_id = sid;
                            resolved = 1;
                        } else if (lidx < 0 && pop == TKT_PACKED_APPEND && nargs == 2 && nres == 0 && sid >= 0 &&
                            (st[a + 2].kind == RV_STRUCT || st[a + 2].kind == RV_STRUCT_PTR) &&
                            st[a + 2].id == sid) {
                            in->packed_op = TKT_PACKED_APPEND;
                            in->struct_id = sid;
                            in->struct_is_ptr = (st[a + 2].kind == RV_STRUCT_PTR) ? 1 : 0;
                            resolved = 1;
                        } else if (lidx < 0 && pop == TKT_PACKED_APPEND && nargs == 2 && nres == 0 && tkt_packed_is_scalar(sid) &&
                                   st[a + 2].kind == RV_TY &&
                                   st[a + 2].ty == (tkt_packed_is_int(sid) ? TKT_TIR_INT : TKT_TIR_DOUBLE)) {
                            in->packed_op = TKT_PACKED_APPEND;
                            in->struct_id = sid;
                            in->ty = st[a + 2].ty;
                            resolved = 1;
                        } else if (lidx < 0 && pop == TKT_PACKED_COUNT && nargs == 1 && nres <= 1) {
                            in->packed_op = TKT_PACKED_COUNT;
                            in->struct_id = sid;
                            in->ty = TKT_TIR_DOUBLE;
                            resolved = 1;
                            if (nres == 1) {
                                st[a] = rv_ty(TKT_TIR_DOUBLE);
                                record_def(pa, a, st[a]);
                            }
                        } else if (lidx < 0 && pop == TKT_PACKED_CLEAR && nargs == 1 && nres == 0) {
                            in->packed_op = TKT_PACKED_CLEAR;
                            in->struct_id = sid;
                            resolved = 1;
                        } else if (lidx < 0 && pop == TKT_PACKED_POPLAST && nargs == 1 && nres <= 1) {
                            in->packed_op = TKT_PACKED_POPLAST;
                            in->struct_id = sid;
                            if (sid >= 0) {
                                in->ty = TKT_TIR_STRUCT;
                                resolved = 1;
                                if (nres == 1) {
                                    st[a] = rv_struct(sid);
                                    record_def(pa, a, st[a]);
                                }
                            } else {
                                uint8_t ety = tkt_packed_is_int(sid) ? TKT_TIR_INT : TKT_TIR_DOUBLE;
                                in->ty = ety;
                                resolved = 1;
                                if (nres == 1) {
                                    st[a] = rv_ty(ety);
                                    record_def(pa, a, st[a]);
                                }
                            }
                        }
                    } else if (in->b > 0 && lidx < 0 && callee.kind == RV_EXTERN && callee.id >= 0 && (uint32_t)callee.id < m->nexterns) {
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
                    } else if (in->b > 0 && lidx < 0 && callee.kind == RV_REQUIRE && nargs == 1 && nres == 1 &&
                               st[a + 1].kind == RV_KSTR && st[a + 1].id >= 0) {
                        /* `import Mod` compiles to `require("Mod")`: keep dynamic CALL
                           so the module initializes normally, but tag result as RV_MODULE. */
                        st[a] = rv_module(st[a + 1].id);
                        record_def(pa, a, st[a]);
                        resolved = 1;
                    } else if (in->b > 0 && lidx < 0 && callee.kind == RV_MATH && callee.id > 0 && nres <= 1) {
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
                            } else if (!use_fast_params && nres == 1) {
                                /* Tag boxed Math.* call so emit_c99 can emit a SAFEENV + TKI_TNUMBER inline fast path. */
                                in->math_op = mop;
                            }
                        }
                    }
                }

                if (!resolved) {
                    /* Dynamic call uses st[a] as a runtime value: taint a if it was a static callee reg. */
                    if (callee.kind == RV_PROTO || callee.kind == RV_EXTERN || callee.kind == RV_MATH)
                        pa->tainted_reg[a] = 1;
                    if (pa->settled && callee.kind == RV_PROTO && in->b != 1 && st[a + 1].kind == RV_STRUCT_PTR && st[a + 1].id >= 0 &&
                        st[a + 1].id < 64 && m->structs[st[a + 1].id].is_value)
                        pa->heap_struct_sids |= 1ULL << (unsigned)st[a + 1].id; /* self, which a method may change */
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
                if (in->b == 2) {
                    check_not_stale(m, p, pa, st, gidx, in->a);
                    ret_st_join = rv_join(ret_st_join, st[in->a]);
                    if ((st[in->a].kind == RV_STRUCT || st[in->a].kind == RV_STRUCT_PTR) && st[in->a].id >= 0) {
                        if (st[in->a].kind == RV_STRUCT_PTR && (uint32_t)st[in->a].id < m->nstructs &&
                            m->structs[st[in->a].id].is_flat_class) {
                            /* Cannot return an aliased class reference by value. */
                            mark_boxed_struct(pa, st[in->a], in->line, in->op);
                        } else {
                            in->ty = TKT_TIR_STRUCT;
                            in->struct_id = (int16_t)st[in->a].id;
                            in->struct_is_ptr = (st[in->a].kind == RV_STRUCT_PTR) ? 1u : 0u;
                        }
                    }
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

            if (in->copy) {
                /* A pointer into another struct or array becomes a value of
                   its own; both forms of the register are defined. */
                in->copy_kind = TKT_TIR_COPY_NONE;
                in->copy_sid = -1;
                if (writes_a && (res.kind == RV_STRUCT || res.kind == RV_STRUCT_PTR) && res.id >= 0) {
                    if ((uint32_t)res.id < m->nstructs && m->structs[res.id].is_value) {
                        in->copy_kind = TKT_TIR_COPY_FLAT;
                        in->copy_sid = (int16_t)res.id;
                        if (res.kind == RV_STRUCT_PTR) {
                            if (!pa->upref_reg[a])
                                record_def(pa, a, res);
                            res = rv_struct(res.id);
                        }
                    }
                } else if (!writes_a || res.kind == RV_ANY || res.kind == RV_STALE_PTR ||
                           (res.kind == RV_TY && !is_scalar_ty(res.ty) && res.ty != TKT_TIR_STRING &&
                            res.ty != TKT_TIR_NIL)) {
                    in->copy_kind = TKT_TIR_COPY_DYN;
                }
            }
            if (writes_a) {
                if (res.kind == RV_STRUCT)
                    invalidate_ptrs_to(m, st, p->maxregs, a, res.id);
                if (pa->upref_reg[a])
                    st[a] = rv_any();
                else
                    st[a] = res;
                record_def(pa, a, st[a]);
            }
            stale_after_resize(m, in, st, p->maxregs);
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
                    RegVal joined = merge_reg(m, &merged[sb], &merged[nbb + sb], classes[sb], r, in_st[sb][r], st[r]);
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
                            RegVal joined = merge_reg(m, &merged[sb], &merged[nbb + sb], classes[sb], r, in_st[sb][r], st[r]);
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
                    RegVal joined = merge_reg(m, &merged[hb], &merged[nbb + hb], classes[hb], r, in_st[hb][r], hst[r]);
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
            if (in->op != TKT_TIROP_RET && in->a < p->maxregs)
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
        p->reg_pa_struct[r]  = (!p->has_try && !pa->upref_reg[r] && tkt_packed_is_any(pa->pa_defs[r])) ? pa->pa_defs[r] : -1;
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
                   pa->all_defs[r].kind == RV_PACKED_ARR && tkt_packed_is_valid(pa->all_defs[r].id)) {
            p->reg_ty[r] = TKT_TIR_PACKED_ARRAY;
            p->reg_struct[r] = (int16_t)pa->all_defs[r].id;
            p->reg_is_unboxed[r] = 1;
        } else {
            p->reg_ty[r] = (pa->all_defs[r].kind == RV_TY) ? pa->all_defs[r].ty : TKT_TIR_ANY;
            p->reg_is_unboxed[r] = 0;
        }
    }

    /* Also infer scalar/2-scalar return type if checker didn't specify a concrete one. */
    if (p->ret_ty == TKT_TIR_ANY || (p->nrets == 0 && p->ret_ty == TKT_TIR_NIL)) {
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
        if (nret_kind == 1 && ret_st_join.kind != RV_TOP)
            rj = ret_st_join;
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
        } else if (nret_kind == 1 && rj.kind == RV_TY && rj.ty == TKT_TIR_TABLE) {
            p->nrets = 1;
            p->ret_ty = TKT_TIR_TABLE;
        } else if (nret_kind == 1 && rj.kind == RV_ANY) {
            p->nrets = 1;
            p->ret_ty = TKT_TIR_ANY;
        } else if (nret_kind == 2) {
            p->nrets = 2;
        }
    }

    pair_packed_calls(p);
    box_containers(m, pa);
    again = !p->has_try && box_merged(m, p, pa, merged, merged + nbb, (const uint64_t (*)[256])classes);
    free(in_st);
    free(visited);
    free(in_work);
    free(work);
    free(merged);
    free(classes);
    return again;
}

static void analyze_proto(tkt_TirModule *m, tkt_TirProto *p, ProtoAnalysis *all_pa, int use_fast_params)
{
    while (analyze_proto_once(m, p, all_pa, use_fast_params)) {}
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
        return (tkt_packed_is_valid(sid) && p->reg_pa_struct[r] == sid);
    if (is_tkval_ty(ty))
        return (p->reg_scalar_mask[r] & 0x10u) != 0;
    return 0;
}

static int fast_reg_has_struct_or_sub(const tkt_TirModule *m, const tkt_TirProto *p,
                                      uint8_t r, int16_t want_sid, int is_ptr)
{
    uint64_t mask = is_ptr ? p->reg_ptr_mask[r] : p->reg_val_mask[r];
    uint32_t si;
    if (want_sid >= 0 && want_sid < 64 && (mask & (1ULL << (unsigned)want_sid)))
        return 1;
    for (si = 0; si < m->nstructs && si < 64; si++) {
        if ((mask & (1ULL << si)) && is_ancestor(m, want_sid, (int16_t)si))
            return 1;
    }
    return 0;
}

static int compute_fast_abi(tkt_TirModule *m, tkt_TirProto *p, const ProtoAnalysis *pa)
{
    uint32_t i;
    int needs_L = 0;
    int has_any_scalar = 0;
    int uses_self_or_rec = 0;
    int is_multi_ret_2 = 0;
    int uses_tkval = 0;
    uint8_t nfast_uvs = 0;
    uint8_t fast_uv_idx[4];
    int16_t fast_uv_sid[4];

    p->nfast_uvs = 0;
    p->fast_uses_gc_roots = 0;
    if (pa->mixed)
        return 0;

    if (p->id == m->main_proto || (p->flags & TKT_TIR_PF_VARARG) ||
        p->has_try || p->nparams > 8 || p->nrets > 2)
        return 0;
    if (p->nrets == 2) {
        /* Allow 2-scalar-return fast-ABI (e.g. fannkuch returning (checksum, maxFlips)). */
        uint32_t k;
        int ok2 = 1, seen = 0;
        for (k = 0; k < p->ninsts; k++) {
            if (p->insts[k].op == TKT_TIROP_RET) {
                if (p->insts[k].b == 1 && k + 1u == p->ninsts)
                    continue; /* unreachable implicit epilogue RET after infinite loop */
                seen = 1;
                if (p->insts[k].b != 3 ||
                    !fast_reg_has_scalar(p, p->insts[k].a, TKT_TIR_DOUBLE) ||
                    !fast_reg_has_scalar(p, (uint8_t)(p->insts[k].a + 1u), TKT_TIR_DOUBLE)) {
                    ok2 = 0;
                    break;
                }
            }
        }
        if (!ok2 || !seen)
            return 0;
        is_multi_ret_2 = 1;
        needs_L = 1;
    }
    /* Allow may_yield ONLY if every yielding inst is a dead BUILTIN Vector fallback CALL,
       or a TKT_PACKED_FILLED / TKT_PACKED_AFOR lowered op. */
    if (p->may_yield) {
        for (i = 0; i < p->ninsts; i++) {
            if ((p->insts[i].flags & TKT_TIR_F_MAY_YIELD) != 0) {
                if (p->insts[i].packed_op == TKT_PACKED_FILLED || p->insts[i].packed_op == TKT_PACKED_AFOR)
                    continue;
                if (p->insts[i].op == TKT_TIROP_LOOP && (p->insts[i].flags & TKT_TIR_F_MAY_YIELD) != 0)
                    return 0;
                if (!(p->insts[i].op == TKT_TIROP_CALL && i > 0 &&
                      p->insts[i - 1].op == TKT_TIROP_BUILTIN &&
                      p->insts[i - 1].ty == TKT_TIR_VECTOR &&
                      p->insts[i - 1].a == p->insts[i].a))
                    return 0;
            }
        }
    }

    /* All parameters must be scalar, flat struct/class, packed array, or tk_Value (not captured by UPREF). */
    for (i = 0; i < p->nparams; i++) {
        if (!is_fast_param_ty(p->param_ty[i]) || pa->upref_reg[i])
            return 0;
        if (p->param_ty[i] == TKT_TIR_STRUCT &&
            (p->param_struct[i] < 0 || struct_is_boxed(pa, p->param_struct[i])))
            return 0;
        if (p->param_ty[i] == TKT_TIR_PACKED_ARRAY &&
            (!tkt_packed_is_valid(p->param_struct[i]) ||
             (p->param_struct[i] >= 0 && struct_is_boxed(pa, p->param_struct[i]))))
            return 0;
        if (is_tkval_ty(p->param_ty[i]))
            uses_tkval = 1;
        has_any_scalar = 1;
    }
    if (p->nrets == 1) {
        if (!is_fast_ret_ty(p->ret_ty))
            return 0;
        if (p->ret_ty == TKT_TIR_STRUCT &&
            (p->ret_struct < 0 || struct_is_boxed(pa, p->ret_struct)))
            return 0;
        if (is_tkval_ty(p->ret_ty))
            uses_tkval = 1;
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
            if (in->ty == TKT_TIR_PACKED_ARRAY && tkt_packed_is_valid(in->struct_id) &&
                p->reg_pa_struct[in->a] == in->struct_id && p->reg_pa_struct[in->b] == in->struct_id)
                break;
            if (in->ty == TKT_TIR_STRUCT && in->struct_id >= 0 && !struct_is_boxed(pa, in->struct_id)) {
                if (in->struct_is_ptr == 2 && reg_has_ptr_sid(p, in->a, in->struct_id) && reg_has_val_sid(p, in->b, in->struct_id))
                    break;
                if (in->struct_is_ptr == 1 && reg_has_ptr_sid(p, in->a, in->struct_id) && reg_has_ptr_sid(p, in->b, in->struct_id))
                    break;
                if (!in->struct_is_ptr && reg_has_val_sid(p, in->a, in->struct_id) && reg_has_val_sid(p, in->b, in->struct_id))
                    break;
            }
            if (is_tkval_ty(in->ty) && fast_reg_has_ty(p, in->a, TKT_TIR_ANY, -1) &&
                fast_reg_has_ty(p, in->b, TKT_TIR_ANY, -1)) {
                uses_tkval = 1;
                break;
            }
            return 0;
        case TKT_TIROP_TNEW:
            if ((in->packed_op == TKT_PACKED_NEW || in->packed_op == TKT_PACKED_NEW0) &&
                tkt_packed_is_valid(in->struct_id) &&
                (in->struct_id < 0 || !struct_is_boxed(pa, in->struct_id)) &&
                p->reg_pa_struct[in->a] == in->struct_id) {
                needs_L = 1;
                break;
            }
            if (in->packed_op == TKT_PACKED_NONE && in->c == 0 &&
                fast_reg_has_ty(p, in->a, TKT_TIR_TABLE, -1)) {
                uses_tkval = 1;
                needs_L = 1;
                break;
            }
            return 0;
        case TKT_TIROP_TOBJ:
            if (in->ty != TKT_TIR_STRUCT || struct_is_boxed(pa, in->struct_id) ||
                !reg_has_val_sid(p, in->a, in->struct_id))
                return 0;
            break;
        case TKT_TIROP_TGET:
            if (in->ty == TKT_TIR_STRUCT && in->struct_id >= 0 &&
                !struct_is_boxed(pa, in->struct_id) &&
                p->reg_pa_struct[in->b] == in->struct_id &&
                fast_reg_has_scalar(p, in->c, TKT_TIR_DOUBLE) &&
                reg_has_ptr_sid(p, in->a, in->struct_id)) {
                needs_L = 1;
                break;
            }
            if (tkt_packed_is_scalar(in->struct_id) &&
                p->reg_pa_struct[in->b] == in->struct_id &&
                (fast_reg_has_scalar(p, in->c, TKT_TIR_DOUBLE) || fast_reg_has_scalar(p, in->c, TKT_TIR_INT)) &&
                fast_reg_has_scalar(p, in->a, in->ty)) {
                needs_L = 1;
                break;
            }
            return 0;
        case TKT_TIROP_TGETN:
            if (in->ty == TKT_TIR_STRUCT && in->struct_id >= 0 &&
                !struct_is_boxed(pa, in->struct_id) &&
                p->reg_pa_struct[in->b] == in->struct_id &&
                reg_has_ptr_sid(p, in->a, in->struct_id)) {
                needs_L = 1;
                break;
            }
            if (tkt_packed_is_scalar(in->struct_id) &&
                p->reg_pa_struct[in->b] == in->struct_id &&
                fast_reg_has_scalar(p, in->a, in->ty)) {
                needs_L = 1;
                break;
            }
            if (in->struct_id == -1 && fast_reg_has_ty(p, in->b, TKT_TIR_ANY, -1) &&
                fast_reg_has_ty(p, in->a, TKT_TIR_ANY, -1)) {
                uses_tkval = 1;
                needs_L = 1;
                break;
            }
            return 0;
        case TKT_TIROP_TFILL: {
            uint32_t count = 0, k;
            if (in->packed_op != TKT_PACKED_NONE || !fast_reg_has_ty(p, in->a, TKT_TIR_TABLE, -1))
                return 0;
            if (in->c == 1 && in->b > 0) {
                count = in->b;
            } else if (in->c == 0 && i > 0 && p->insts[i - 1].op == TKT_TIROP_CALL &&
                       p->insts[i - 1].c == 0 && p->insts[i - 1].direct_proto >= 0 &&
                       (uint32_t)p->insts[i - 1].direct_proto < m->nprotos &&
                       m->protos[p->insts[i - 1].direct_proto].nrets == 1 &&
                       p->insts[i - 1].a > in->a) {
                count = (uint32_t)(p->insts[i - 1].a - in->a);
            } else {
                return 0;
            }
            for (k = 1; k <= count; k++) {
                uint8_t er = (uint8_t)(in->a + k);
                if (!fast_reg_has_ty(p, er, TKT_TIR_ANY, -1))
                    return 0;
            }
            uses_tkval = 1;
            needs_L = 1;
            break;
        }
        case TKT_TIROP_TSET:
            if (in->ty == TKT_TIR_STRUCT && in->struct_id >= 0 &&
                p->reg_pa_struct[in->b] == in->struct_id &&
                fast_reg_has_scalar(p, in->c, TKT_TIR_DOUBLE) &&
                (in->struct_is_ptr ? reg_has_ptr_sid(p, in->a, in->struct_id) : reg_has_val_sid(p, in->a, in->struct_id))) {
                needs_L = 1;
                break;
            }
            if (tkt_packed_is_scalar(in->struct_id) &&
                p->reg_pa_struct[in->b] == in->struct_id &&
                (fast_reg_has_scalar(p, in->c, TKT_TIR_DOUBLE) || fast_reg_has_scalar(p, in->c, TKT_TIR_INT)) &&
                fast_reg_has_scalar(p, in->a, in->ty)) {
                needs_L = 1;
                break;
            }
            return 0;
        case TKT_TIROP_TSETN:
            if (in->ty == TKT_TIR_STRUCT && in->struct_id >= 0 &&
                p->reg_pa_struct[in->b] == in->struct_id &&
                (in->struct_is_ptr ? reg_has_ptr_sid(p, in->a, in->struct_id) : reg_has_val_sid(p, in->a, in->struct_id))) {
                needs_L = 1;
                break;
            }
            if (tkt_packed_is_scalar(in->struct_id) &&
                p->reg_pa_struct[in->b] == in->struct_id &&
                fast_reg_has_scalar(p, in->a, in->ty)) {
                needs_L = 1;
                break;
            }
            return 0;
        case TKT_TIROP_TSETF: {
            int16_t fsid;
            if (in->struct_id < 0 || in->field_idx < 0 || struct_is_boxed(pa, in->struct_id))
                return 0;
            if ((in->struct_is_ptr & 1u) ? !reg_has_ptr_sid(p, in->b, in->struct_id) : !reg_has_val_sid(p, in->b, in->struct_id))
                return 0;
            fsid = m->structs[in->struct_id].fields[in->field_idx].nested_sid;
            if (in->ty == TKT_TIR_STRUCT) {
                if (struct_is_boxed(pa, fsid))
                    return 0;
                if ((in->struct_is_ptr & 2u) ? !reg_has_ptr_sid(p, in->a, fsid) : !reg_has_val_sid(p, in->a, fsid))
                    return 0;
            } else if (!fast_reg_has_ty(p, in->a, in->ty, fsid)) {
                return 0;
            }
            break;
        }
        case TKT_TIROP_LEN:
            if (in->packed_op != TKT_PACKED_COUNT || !tkt_packed_is_valid(p->reg_pa_struct[in->b]) ||
                !fast_reg_has_scalar(p, in->a, TKT_TIR_DOUBLE))
                return 0;
            break;
        case TKT_TIROP_SELF:
            if (in->packed_op != TKT_PACKED_NONE) {
                if (!tkt_packed_is_valid(p->reg_pa_struct[in->b]))
                    return 0;
                break;
            }
            if (in->direct_proto >= 0 && in->struct_id >= 0 && !struct_is_boxed(pa, in->struct_id))
                break;
            return 0;
        case TKT_TIROP_AFORPREP:
        case TKT_TIROP_AFORLOOP:
            if (in->packed_op == TKT_PACKED_AFOR && tkt_packed_is_scalar(in->struct_id) &&
                p->reg_pa_struct[in->a] == in->struct_id)
                break;
            return 0;
        case TKT_TIROP_KNIL:
            /* Allowed in fast-ABI only immediately before a lowered packed AFORPREP. */
            if (i + 1 < p->ninsts && p->insts[i + 1].op == TKT_TIROP_AFORPREP &&
                p->insts[i + 1].packed_op == TKT_PACKED_AFOR)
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
            if (is_scalar_ty(in->ty) && fast_reg_has_scalar(p, in->a, in->ty))
                break;
            if (i > 0 && in[-1].nil_read == TKT_TIR_NIL_BRANCH && in[-1].ty == TKT_TIR_STRUCT && in[-1].struct_id >= 0)
                break;
            if (is_tkval_ty(in->ty) && fast_reg_has_ty(p, in->a, TKT_TIR_ANY, -1)) {
                uses_tkval = 1;
                break;
            }
            return 0;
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
            if (is_multi_ret_2) {
                if (in->b == 1 && i + 1u == p->ninsts) break;
                if (in->b != 3) return 0;
                break;
            }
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
            /* Allowed in fast-ABI if upvalue is an immutable RV_PROTO, RV_MODULE,
               RV_CLASS_TABLE, RV_PACKED_ARR (passed as uv_pa_U), or value-struct class table. */
            if (in->b >= p->nupvals || p->upvals[in->b].kind != TKT_TIR_UPVAL)
                return 0;
            if ((pa->uv_in[in->b].kind == RV_PROTO || pa->uv_in[in->b].kind == RV_MODULE) && !pa->tainted_reg[in->a])
                break;
            if (pa->uv_in[in->b].kind == RV_CLASS_TABLE && pa->uv_in[in->b].id >= 0 &&
                !struct_is_boxed(pa, (int16_t)pa->uv_in[in->b].id) && !pa->tainted_reg[in->a])
                break;
            if (pa->uv_in[in->b].kind == RV_PACKED_ARR && tkt_packed_is_valid(pa->uv_in[in->b].id) &&
                (pa->uv_in[in->b].id < 0 || !struct_is_boxed(pa, (int16_t)pa->uv_in[in->b].id)) &&
                p->reg_pa_struct[in->a] == pa->uv_in[in->b].id) {
                uint8_t fi;
                int found = 0;
                for (fi = 0; fi < nfast_uvs; fi++) {
                    if (fast_uv_idx[fi] == in->b) { found = 1; break; }
                }
                if (!found) {
                    if (nfast_uvs >= 4)
                        return 0;
                    fast_uv_idx[nfast_uvs] = in->b;
                    fast_uv_sid[nfast_uvs] = (int16_t)pa->uv_in[in->b].id;
                    nfast_uvs++;
                }
                break;
            }
            if (pa->uv_in[in->b].kind == RV_TY && pa->uv_in[in->b].ty == TKT_TIR_TABLE &&
                i + 1 < p->ninsts &&
                ((p->insts[i + 1].op == TKT_TIROP_TOBJ && p->insts[i + 1].ty == TKT_TIR_STRUCT && p->insts[i + 1].b == in->a) ||
                 (p->insts[i + 1].op == TKT_TIROP_TGETF && p->insts[i + 1].packed_op == TKT_PACKED_NOOP && p->insts[i + 1].b == in->a)))
                break;
            return 0;
        case TKT_TIROP_TGETF:
            if (in->packed_op == TKT_PACKED_NOOP)
                break;
            if (in->direct_proto >= 0 && in->struct_id >= 0 && !struct_is_boxed(pa, in->struct_id) &&
                !pa->tainted_reg[in->a])
                break;
            if (in->struct_id == -2 && in->field_idx >= 0 && in->field_idx <= 2) {
                if (!fast_reg_has_scalar(p, in->b, TKT_TIR_VECTOR) ||
                    !fast_reg_has_scalar(p, in->a, TKT_TIR_DOUBLE))
                    return 0;
                break;
            }
            if (in->struct_id >= 0 && in->field_idx >= 0) {
                int16_t fsid;
                if (struct_is_boxed(pa, in->struct_id))
                    return 0;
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
            /* Allowed in fast-ABI ONLY if GPATH loads a resolved Math or direct host C callee. */
            if (pa->tainted_reg[in->a] || (in->extern_id < 0 && in->math_op == TKT_MATH_NONE))
                return 0;
            break;
        case TKT_TIROP_GGET:
            /* Allowed in fast-ABI ONLY if it loads a direct host C callee, "Vector", or "Array". */
            if (!pa->tainted_reg[in->a] && in->extern_id >= 0)
                break;
            if (p->consts[in->imm].kind != TKT_TIR_KSTRING)
                return 0;
            {
                const tkt_TirString *gs = &m->strings[p->consts[in->imm].u.str_idx];
                if (!((gs->len == 6 && memcmp(gs->data, "Vector", 6) == 0) ||
                      (gs->len == 5 && memcmp(gs->data, "Array", 5) == 0)))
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
            if (in->packed_op == TKT_PACKED_NONE && in->direct_proto >= 0) {
                const tkt_TirProto *tp = &m->protos[in->direct_proto];
                uint8_t k;
                if (tp->nfast_uvs > 0 && (uint32_t)in->direct_proto != p->id)
                    return 0;
                for (k = 0; k < tp->nparams; k++) {
                    uint8_t ar = (uint8_t)(in->a + 1u + k);
                    if (tp->param_ty[k] == TKT_TIR_STRUCT) {
                        if (!fast_reg_has_struct_or_sub(m, p, ar, tp->param_struct[k],
                                                        (in->struct_is_ptr & (1u << k)) != 0))
                            return 0;
                    } else if (!fast_reg_has_ty(p, ar, tp->param_ty[k], tp->param_struct[k])) {
                        return 0;
                    }
                    if (is_tkval_ty(tp->param_ty[k]))
                        uses_tkval = 1;
                }
                if ((in->c == 2 || in->c == 0) && tp->nrets == 1 &&
                    !fast_reg_has_ty(p, in->a, tp->ret_ty, tp->ret_struct))
                    return 0;
                if (tp->nrets == 1 && is_tkval_ty(tp->ret_ty))
                    uses_tkval = 1;
                if ((uint32_t)in->direct_proto == p->id)
                    uses_self_or_rec = 1;
                if (tp->fast_needs_L || tp->is_recursive || tp->fast_uses_gc_roots)
                    needs_L = 1;
            } else if (in->packed_op != TKT_PACKED_NONE) {
                if (in->packed_op == TKT_PACKED_APPEND || in->packed_op == TKT_PACKED_POPLAST ||
                    in->packed_op == TKT_PACKED_FILLED)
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
                if (in->c != 1 && !fast_reg_has_scalar(p, in->a, TKT_TIR_DOUBLE))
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
    if (uses_tkval) {
        needs_L = 1;
        p->fast_uses_gc_roots = 1;
    }
    p->nfast_uvs = nfast_uvs;
    for (i = 0; i < nfast_uvs; i++) {
        p->fast_uv_idx[i] = fast_uv_idx[i];
        p->fast_uv_sid[i] = fast_uv_sid[i];
    }
    p->fast_needs_L = (uint8_t)needs_L;
    p->is_inline_leaf = (!needs_L && !p->is_recursive && !is_multi_ret_2 &&
                         nfast_uvs == 0 && !p->fast_uses_gc_roots && p->ninsts <= 48) ? 1 : 0;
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

    /* Precompute UPREF captures, original Any param mask, and safe local numeric arrays. */
    for (pi = 0; pi < m->nprotos; pi++) {
        const tkt_TirProto *p = &m->protos[pi];
        uint32_t k;
        for (k = 0; k < p->nparams && k < 16; k++)
            all_pa[pi].orig_any_param[k] = (p->param_ty[k] == TKT_TIR_ANY) ? 1 : 0;
        for (j = 0; j < p->nchildren; j++) {
            const tkt_TirProto *ch = &m->protos[p->children[j]];
            for (u = 0; u < ch->nupvals; u++) {
                if (ch->upvals[u].kind == TKT_TIR_UPREF)
                    all_pa[pi].upref_reg[ch->upvals[u].idx] = 1;
            }
        }
    }
    for (pi = 0; pi < m->nprotos; pi++)
        mark_nil_reads(m, &m->protos[pi], &all_pa[pi]);
    for (pi = 0; pi < m->nprotos; pi++)
        scan_local_packed_arrays(m, &m->protos[pi], &all_pa[pi]);

    /* Iterate specialization + call-site param propagation + fast-ABI discovery to fixed point. */
    for (pass = 0; pass < 8; pass++) {
        int changed = 0;
        int fast_abi_grew = 0;
        int synth_added = 0;
        int old_bs;

        for (pi = 0; pi < m->nprotos; pi++) {
            all_pa[pi].has_call_args = 0;
            all_pa[pi].cur_pass = pass;
        }

        /* Top-down / parent-before-child pass order: main_proto first, then all protos. */
        old_bs = boxed_count(&all_pa[m->main_proto]);
        analyze_proto(m, &m->protos[m->main_proto], all_pa, 0);
        if (boxed_count(&all_pa[m->main_proto]) != old_bs)
            changed = 1;
        for (pi = 0; pi < m->nprotos; pi++) {
            if (pi == m->main_proto)
                continue;
            old_bs = boxed_count(&all_pa[pi]);
            analyze_proto(m, &m->protos[pi], all_pa, 1);
            if (boxed_count(&all_pa[pi]) != old_bs)
                changed = 1;
        }

        /* After pass 0 (once Math.pi and constant expressions are typed), synthesize
           packed element structs for homogeneous record-array literals (e.g. nbody). */
        if (pass == 0 && synthesize_record_arrays(m, all_pa)) {
            synth_added = 1;
            changed = 1;
        }

        /* Propagate converged intra-module call-site argument types to originally-Any params. */
        for (pi = 0; pi < m->nprotos; pi++) {
            tkt_TirProto *p = &m->protos[pi];
            ProtoAnalysis *pa = &all_pa[pi];
            uint32_t k;
            if (pi == m->main_proto || !pa->has_call_args)
                continue;
            for (k = 0; k < p->nparams && k < 16; k++) {
                uint8_t nty = TKT_TIR_ANY;
                int16_t nsid = -1;
                if (!pa->orig_any_param[k])
                    continue;
                if (pa->call_args[k].kind == RV_TY && is_scalar_ty(pa->call_args[k].ty)) {
                    nty = pa->call_args[k].ty;
                } else if (pa->call_args[k].kind == RV_PACKED_ARR &&
                           tkt_packed_is_valid(pa->call_args[k].id) &&
                           !tkt_packed_is_zero_based(pa->call_args[k].id)) {
                    nty = TKT_TIR_PACKED_ARRAY;
                    nsid = (int16_t)pa->call_args[k].id;
                } else if ((pa->call_args[k].kind == RV_STRUCT_PTR || pa->call_args[k].kind == RV_STRUCT) &&
                           pa->call_args[k].id >= 0 && (uint32_t)pa->call_args[k].id < m->nstructs &&
                           tkt_struct_is_flat(&m->structs[pa->call_args[k].id]) &&
                           !struct_is_boxed(pa, (int16_t)pa->call_args[k].id)) {
                    nty = TKT_TIR_STRUCT;
                    nsid = (int16_t)pa->call_args[k].id;
                }
                if (nty != p->param_ty[k] || nsid != p->param_struct[k]) {
                    p->param_ty[k] = nty;
                    p->param_struct[k] = nsid;
                    changed = 1;
                }
            }
        }

        if (aot_summarize_resizes(m, 1))
            changed = 1;

        /* Re-run effect pruning so functions calling only non-yielding fast callees lose may_yield. */
        aot_refine_effects(m, interrupts_on);

        for (pi = 0; pi < m->nprotos; pi++) {
            tkt_TirProto *p = &m->protos[pi];
            uint8_t old_fast = p->has_fast_abi;
            uint8_t old_needs_L = p->fast_needs_L;
            uint8_t new_fast = (uint8_t)compute_fast_abi(m, p, &all_pa[pi]);
            p->has_fast_abi = new_fast;
            if (new_fast && !old_fast)
                fast_abi_grew = 1;
            if (new_fast != old_fast || p->fast_needs_L != old_needs_L)
                changed = 1;
        }

        /* While new fast-ABI callees or synthesized structs are still being discovered,
           reset tentative escape marks so callers can re-resolve direct calls on the next
           round before globally propagating true escapes. */
        if (fast_abi_grew || synth_added) {
            for (pi = 0; pi < m->nprotos; pi++) {
                all_pa[pi].boxed_struct_sids = 0;
                memset(all_pa[pi].boxed_struct_line, 0, sizeof all_pa[pi].boxed_struct_line);
                memset(all_pa[pi].boxed_struct_op, 0, sizeof all_pa[pi].boxed_struct_op);
                if (synth_added) {
                    uint32_t ui;
                    for (ui = 0; ui < 256; ui++)
                        all_pa[pi].uv_in[ui] = rv_top();
                }
            }
        } else {
            if (propagate_boxed_structs(m, all_pa))
                changed = 1;
        }
        if (!changed)
            break;
    }

    /* Final specialization pass with converged fast-ABI set:
       keep confirmed global boxed_struct_sids on flat classes & synth records, clear
       tentative pass-0 escape marks only if no proto uses fast_abi on them, then
       re-analyze every proto using only confirmed tp->has_fast_abi, repeating if
       boxed_struct_sids grows. */
    for (pi = 0; pi < m->nprotos; pi++)
        all_pa[pi].settled = 1;
    for (;;) { /* ends: boxed structs only grow, fast functions only shrink */
        int grown = 0;
        int old_bs = boxed_count(&all_pa[m->main_proto]);
        analyze_proto(m, &m->protos[m->main_proto], all_pa, 0);
        if (boxed_count(&all_pa[m->main_proto]) != old_bs)
            grown = 1;
        for (pi = 0; pi < m->nprotos; pi++) {
            tkt_TirProto *p = &m->protos[pi];
            if (pi == m->main_proto)
                continue;
            old_bs = boxed_count(&all_pa[pi]);
            analyze_proto(m, p, all_pa, p->has_fast_abi ? 1 : 0);
            if (boxed_count(&all_pa[pi]) != old_bs)
                grown = 1;
        }
        if (propagate_boxed_structs(m, all_pa))
            grown = 1;
        /* If any newly boxed struct invalidated a fast-ABI proto, demote it cleanly. */
        for (pi = 0; pi < m->nprotos; pi++) {
            tkt_TirProto *p = &m->protos[pi];
            if (p->has_fast_abi && !compute_fast_abi(m, p, &all_pa[pi])) {
                p->has_fast_abi = 0;
                grown = 1;
            }
        }
        if (aot_summarize_resizes(m, 0))
            grown = 1;
        if (!grown)
            break;
    }
    aot_refine_effects(m, interrupts_on);

    free(all_pa);
}
