/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Portable ISO C99 code generator for TIR modules.
**
** Supports both universal boxed tk_Value lowering with full Tork semantics
** and unboxed C scalar/struct locals (double/int64_t/int/tka_Vec3), Dual-ABI
**          pN_fast(...) + pN_entry(L) thunks, direct intra-module calls,
**          direct <math.h> lowering, direct C host calls, and tork_inlines.h.
*/
#include <inttypes.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aot.h"

/* ---- Formatting helpers ---- */

static void emitf(Buf *b, const char *fmt, ...)
{
    char tmp[1024];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if ((size_t)n < sizeof tmp) {
        buf_add(b, tmp, (size_t)n);
    } else {
        char *heap = (char *)malloc((size_t)n + 1);
        if (!heap) {
            b->failed = 1;
            return;
        }
        va_start(ap, fmt);
        vsnprintf(heap, (size_t)n + 1, fmt, ap);
        va_end(ap);
        buf_add(b, heap, (size_t)n);
        free(heap);
    }
}

static void emit_c_string_lit(Buf *b, const char *s, uint32_t len)
{
    uint32_t i;
    buf_add(b, "\"", 1);
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '\\': buf_add(b, "\\\\", 2); break;
        case '"':  buf_add(b, "\\\"", 2); break;
        case '?':  buf_add(b, "\\?", 2); break;
        case '\n': buf_add(b, "\\n", 2); break;
        case '\r': buf_add(b, "\\r", 2); break;
        case '\t': buf_add(b, "\\t", 2); break;
        default:
            if (c >= 0x20 && c < 0x7f) {
                char ch = (char)c;
                buf_add(b, &ch, 1);
            } else {
                emitf(b, "\\%03o", (unsigned)c);
            }
            break;
        }
    }
    buf_add(b, "\"", 1);
}

static void emit_i64_lit(Buf *b, int64_t v)
{
    if (v == INT64_MIN)
        emitf(b, "(-9223372036854775807LL - 1LL)");
    else
        emitf(b, "%" PRId64 "LL", v);
}

static void emit_double_expr(Buf *b, double v)
{
    if (v != v) {
        emitf(b, "(0.0 / 0.0)");
    } else if (v > 1e308) {
        emitf(b, "(1.0 / 0.0)");
    } else if (v < -1e308) {
        emitf(b, "(-1.0 / 0.0)");
    } else {
        uint64_t bits = 0;
        memcpy(&bits, &v, 8);
        if (bits == 0x8000000000000000ULL)
            emitf(b, "(-0.0)");
        else
            emitf(b, "%.17g", v);
    }
}

static void emit_simple_k_init(Buf *b, const tkt_TirSimpleConst *sc)
{
    uint64_t dbits = 0;
    uint32_t vbits[3] = {0, 0, 0};
    if (sc->kind == TKT_TIR_KNUMBER)
        memcpy(&dbits, &sc->u.num, 8);
    else if (sc->kind == TKT_TIR_KVECTOR) {
        memcpy(&vbits[0], &sc->u.vec[0], 4);
        memcpy(&vbits[1], &sc->u.vec[1], 4);
        memcpy(&vbits[2], &sc->u.vec[2], 4);
    }
    emitf(b, "{ %uU, 0x%016" PRIx64 "ULL, ", (unsigned)sc->kind, dbits);
    emit_i64_lit(b, sc->kind == TKT_TIR_KINTEGER ? sc->u.i64 : 0);
    emitf(b, ", { 0x%08xU, 0x%08xU, 0x%08xU }, %uU }",
          (unsigned)vbits[0], (unsigned)vbits[1], (unsigned)vbits[2],
          (unsigned)(sc->kind == TKT_TIR_KSTRING ? sc->u.str_idx : 0u));
}

static void emit_reload_base(Buf *b)
{
    emitf(b, "    base = L->stack + L->ci->base;\n");
}

static int is_c99_keyword(const char *s)
{
    static const char *const kws[] = {
        "auto", "break", "case", "char", "const", "continue", "default", "do",
        "double", "else", "enum", "extern", "float", "for", "goto", "if",
        "inline", "int", "long", "register", "restrict", "return", "short",
        "signed", "sizeof", "static", "struct", "switch", "typedef", "union",
        "unsigned", "void", "volatile", "while", "_Bool", "_Complex", "_Imaginary", NULL
    };
    int i;
    for (i = 0; kws[i]; i++) {
        if (strcmp(s, kws[i]) == 0)
            return 1;
    }
    return 0;
}

static void emit_c_field_name(Buf *b, const char *name)
{
    if (is_c99_keyword(name))
        emitf(b, "f_%s", name);
    else
        emitf(b, "%s", name);
}

static uint32_t struct_type_hash(const tkt_TirModule *m, int16_t sid)
{
    uint32_t h = 2166136261u;
    const tkt_TirStruct *st = &m->structs[sid];
    const char *p = st->name ? st->name : "";
    uint32_t i;
    while (*p) { h ^= (uint8_t)*p++; h *= 16777619u; }
    for (i = 0; i < st->nfields; i++) {
        const char *fn = st->fields[i].name ? st->fields[i].name : "";
        while (*fn) { h ^= (uint8_t)*fn++; h *= 16777619u; }
        h ^= (uint32_t)st->fields[i].ty;
        h *= 16777619u;
    }
    return h ? h : 1u;
}

static const char *c_type_for_tir(uint8_t ty)
{
    switch (ty) {
    case TKT_TIR_DOUBLE:       return "double";
    case TKT_TIR_INT:          return "int64_t";
    case TKT_TIR_BOOL:         return "int";
    case TKT_TIR_VECTOR:       return "tka_Vec3";
    case TKT_TIR_STRING:       return "const char *";
    case TKT_TIR_PACKED_ARRAY: return "tka_PackedArr *";
    default:                   return "void";
    }
}

static void emit_c_type_ext(Buf *b, uint8_t ty, int16_t sid, int as_param_ptr)
{
    if (ty == TKT_TIR_STRUCT && sid >= 0) {
        emitf(b, "tork_s_%d%s", (int)sid, as_param_ptr ? " *" : "");
        return;
    }
    emitf(b, "%s", c_type_for_tir(ty));
}

static const char *reg_prefix(uint8_t ty)
{
    switch (ty) {
    case TKT_TIR_DOUBLE:       return "d_r";
    case TKT_TIR_INT:          return "i_r";
    case TKT_TIR_BOOL:         return "b_r";
    case TKT_TIR_VECTOR:       return "v_r";
    case TKT_TIR_STRUCT:       return "s_r";
    case TKT_TIR_PACKED_ARRAY: return "pa_r";
    default:                   return "r";
    }
}

static const char *tki_tag_for_tir(uint8_t ty)
{
    switch (ty) {
    case TKT_TIR_DOUBLE: return "TKI_TNUMBER";
    case TKT_TIR_INT:    return "TKI_TINTEGER";
    case TKT_TIR_BOOL:   return "TKI_TBOOLEAN";
    case TKT_TIR_VECTOR: return "TKI_TVECTOR";
    case TKT_TIR_STRING: return "TKI_TSTRING";
    default:             return "TKI_TNIL";
    }
}

/* Emit C statement(s) that box unboxed reg `r` into `base[r]`. */
static void emit_box_reg_into(Buf *b, const tkt_TirProto *p, uint8_t r, const char *dst_ptr)
{
    switch (p->reg_ty[r]) {
    case TKT_TIR_DOUBLE:
        emitf(b, "tki_setnum(%s, d_r%u)", dst_ptr, (unsigned)r);
        break;
    case TKT_TIR_INT:
        emitf(b, "tki_setint(%s, i_r%u)", dst_ptr, (unsigned)r);
        break;
    case TKT_TIR_BOOL:
        emitf(b, "tki_setbool(%s, b_r%u)", dst_ptr, (unsigned)r);
        break;
    case TKT_TIR_VECTOR:
        emitf(b, "tka_v3_box(%s, v_r%u)", dst_ptr, (unsigned)r);
        break;
    case TKT_TIR_PACKED_ARRAY:
        /* pa_rN is already backed by the userdata slot in base[r]. */
        emitf(b, "(void)(%s)", dst_ptr);
        break;
    default:
        emitf(b, "*((tk_Value *)(%s)) = base[%u]", dst_ptr, (unsigned)r);
        break;
    }
}

/* Sync unboxed register `r` into `base[r]` so a boxed helper can read `base[r]`. */
static void emit_sync_reg(Buf *b, const tkt_TirProto *p, uint8_t r)
{
    char dst[32];
    if (!p->reg_is_unboxed[r])
        return;
    if (p->reg_ty[r] == TKT_TIR_PACKED_ARRAY)
        return; /* userdata already lives in base[r] */
    if (p->reg_ty[r] == TKT_TIR_STRUCT && p->reg_struct[r] >= 0) {
        emitf(b, "    { tk_Value *_ts = L->top; tka_box_s%d(L, &s%d_r%u); base = L->stack + L->ci->base; base[%u] = *(L->top - 1); L->top = _ts; }\n",
              (int)p->reg_struct[r], (int)p->reg_struct[r], (unsigned)r, (unsigned)r);
        return;
    }
    snprintf(dst, sizeof dst, "base + %u", (unsigned)r);
    emitf(b, "    ");
    emit_box_reg_into(b, p, r, dst);
    emitf(b, ";\n");
}

static void emit_sync_range(Buf *b, const tkt_TirProto *p, uint8_t lo, uint8_t hi)
{
    uint32_t r;
    for (r = lo; r <= hi && r < p->maxregs; r++)
        emit_sync_reg(b, p, (uint8_t)r);
}

/* Spill all unboxed scalar registers to base[] right before yielding (-1). */
static void emit_spill_all_unboxed(Buf *b, const tkt_TirProto *p, const char *indent)
{
    uint32_t r;
    for (r = 0; r < p->maxregs; r++) {
        char dst[32];
        if (!p->reg_is_unboxed[r] || p->reg_ty[r] == TKT_TIR_PACKED_ARRAY)
            continue;
        if (p->reg_ty[r] == TKT_TIR_STRUCT && p->reg_struct[r] >= 0) {
            emitf(b, "%s{ tk_Value *_ts = L->top; tka_box_s%d(L, &s%d_r%u); base = L->stack + L->ci->base; base[%u] = *(L->top - 1); L->top = _ts; }\n",
                  indent, (int)p->reg_struct[r], (int)p->reg_struct[r], (unsigned)r, (unsigned)r);
            continue;
        }
        snprintf(dst, sizeof dst, "base + %u", (unsigned)r);
        emitf(b, "%s", indent);
        emit_box_reg_into(b, p, (uint8_t)r, dst);
        emitf(b, ";\n");
    }
}

/* Reload all unboxed scalar registers from base[] after resuming from yield. */
static void emit_reload_all_unboxed(Buf *b, const tkt_TirModule *m, const tkt_TirProto *p, const char *indent)
{
    uint32_t r;
    for (r = 0; r < p->maxregs; r++) {
        if (!p->reg_is_unboxed[r])
            continue;
        switch (p->reg_ty[r]) {
        case TKT_TIR_DOUBLE:
            emitf(b, "%sd_r%u = base[%u].u.num;\n", indent, (unsigned)r, (unsigned)r);
            break;
        case TKT_TIR_INT:
            emitf(b, "%si_r%u = base[%u].u.i64;\n", indent, (unsigned)r, (unsigned)r);
            break;
        case TKT_TIR_BOOL:
            emitf(b, "%sb_r%u = base[%u].u.b;\n", indent, (unsigned)r, (unsigned)r);
            break;
        case TKT_TIR_VECTOR:
            emitf(b, "%sv_r%u = tka_v3_from(base + %u);\n", indent, (unsigned)r, (unsigned)r);
            break;
        case TKT_TIR_PACKED_ARRAY:
            if (p->reg_struct[r] >= 0)
                emitf(b, "%spa_r%u = tka_packed_check(base + %u, 0x%08xU);\n",
                      indent, (unsigned)r, (unsigned)r, (unsigned)struct_type_hash(m, p->reg_struct[r]));
            break;
        case TKT_TIR_STRUCT:
            if (p->reg_struct[r] >= 0) {
                emitf(b, "%s{ tk_Value *_ts = L->top; *L->top++ = base[%u]; tka_unbox_s%d(L, -1, &s%d_r%u); L->top = _ts; }\n",
                      indent, (unsigned)r, (int)p->reg_struct[r], (int)p->reg_struct[r], (unsigned)r);
            }
            break;
        default:
            break;
        }
    }
}

/* Emit a scalar expression reading register `r` as type `want_ty`. */
static int scalar_mask_has(const tkt_TirProto *p, uint8_t r, uint8_t want_ty)
{
    uint8_t m = p->reg_scalar_mask[r];
    if (want_ty == TKT_TIR_DOUBLE) return (m & 1u) != 0;
    if (want_ty == TKT_TIR_INT)    return (m & 2u) != 0;
    if (want_ty == TKT_TIR_BOOL)   return (m & 4u) != 0;
    if (want_ty == TKT_TIR_VECTOR) return (m & 8u) != 0;
    return 0;
}

static void emit_read_scalar(Buf *b, const tkt_TirProto *p, uint8_t r, uint8_t want_ty)
{
    if ((p->reg_is_unboxed[r] && p->reg_ty[r] == want_ty) ||
        (p->has_fast_abi && scalar_mask_has(p, r, want_ty))) {
        emitf(b, "%s%u", reg_prefix(want_ty), (unsigned)r);
        return;
    }
    switch (want_ty) {
    case TKT_TIR_DOUBLE: emitf(b, "base[%u].u.num", (unsigned)r); break;
    case TKT_TIR_INT:    emitf(b, "base[%u].u.i64", (unsigned)r); break;
    case TKT_TIR_BOOL:   emitf(b, "base[%u].u.b", (unsigned)r); break;
    case TKT_TIR_VECTOR: emitf(b, "tka_v3_from(base + %u)", (unsigned)r); break;
    case TKT_TIR_STRING: emitf(b, "tki_strdata(tki_strv(base + %u))", (unsigned)r); break;
    default:             emitf(b, "0"); break;
    }
}

/* Emit a constant scalar literal from p->consts[kidx]. */
static void emit_const_scalar(Buf *b, const tkt_TirConst *kc)
{
    switch (kc->kind) {
    case TKT_TIR_KNUMBER:
        emit_double_expr(b, kc->u.num);
        break;
    case TKT_TIR_KINTEGER:
        emit_i64_lit(b, kc->u.i64);
        break;
    case TKT_TIR_KTRUE:
        emitf(b, "1");
        break;
    case TKT_TIR_KFALSE:
        emitf(b, "0");
        break;
    case TKT_TIR_KVECTOR:
        emitf(b, "tka_v3_make((float)");
        emit_double_expr(b, (double)kc->u.vec[0]);
        emitf(b, ", (float)");
        emit_double_expr(b, (double)kc->u.vec[1]);
        emitf(b, ", (float)");
        emit_double_expr(b, (double)kc->u.vec[2]);
        emitf(b, ")");
        break;
    default:
        emitf(b, "0");
        break;
    }
}

/* Emit an unboxed arithmetic RHS for op(lhs, rhs) of type ty. */
static void emit_unboxed_arith_expr(Buf *b, const tkt_TirProto *p, const tkt_TirInst *in,
                                    int is_k, int is_rev)
{
    uint8_t ty = in->ty;
    uint16_t op = in->op;
    const tkt_TirConst *kc = is_k ? &p->consts[in->c] : NULL;

    if (ty == TKT_TIR_DOUBLE) {
        const char *bin = NULL;
        int is_mod = (op == TKT_TIROP_MOD || op == TKT_TIROP_MODK);
        int is_pow = (op == TKT_TIROP_POW || op == TKT_TIROP_POWK);
        int is_idiv = (op == TKT_TIROP_IDIV || op == TKT_TIROP_IDIVK);
        if (op == TKT_TIROP_ADD || op == TKT_TIROP_ADDK) bin = "+";
        else if (op == TKT_TIROP_SUB || op == TKT_TIROP_SUBK || op == TKT_TIROP_RSUBK) bin = "-";
        else if (op == TKT_TIROP_MUL || op == TKT_TIROP_MULK) bin = "*";
        else if (op == TKT_TIROP_DIV || op == TKT_TIROP_DIVK || op == TKT_TIROP_RDIVK) bin = "/";

        if (is_mod) emitf(b, "tka_fmod(");
        else if (is_pow) emitf(b, "tka_fpow(");
        else if (is_idiv) emitf(b, "floor((");
        else emitf(b, "(");

        if (is_rev) emit_const_scalar(b, kc);
        else emit_read_scalar(b, p, in->b, TKT_TIR_DOUBLE);

        if (is_mod || is_pow) emitf(b, ", ");
        else if (is_idiv) emitf(b, ") / (");
        else emitf(b, " %s ", bin);

        if (is_rev) emit_read_scalar(b, p, in->b, TKT_TIR_DOUBLE);
        else if (is_k) emit_const_scalar(b, kc);
        else emit_read_scalar(b, p, in->c, TKT_TIR_DOUBLE);

        if (is_idiv) emitf(b, "))");
        else emitf(b, ")");
        return;
    }

    if (ty == TKT_TIR_INT) {
        const char *fn = "tka_iadd";
        int needs_L = 0;
        if (op == TKT_TIROP_ADD || op == TKT_TIROP_ADDK) fn = "tka_iadd";
        else if (op == TKT_TIROP_SUB || op == TKT_TIROP_SUBK || op == TKT_TIROP_RSUBK) fn = "tka_isub";
        else if (op == TKT_TIROP_MUL || op == TKT_TIROP_MULK) fn = "tka_imul";
        else if (op == TKT_TIROP_DIV || op == TKT_TIROP_DIVK || op == TKT_TIROP_RDIVK) { fn = "tka_idiv64"; needs_L = 1; }
        else if (op == TKT_TIROP_IDIV || op == TKT_TIROP_IDIVK) { fn = "tka_ifloordiv64"; needs_L = 1; }
        else if (op == TKT_TIROP_MOD || op == TKT_TIROP_MODK) { fn = "tka_imod64"; needs_L = 1; }

        emitf(b, "%s(%s", fn, needs_L ? "L, " : "");
        if (is_rev) emit_const_scalar(b, kc);
        else emit_read_scalar(b, p, in->b, TKT_TIR_INT);
        emitf(b, ", ");
        if (is_rev) emit_read_scalar(b, p, in->b, TKT_TIR_INT);
        else if (is_k) emit_const_scalar(b, kc);
        else emit_read_scalar(b, p, in->c, TKT_TIR_INT);
        emitf(b, ")");
        return;
    }

    if (ty == TKT_TIR_VECTOR) {
        int b_vec = (p->reg_ty[in->b] == TKT_TIR_VECTOR) || (p->has_fast_abi && scalar_mask_has(p, in->b, TKT_TIR_VECTOR));
        int b_dbl = (p->reg_ty[in->b] == TKT_TIR_DOUBLE) || (p->has_fast_abi && scalar_mask_has(p, in->b, TKT_TIR_DOUBLE));
        int c_vec = is_k ? (kc->kind == TKT_TIR_KVECTOR)
                         : ((p->reg_ty[in->c] == TKT_TIR_VECTOR) || (p->has_fast_abi && scalar_mask_has(p, in->c, TKT_TIR_VECTOR)));
        int c_dbl = is_k ? (kc->kind == TKT_TIR_KNUMBER)
                         : ((p->reg_ty[in->c] == TKT_TIR_DOUBLE) || (p->has_fast_abi && scalar_mask_has(p, in->c, TKT_TIR_DOUBLE)));
        uint8_t bty, cty;
        if (op == TKT_TIROP_ADD || op == TKT_TIROP_SUB || op == TKT_TIROP_ADDK || op == TKT_TIROP_SUBK) {
            bty = TKT_TIR_VECTOR;
            cty = TKT_TIR_VECTOR;
        } else if (b_vec && c_dbl && !c_vec) {
            bty = TKT_TIR_VECTOR;
            cty = TKT_TIR_DOUBLE;
        } else if (b_dbl && !b_vec && c_vec) {
            bty = TKT_TIR_DOUBLE;
            cty = TKT_TIR_VECTOR;
        } else {
            bty = TKT_TIR_VECTOR;
            cty = TKT_TIR_VECTOR;
        }
        if (is_rev) {
            /* scalar / vector */
            emitf(b, "tka_v3_rdivs(");
            emit_const_scalar(b, kc);
            emitf(b, ", ");
            emit_read_scalar(b, p, in->b, TKT_TIR_VECTOR);
            emitf(b, ")");
            return;
        }
        if (bty == TKT_TIR_VECTOR && cty == TKT_TIR_VECTOR) {
            const char *fn = "tka_v3_add";
            if (op == TKT_TIROP_SUB || op == TKT_TIROP_SUBK) fn = "tka_v3_sub";
            else if (op == TKT_TIROP_MUL || op == TKT_TIROP_MULK) fn = "tka_v3_mul";
            else if (op == TKT_TIROP_DIV || op == TKT_TIROP_DIVK) fn = "tka_v3_div";
            else if (op == TKT_TIROP_IDIV || op == TKT_TIROP_IDIVK) fn = "tka_v3_idiv";
            emitf(b, "%s(", fn);
            emit_read_scalar(b, p, in->b, TKT_TIR_VECTOR);
            emitf(b, ", ");
            if (is_k) emit_const_scalar(b, kc);
            else emit_read_scalar(b, p, in->c, TKT_TIR_VECTOR);
            emitf(b, ")");
            return;
        }
        if (bty == TKT_TIR_VECTOR && cty == TKT_TIR_DOUBLE) {
            const char *fn = (op == TKT_TIROP_DIV || op == TKT_TIROP_DIVK) ? "tka_v3_divs"
                           : (op == TKT_TIROP_IDIV || op == TKT_TIROP_IDIVK) ? "tka_v3_idivs" : "tka_v3_muls";
            emitf(b, "%s(", fn);
            emit_read_scalar(b, p, in->b, TKT_TIR_VECTOR);
            emitf(b, ", ");
            if (is_k) emit_const_scalar(b, kc);
            else emit_read_scalar(b, p, in->c, TKT_TIR_DOUBLE);
            emitf(b, ")");
            return;
        }
        if (bty == TKT_TIR_DOUBLE && cty == TKT_TIR_VECTOR) {
            if (op == TKT_TIROP_DIV || op == TKT_TIROP_DIVK) {
                emitf(b, "tka_v3_rdivs(");
                emit_read_scalar(b, p, in->b, TKT_TIR_DOUBLE);
                emitf(b, ", ");
                if (is_k) emit_const_scalar(b, kc);
                else emit_read_scalar(b, p, in->c, TKT_TIR_VECTOR);
                emitf(b, ")");
            } else {
                emitf(b, "tka_v3_muls(");
                if (is_k) emit_const_scalar(b, kc);
                else emit_read_scalar(b, p, in->c, TKT_TIR_VECTOR);
                emitf(b, ", ");
                emit_read_scalar(b, p, in->b, TKT_TIR_DOUBLE);
                emitf(b, ")");
            }
            return;
        }
    }
}

static void emit_math_call_expr(Buf *b, const tkt_TirProto *p, const tkt_TirInst *in)
{
    uint8_t a = in->a;
    switch (in->math_op) {
    case TKT_MATH_ABS:     emitf(b, "fabs("); emit_read_scalar(b, p, (uint8_t)(a + 1), TKT_TIR_DOUBLE); emitf(b, ")"); break;
    case TKT_MATH_FLOOR:   emitf(b, "floor("); emit_read_scalar(b, p, (uint8_t)(a + 1), TKT_TIR_DOUBLE); emitf(b, ")"); break;
    case TKT_MATH_CEIL:    emitf(b, "ceil("); emit_read_scalar(b, p, (uint8_t)(a + 1), TKT_TIR_DOUBLE); emitf(b, ")"); break;
    case TKT_MATH_ROUND:   emitf(b, "round("); emit_read_scalar(b, p, (uint8_t)(a + 1), TKT_TIR_DOUBLE); emitf(b, ")"); break;
    case TKT_MATH_SQRT:    emitf(b, "sqrt("); emit_read_scalar(b, p, (uint8_t)(a + 1), TKT_TIR_DOUBLE); emitf(b, ")"); break;
    case TKT_MATH_SIN:     emitf(b, "sin("); emit_read_scalar(b, p, (uint8_t)(a + 1), TKT_TIR_DOUBLE); emitf(b, ")"); break;
    case TKT_MATH_COS:     emitf(b, "cos("); emit_read_scalar(b, p, (uint8_t)(a + 1), TKT_TIR_DOUBLE); emitf(b, ")"); break;
    case TKT_MATH_TAN:     emitf(b, "tan("); emit_read_scalar(b, p, (uint8_t)(a + 1), TKT_TIR_DOUBLE); emitf(b, ")"); break;
    case TKT_MATH_ASIN:    emitf(b, "asin("); emit_read_scalar(b, p, (uint8_t)(a + 1), TKT_TIR_DOUBLE); emitf(b, ")"); break;
    case TKT_MATH_ACOS:    emitf(b, "acos("); emit_read_scalar(b, p, (uint8_t)(a + 1), TKT_TIR_DOUBLE); emitf(b, ")"); break;
    case TKT_MATH_ATAN:    emitf(b, "atan("); emit_read_scalar(b, p, (uint8_t)(a + 1), TKT_TIR_DOUBLE); emitf(b, ")"); break;
    case TKT_MATH_EXP:     emitf(b, "exp("); emit_read_scalar(b, p, (uint8_t)(a + 1), TKT_TIR_DOUBLE); emitf(b, ")"); break;
    case TKT_MATH_LOG:     emitf(b, "log("); emit_read_scalar(b, p, (uint8_t)(a + 1), TKT_TIR_DOUBLE); emitf(b, ")"); break;
    case TKT_MATH_SIGN:    emitf(b, "tka_fsign("); emit_read_scalar(b, p, (uint8_t)(a + 1), TKT_TIR_DOUBLE); emitf(b, ")"); break;
    case TKT_MATH_ATAN2:
        emitf(b, "atan2("); emit_read_scalar(b, p, (uint8_t)(a + 1), TKT_TIR_DOUBLE);
        emitf(b, ", "); emit_read_scalar(b, p, (uint8_t)(a + 2), TKT_TIR_DOUBLE); emitf(b, ")"); break;
    case TKT_MATH_POW:
        emitf(b, "tka_fpow("); emit_read_scalar(b, p, (uint8_t)(a + 1), TKT_TIR_DOUBLE);
        emitf(b, ", "); emit_read_scalar(b, p, (uint8_t)(a + 2), TKT_TIR_DOUBLE); emitf(b, ")"); break;
    case TKT_MATH_MIN2:
        emitf(b, "tka_fmin2("); emit_read_scalar(b, p, (uint8_t)(a + 1), TKT_TIR_DOUBLE);
        emitf(b, ", "); emit_read_scalar(b, p, (uint8_t)(a + 2), TKT_TIR_DOUBLE); emitf(b, ")"); break;
    case TKT_MATH_MAX2:
        emitf(b, "tka_fmax2("); emit_read_scalar(b, p, (uint8_t)(a + 1), TKT_TIR_DOUBLE);
        emitf(b, ", "); emit_read_scalar(b, p, (uint8_t)(a + 2), TKT_TIR_DOUBLE); emitf(b, ")"); break;
    case TKT_MATH_CLAMPED:
        emitf(b, "tka_fclamped("); emit_read_scalar(b, p, (uint8_t)(a + 1), TKT_TIR_DOUBLE);
        emitf(b, ", "); emit_read_scalar(b, p, (uint8_t)(a + 2), TKT_TIR_DOUBLE);
        emitf(b, ", "); emit_read_scalar(b, p, (uint8_t)(a + 3), TKT_TIR_DOUBLE); emitf(b, ")"); break;
    default:
        emitf(b, "0.0");
        break;
    }
}

static uint8_t *compute_bb_used(const tkt_TirProto *p)
{
    uint8_t *bb_used = (uint8_t *)calloc(p->nblocks, 1);
    uint32_t bi, ii;
    if (!bb_used)
        return NULL;
    for (bi = 0; bi < p->nblocks; bi++) {
        const tkt_TirBlock *blk = &p->blocks[bi];
        for (ii = 0; ii < blk->ninsts; ii++) {
            const tkt_TirInst *in = &p->insts[blk->first_inst + ii];
            switch (in->op) {
            case TKT_TIROP_KBOOL:
                if (in->c != 0 && in->imm >= 0 && (uint32_t)in->imm < p->nblocks)
                    bb_used[in->imm] = 1;
                break;
            case TKT_TIROP_JMP:
            case TKT_TIROP_LOOP:
            case TKT_TIROP_JT:
            case TKT_TIROP_JF:
            case TKT_TIROP_JNIL:
            case TKT_TIROP_JNNIL:
            case TKT_TIROP_JEQ:
            case TKT_TIROP_JNE:
            case TKT_TIROP_JLT:
            case TKT_TIROP_JLE:
            case TKT_TIROP_JNLT:
            case TKT_TIROP_JNLE:
            case TKT_TIROP_JEQK:
            case TKT_TIROP_JNEK:
            case TKT_TIROP_BUILTIN:
            case TKT_TIROP_NFORPREP:
            case TKT_TIROP_NFORLOOP:
            case TKT_TIROP_RFORPREP:
            case TKT_TIROP_RFORLOOP:
            case TKT_TIROP_RFORLOOPX:
            case TKT_TIROP_AFORPREP:
            case TKT_TIROP_AFORLOOP:
            case TKT_TIROP_GFORPREP:
            case TKT_TIROP_GFORLOOP:
            case TKT_TIROP_TRY:
                if (in->imm >= 0 && (uint32_t)in->imm < p->nblocks)
                    bb_used[in->imm] = 1;
                break;
            case TKT_TIROP_JTABLE: {
                const tkt_TirConst *kc = &p->consts[in->imm];
                uint32_t j;
                for (j = 0; j < kc->u.jumps.nentries; j++) {
                    if (kc->u.jumps.entries[j].target_bb < p->nblocks)
                        bb_used[kc->u.jumps.entries[j].target_bb] = 1;
                }
                break;
            }
            default:
                break;
            }
        }
    }
    return bb_used;
}

static void emit_fast_sig(Buf *b, const tkt_TirProto *p, const char *name_prefix)
{
    uint32_t i;
    int first = 1;
    emitf(b, "%s ", p->is_inline_leaf ? "static inline" : "static");
    if (p->nrets == 1)
        emit_c_type_ext(b, p->ret_ty, p->ret_struct, 0);
    else
        emitf(b, "void");
    emitf(b, " %sp%u_fast(", name_prefix ? name_prefix : "", (unsigned)p->id);
    if (p->fast_needs_L) {
        emitf(b, "tk_State *L");
        first = 0;
    }
    if (p->is_recursive) {
        emitf(b, "%sint _depth", first ? "" : ", ");
        first = 0;
    }
    for (i = 0; i < p->nparams; i++) {
        emitf(b, "%s", first ? "" : ", ");
        emit_c_type_ext(b, p->param_ty[i], p->param_struct[i], 1);
        if (p->param_ty[i] == TKT_TIR_STRUCT)
            emitf(b, "p%d_r%u", (int)p->param_struct[i], (unsigned)i);
        else
            emitf(b, " %s%u", reg_prefix(p->param_ty[i]), (unsigned)i);
        first = 0;
    }
    if (first)
        emitf(b, "void");
    emitf(b, ")");
}

static void emit_direct_call_stmt(Buf *b, const tkt_TirModule *m, const tkt_TirProto *p,
                                  const tkt_TirInst *in, int in_fast_body)
{
    const tkt_TirProto *tp = &m->protos[in->direct_proto];
    uint8_t a = in->a;
    int is_multret = (in->c == 0);
    uint8_t nres = is_multret ? tp->nrets : (uint8_t)(in->c - 1u);
    uint32_t i;
    int first = 1;

    emitf(b, "    ");
    if (nres == 1 && tp->nrets == 1) {
        if (!is_multret && tp->ret_ty == TKT_TIR_STRUCT && tp->ret_struct >= 0 &&
            (in_fast_body || (tp->ret_struct < 64 && (p->reg_val_mask[a] & (1ULL << (unsigned)tp->ret_struct)))))
            emitf(b, "s%d_r%u = ", (int)tp->ret_struct, (unsigned)a);
        else if (!is_multret && (in_fast_body || p->reg_is_unboxed[a]))
            emitf(b, "%s%u = ", reg_prefix(tp->ret_ty), (unsigned)a);
        else if (tp->ret_ty == TKT_TIR_STRUCT && tp->ret_struct >= 0)
            emitf(b, "{ tork_s_%d _sr = ", (int)tp->ret_struct);
        else {
            switch (tp->ret_ty) {
            case TKT_TIR_DOUBLE: emitf(b, "tki_setnum(base + %u, ", (unsigned)a); break;
            case TKT_TIR_INT:    emitf(b, "tki_setint(base + %u, ", (unsigned)a); break;
            case TKT_TIR_BOOL:   emitf(b, "tki_setbool(base + %u, ", (unsigned)a); break;
            case TKT_TIR_VECTOR: emitf(b, "tka_v3_box(base + %u, ", (unsigned)a); break;
            default: break;
            }
        }
    }
    emitf(b, "p%u_fast(", (unsigned)tp->id);
    if (tp->fast_needs_L) {
        emitf(b, "L");
        first = 0;
    }
    if (tp->is_recursive) {
        emitf(b, "%s%s", first ? "" : ", ", (in_fast_body && p->is_recursive) ? "_depth + 1" : "0");
        first = 0;
    }
    for (i = 0; i < tp->nparams; i++) {
        uint8_t ar = (uint8_t)(a + 1u + i);
        emitf(b, "%s", first ? "" : ", ");
        if (tp->param_ty[i] == TKT_TIR_PACKED_ARRAY) {
            if (p->reg_pa_struct[ar] == tp->param_struct[i])
                emitf(b, "pa_r%u", (unsigned)ar);
            else
                emitf(b, "tka_packed_check(base + %u, 0x%08xU)", (unsigned)ar, (unsigned)struct_type_hash(m, tp->param_struct[i]));
        } else if (tp->param_ty[i] == TKT_TIR_STRUCT) {
            int16_t psid = tp->param_struct[i];
            if ((in->struct_is_ptr & (1u << i)) != 0)
                emitf(b, "p%d_r%u", (int)psid, (unsigned)ar);
            else
                emitf(b, "&s%d_r%u", (int)psid, (unsigned)ar);
        } else {
            emit_read_scalar(b, p, ar, tp->param_ty[i]);
        }
        first = 0;
    }
    emitf(b, ")");
    if (nres == 1 && tp->nrets == 1 && !in_fast_body &&
        (is_multret || (!(tp->ret_ty == TKT_TIR_STRUCT && tp->ret_struct >= 0 && tp->ret_struct < 64 &&
          (p->reg_val_mask[a] & (1ULL << (unsigned)tp->ret_struct))) && !p->reg_is_unboxed[a]))) {
        if (tp->ret_ty == TKT_TIR_STRUCT && tp->ret_struct >= 0) {
            emitf(b, "; tk_Value *_ts = L->top; tka_box_s%d(L, &_sr); base = L->stack + L->ci->base; base[%u] = *(L->top - 1); L->top = _ts; }",
                  (int)tp->ret_struct, (unsigned)a);
        } else {
            emitf(b, ")");
        }
    }
    emitf(b, ";\n");
    if (is_multret) {
        if (!in_fast_body && tp->fast_needs_L)
            emit_reload_base(b);
        emitf(b, "    L->top = base + %u;\n", (unsigned)(a + tp->nrets));
        return;
    }
    if (nres == 1 && tp->nrets == 0 && !in_fast_body && !p->reg_is_unboxed[a])
        emitf(b, "    tki_setnil(base + %u);\n", (unsigned)a);
    if (!in_fast_body && tp->fast_needs_L)
        emit_reload_base(b);
}

static void emit_extern_call_stmt(Buf *b, const tkt_TirModule *m, const tkt_TirProto *p,
                                  const tkt_TirInst *in, int in_fast_body)
{
    const tkt_TirExtern *ef = &m->externs[in->extern_id];
    uint8_t a = in->a;
    int is_multret = (in->c == 0);
    uint8_t nres = is_multret ? ef->nrets : (uint8_t)(in->c - 1u);
    uint32_t i;
    int first = 1;

    emitf(b, "    ");
    if (nres == 1 && ef->nrets == 1) {
        if (!is_multret && (in_fast_body || p->reg_is_unboxed[a]))
            emitf(b, "%s%u = ", reg_prefix(ef->ret_type), (unsigned)a);
        else {
            switch (ef->ret_type) {
            case TKT_TIR_DOUBLE: emitf(b, "tki_setnum(base + %u, ", (unsigned)a); break;
            case TKT_TIR_INT:    emitf(b, "tki_setint(base + %u, ", (unsigned)a); break;
            case TKT_TIR_BOOL:   emitf(b, "tki_setbool(base + %u, ", (unsigned)a); break;
            case TKT_TIR_VECTOR: emitf(b, "tka_v3_box(base + %u, ", (unsigned)a); break;
            default: break;
            }
        }
    }
    emitf(b, "%s(", ef->c_symbol);
    if (ef->pass_state) {
        emitf(b, "L");
        first = 0;
    }
    for (i = 0; i < ef->nparams; i++) {
        emitf(b, "%s", first ? "" : ", ");
        emit_read_scalar(b, p, (uint8_t)(a + 1u + i), ef->param_types[i]);
        first = 0;
    }
    emitf(b, ")");
    if (nres == 1 && ef->nrets == 1 && !in_fast_body && (is_multret || !p->reg_is_unboxed[a]))
        emitf(b, ")");
    emitf(b, ";\n");
    if (is_multret) {
        if (!in_fast_body && (ef->pass_state || !ef->is_nothrow))
            emit_reload_base(b);
        emitf(b, "    L->top = base + %u;\n", (unsigned)(a + ef->nrets));
        return;
    }
    if (nres == 1 && ef->nrets == 0 && !in_fast_body && !p->reg_is_unboxed[a])
        emitf(b, "    tki_setnil(base + %u);\n", (unsigned)a);
    if (!in_fast_body && (ef->pass_state || !ef->is_nothrow))
        emit_reload_base(b);
}

/* ---- Emit pure unboxed fast-ABI body (p<id>_fast) ---- */

static void emit_fast_proto(const tkt_TirModule *m, const tkt_TirProto *p,
                            const char *name_prefix, Buf *b)
{
    uint32_t r, bi, ii;
    uint8_t *bb_used = compute_bb_used(p);
    if (!bb_used) {
        b->failed = 1;
        return;
    }

    emit_fast_sig(b, p, name_prefix);
    emitf(b, "\n{\n");
    if (p->is_recursive) {
        emitf(b, "    if (tki_unlikely(_depth > 12000)) { tka_stack_overflow(L); ");
        if (p->nrets == 0)
            emitf(b, "return; }\n");
        else if (p->ret_ty == TKT_TIR_VECTOR)
            emitf(b, "return tka_v3_make(0.0f, 0.0f, 0.0f); }\n");
        else if (p->ret_ty == TKT_TIR_STRUCT && p->ret_struct >= 0)
            emitf(b, "return tka_init_s%d(); }\n", (int)p->ret_struct);
        else
            emitf(b, "return 0; }\n");
    }
    if (p->fast_needs_L)
        emitf(b, "    (void)L;\n");
    for (r = 0; r < p->maxregs; r++) {
        uint8_t mask = p->reg_scalar_mask[r];
        uint32_t sid;
        if ((mask & 1u) && !(r < p->nparams && p->param_ty[r] == TKT_TIR_DOUBLE))
            emitf(b, "    double d_r%u = 0.0;\n", (unsigned)r);
        if ((mask & 2u) && !(r < p->nparams && p->param_ty[r] == TKT_TIR_INT))
            emitf(b, "    int64_t i_r%u = 0;\n", (unsigned)r);
        if ((mask & 4u) && !(r < p->nparams && p->param_ty[r] == TKT_TIR_BOOL))
            emitf(b, "    int b_r%u = 0;\n", (unsigned)r);
        if ((mask & 8u) && !(r < p->nparams && p->param_ty[r] == TKT_TIR_VECTOR))
            emitf(b, "    tka_Vec3 v_r%u = {0.0f, 0.0f, 0.0f};\n", (unsigned)r);
        for (sid = 0; sid < m->nstructs && sid < 64; sid++) {
            if (p->reg_val_mask[r] & (1ULL << sid))
                emitf(b, "    tork_s_%u s%u_r%u = tka_init_s%u();\n", (unsigned)sid, (unsigned)sid, (unsigned)r, (unsigned)sid);
            if ((p->reg_ptr_mask[r] & (1ULL << sid)) &&
                !(r < p->nparams && p->param_ty[r] == TKT_TIR_STRUCT && p->param_struct[r] == (int16_t)sid))
                emitf(b, "    tork_s_%u *p%u_r%u = NULL;\n", (unsigned)sid, (unsigned)sid, (unsigned)r);
        }
        if (p->reg_pa_struct[r] >= 0 && !(r < p->nparams && p->param_ty[r] == TKT_TIR_PACKED_ARRAY))
            emitf(b, "    tka_PackedArr *pa_r%u = NULL;\n", (unsigned)r);
    }
    for (r = 0; r < p->maxregs; r++) {
        uint8_t mask = p->reg_scalar_mask[r];
        uint32_t sid;
        if ((mask & 1u) || (r < p->nparams && p->param_ty[r] == TKT_TIR_DOUBLE)) emitf(b, "    (void)d_r%u;\n", (unsigned)r);
        if ((mask & 2u) || (r < p->nparams && p->param_ty[r] == TKT_TIR_INT))    emitf(b, "    (void)i_r%u;\n", (unsigned)r);
        if ((mask & 4u) || (r < p->nparams && p->param_ty[r] == TKT_TIR_BOOL))   emitf(b, "    (void)b_r%u;\n", (unsigned)r);
        if ((mask & 8u) || (r < p->nparams && p->param_ty[r] == TKT_TIR_VECTOR)) emitf(b, "    (void)v_r%u;\n", (unsigned)r);
        for (sid = 0; sid < m->nstructs && sid < 64; sid++) {
            if (p->reg_val_mask[r] & (1ULL << sid))
                emitf(b, "    (void)s%u_r%u;\n", (unsigned)sid, (unsigned)r);
            if ((p->reg_ptr_mask[r] & (1ULL << sid)) ||
                (r < p->nparams && p->param_ty[r] == TKT_TIR_STRUCT && p->param_struct[r] == (int16_t)sid))
                emitf(b, "    (void)p%u_r%u;\n", (unsigned)sid, (unsigned)r);
        }
        if (p->reg_pa_struct[r] >= 0 || (r < p->nparams && p->param_ty[r] == TKT_TIR_PACKED_ARRAY))
            emitf(b, "    (void)pa_r%u;\n", (unsigned)r);
    }

    for (bi = 0; bi < p->nblocks; bi++) {
        const tkt_TirBlock *blk = &p->blocks[bi];
        if (bb_used[bi])
            emitf(b, "bb_%u:\n", (unsigned)bi);
        for (ii = 0; ii < blk->ninsts; ii++) {
            const tkt_TirInst *in = &p->insts[blk->first_inst + ii];
            switch (in->op) {
            case TKT_TIROP_NOP:
            case TKT_TIROP_UGET:
            case TKT_TIROP_GGET:
            case TKT_TIROP_GPATH:
            case TKT_TIROP_KNIL:
                break;
            case TKT_TIROP_BUILTIN:
                if (in->ty == TKT_TIR_VECTOR) {
                    emitf(b, "    v_r%u = tka_v3_make((float)d_r%u, (float)d_r%u, (float)d_r%u);\n",
                          (unsigned)in->a, (unsigned)(in->a + 1), (unsigned)(in->a + 2), (unsigned)(in->a + 3));
                    emitf(b, "    goto bb_%d;\n", (int)in->imm);
                }
                break;
            case TKT_TIROP_MOV:
                if (in->ty == TKT_TIR_DOUBLE || in->ty == TKT_TIR_INT ||
                    in->ty == TKT_TIR_BOOL || in->ty == TKT_TIR_VECTOR ||
                    in->ty == TKT_TIR_PACKED_ARRAY) {
                    emitf(b, "    %s%u = %s%u;\n",
                          reg_prefix(in->ty), (unsigned)in->a,
                          reg_prefix(in->ty), (unsigned)in->b);
                } else if (in->ty == TKT_TIR_STRUCT && in->struct_id >= 0) {
                    if (in->struct_is_ptr)
                        emitf(b, "    p%d_r%u = p%d_r%u;\n", (int)in->struct_id, (unsigned)in->a, (int)in->struct_id, (unsigned)in->b);
                    else
                        emitf(b, "    s%d_r%u = s%d_r%u;\n", (int)in->struct_id, (unsigned)in->a, (int)in->struct_id, (unsigned)in->b);
                }
                break;
            case TKT_TIROP_TOBJ:
                if (in->ty == TKT_TIR_STRUCT && in->struct_id >= 0)
                    emitf(b, "    s%d_r%u = tka_init_s%d();\n", (int)in->struct_id, (unsigned)in->a, (int)in->struct_id);
                break;
            case TKT_TIROP_TGET:
                if (in->ty == TKT_TIR_STRUCT && in->struct_id >= 0)
                    emitf(b, "    p%d_r%u = &((tork_s_%d *)pa_r%u->data)[tka_packed_idx(L, pa_r%u, d_r%u)];\n",
                          (int)in->struct_id, (unsigned)in->a, (int)in->struct_id,
                          (unsigned)in->b, (unsigned)in->b, (unsigned)in->c);
                break;
            case TKT_TIROP_TGETN:
                if (in->ty == TKT_TIR_STRUCT && in->struct_id >= 0)
                    emitf(b, "    p%d_r%u = &((tork_s_%d *)pa_r%u->data)[tka_packed_idx_u(L, pa_r%u, %uU)];\n",
                          (int)in->struct_id, (unsigned)in->a, (int)in->struct_id,
                          (unsigned)in->b, (unsigned)in->b, (unsigned)in->c + 1u);
                break;
            case TKT_TIROP_TSET:
                if (in->ty == TKT_TIR_STRUCT && in->struct_id >= 0) {
                    emitf(b, "    ((tork_s_%d *)pa_r%u->data)[tka_packed_idx(L, pa_r%u, d_r%u)] = %s%d_r%u;\n",
                          (int)in->struct_id, (unsigned)in->b, (unsigned)in->b, (unsigned)in->c,
                          in->struct_is_ptr ? "*p" : "s", (int)in->struct_id, (unsigned)in->a);
                }
                break;
            case TKT_TIROP_TSETN:
                if (in->ty == TKT_TIR_STRUCT && in->struct_id >= 0) {
                    emitf(b, "    ((tork_s_%d *)pa_r%u->data)[tka_packed_idx_u(L, pa_r%u, %uU)] = %s%d_r%u;\n",
                          (int)in->struct_id, (unsigned)in->b, (unsigned)in->b, (unsigned)in->c + 1u,
                          in->struct_is_ptr ? "*p" : "s", (int)in->struct_id, (unsigned)in->a);
                }
                break;
            case TKT_TIROP_TGETF:
                if (in->struct_id == -2 && in->field_idx >= 0 && in->field_idx <= 2) {
                    static const char vcomp[3] = {'x', 'y', 'z'};
                    emitf(b, "    d_r%u = (double)v_r%u.%c;\n",
                          (unsigned)in->a, (unsigned)in->b, vcomp[in->field_idx]);
                } else if (in->struct_id >= 0 && in->field_idx >= 0) {
                    const tkt_TirStruct *ts = &m->structs[in->struct_id];
                    const tkt_TirStructField *fld = &ts->fields[in->field_idx];
                    if (in->ty == TKT_TIR_STRUCT && fld->nested_sid >= 0) {
                        if (fld->nested_sid < 64 && (p->reg_ptr_mask[in->a] & (1ULL << (unsigned)fld->nested_sid)))
                            emitf(b, "    p%d_r%u = &", (int)fld->nested_sid, (unsigned)in->a);
                        else
                            emitf(b, "    s%d_r%u = ", (int)fld->nested_sid, (unsigned)in->a);
                    } else {
                        emitf(b, "    %s%u = ", reg_prefix(in->ty), (unsigned)in->a);
                    }
                    emitf(b, "%s%d_r%u%s",
                          in->struct_is_ptr ? "p" : "s", (int)in->struct_id, (unsigned)in->b,
                          in->struct_is_ptr ? "->" : ".");
                    emit_c_field_name(b, fld->name);
                    emitf(b, ";\n");
                }
                break;
            case TKT_TIROP_TSETF:
                if (in->struct_id >= 0 && in->field_idx >= 0) {
                    const tkt_TirStruct *ts = &m->structs[in->struct_id];
                    const tkt_TirStructField *fld = &ts->fields[in->field_idx];
                    emitf(b, "    %s%d_r%u%s",
                          (in->struct_is_ptr & 1u) ? "p" : "s", (int)in->struct_id, (unsigned)in->b,
                          (in->struct_is_ptr & 1u) ? "->" : ".");
                    emit_c_field_name(b, fld->name);
                    if (in->ty == TKT_TIR_STRUCT && fld->nested_sid >= 0) {
                        if ((in->struct_is_ptr & 2u) != 0)
                            emitf(b, " = *p%d_r%u;\n", (int)fld->nested_sid, (unsigned)in->a);
                        else
                            emitf(b, " = s%d_r%u;\n", (int)fld->nested_sid, (unsigned)in->a);
                    } else {
                        emitf(b, " = %s%u;\n", reg_prefix(in->ty), (unsigned)in->a);
                    }
                }
                break;
            case TKT_TIROP_LEN:
                if (in->packed_op == TKT_PACKED_COUNT)
                    emitf(b, "    d_r%u = (double)pa_r%u->len;\n", (unsigned)in->a, (unsigned)in->b);
                break;
            case TKT_TIROP_SELF:
                if (in->packed_op != TKT_PACKED_NONE) {
                    emitf(b, "    pa_r%u = pa_r%u;\n", (unsigned)(in->a + 1u), (unsigned)in->b);
                } else if (in->direct_proto >= 0 && in->struct_id >= 0) {
                    if (in->struct_is_ptr)
                        emitf(b, "    p%d_r%u = p%d_r%u;\n", (int)in->struct_id, (unsigned)(in->a + 1u), (int)in->struct_id, (unsigned)in->b);
                    else
                        emitf(b, "    p%d_r%u = &s%d_r%u;\n", (int)in->struct_id, (unsigned)(in->a + 1u), (int)in->struct_id, (unsigned)in->b);
                }
                break;
            case TKT_TIROP_KBOOL:
                emitf(b, "    b_r%u = %u;\n", (unsigned)in->a, (unsigned)(in->b != 0));
                if (in->c != 0)
                    emitf(b, "    goto bb_%d;\n", (int)in->imm);
                break;
            case TKT_TIROP_KNUM:
                emitf(b, "    d_r%u = (double)%d;\n", (unsigned)in->a, (int)in->imm);
                break;
            case TKT_TIROP_KCONST:
                if (in->ty == TKT_TIR_DOUBLE || in->ty == TKT_TIR_INT ||
                    in->ty == TKT_TIR_BOOL || in->ty == TKT_TIR_VECTOR) {
                    emitf(b, "    %s%u = ", reg_prefix(in->ty), (unsigned)in->a);
                    emit_const_scalar(b, &p->consts[in->imm]);
                    emitf(b, ";\n");
                }
                break;
            case TKT_TIROP_ADD: case TKT_TIROP_SUB: case TKT_TIROP_MUL:
            case TKT_TIROP_DIV: case TKT_TIROP_MOD: case TKT_TIROP_POW:
            case TKT_TIROP_IDIV:
                emitf(b, "    %s%u = ", reg_prefix(in->ty), (unsigned)in->a);
                emit_unboxed_arith_expr(b, p, in, 0, 0);
                emitf(b, ";\n");
                break;
            case TKT_TIROP_ADDK: case TKT_TIROP_SUBK: case TKT_TIROP_MULK:
            case TKT_TIROP_DIVK: case TKT_TIROP_MODK: case TKT_TIROP_POWK:
            case TKT_TIROP_IDIVK:
                emitf(b, "    %s%u = ", reg_prefix(in->ty), (unsigned)in->a);
                emit_unboxed_arith_expr(b, p, in, 1, 0);
                emitf(b, ";\n");
                break;
            case TKT_TIROP_RSUBK: case TKT_TIROP_RDIVK:
                emitf(b, "    %s%u = ", reg_prefix(in->ty), (unsigned)in->a);
                emit_unboxed_arith_expr(b, p, in, 1, 1);
                emitf(b, ";\n");
                break;
            case TKT_TIROP_NEG:
                if (in->ty == TKT_TIR_DOUBLE)
                    emitf(b, "    d_r%u = -d_r%u;\n", (unsigned)in->a, (unsigned)in->b);
                else if (in->ty == TKT_TIR_INT)
                    emitf(b, "    i_r%u = tka_ineg(i_r%u);\n", (unsigned)in->a, (unsigned)in->b);
                else if (in->ty == TKT_TIR_VECTOR)
                    emitf(b, "    v_r%u = tka_v3_neg(v_r%u);\n", (unsigned)in->a, (unsigned)in->b);
                break;
            case TKT_TIROP_NOT:
                if (p->reg_ty[in->b] == TKT_TIR_BOOL)
                    emitf(b, "    b_r%u = !b_r%u;\n", (unsigned)in->a, (unsigned)in->b);
                else
                    emitf(b, "    b_r%u = 0;\n", (unsigned)in->a);
                break;
            case TKT_TIROP_ISTYPE: {
                int match = (p->reg_ty[in->b] == TKT_TIR_DOUBLE && in->c == 2) ||
                            (p->reg_ty[in->b] == TKT_TIR_INT && in->c == 3) ||
                            (p->reg_ty[in->b] == TKT_TIR_BOOL && in->c == 1) ||
                            (p->reg_ty[in->b] == TKT_TIR_VECTOR && in->c == 4);
                emitf(b, "    b_r%u = %d;\n", (unsigned)in->a, match);
                break;
            }
            case TKT_TIROP_JMP:
            case TKT_TIROP_LOOP:
                emitf(b, "    goto bb_%d;\n", (int)in->imm);
                break;
            case TKT_TIROP_JT:
                if (in->ty == TKT_TIR_BOOL)
                    emitf(b, "    if (b_r%u) goto bb_%d;\n", (unsigned)in->a, (int)in->imm);
                else
                    emitf(b, "    goto bb_%d;\n", (int)in->imm);
                break;
            case TKT_TIROP_JF:
                if (in->ty == TKT_TIR_BOOL)
                    emitf(b, "    if (!b_r%u) goto bb_%d;\n", (unsigned)in->a, (int)in->imm);
                break;
            case TKT_TIROP_JNIL:
                break; /* scalar is never nil */
            case TKT_TIROP_JNNIL:
                emitf(b, "    goto bb_%d;\n", (int)in->imm);
                break;
            case TKT_TIROP_JEQ:
            case TKT_TIROP_JNE:
            case TKT_TIROP_JLT:
            case TKT_TIROP_JLE:
            case TKT_TIROP_JNLT:
            case TKT_TIROP_JNLE: {
                const char *pf = reg_prefix(in->ty);
                if (in->ty == TKT_TIR_VECTOR) {
                    emitf(b, "    if (%stka_v3_eq(v_r%u, v_r%u)) goto bb_%d;\n",
                          in->op == TKT_TIROP_JNE ? "!" : "",
                          (unsigned)in->a, (unsigned)in->b, (int)in->imm);
                } else {
                    const char *opstr = "==";
                    int neg = 0;
                    if (in->op == TKT_TIROP_JEQ) opstr = "==";
                    else if (in->op == TKT_TIROP_JNE) opstr = "!=";
                    else if (in->op == TKT_TIROP_JLT) opstr = "<";
                    else if (in->op == TKT_TIROP_JLE) opstr = "<=";
                    else if (in->op == TKT_TIROP_JNLT) { opstr = "<"; neg = 1; }
                    else if (in->op == TKT_TIROP_JNLE) { opstr = "<="; neg = 1; }
                    if (neg)
                        emitf(b, "    if (!(%s%u %s %s%u)) goto bb_%d;\n",
                              pf, (unsigned)in->a, opstr, pf, (unsigned)in->b, (int)in->imm);
                    else
                        emitf(b, "    if (%s%u %s %s%u) goto bb_%d;\n",
                              pf, (unsigned)in->a, opstr, pf, (unsigned)in->b, (int)in->imm);
                }
                break;
            }
            case TKT_TIROP_JEQK:
            case TKT_TIROP_JNEK: {
                uint8_t ty = in->ty;
                if (ty == TKT_TIR_VECTOR) {
                    emitf(b, "    if (%stka_v3_eq(v_r%u, ",
                          in->op == TKT_TIROP_JNEK ? "!" : "", (unsigned)in->a);
                    emit_const_scalar(b, &p->consts[in->extra]);
                    emitf(b, ")) goto bb_%d;\n", (int)in->imm);
                } else {
                    emitf(b, "    if (%s%u %s ", reg_prefix(ty), (unsigned)in->a,
                          in->op == TKT_TIROP_JEQK ? "==" : "!=");
                    emit_const_scalar(b, &p->consts[in->extra]);
                    emitf(b, ") goto bb_%d;\n", (int)in->imm);
                }
                break;
            }
            case TKT_TIROP_RFORPREP:
                emitf(b, "    if (!(%sd_r%u %s d_r%u)) goto bb_%d;\n",
                      "", (unsigned)in->a, in->extra ? "<" : "<=", (unsigned)(in->a + 1), (int)in->imm);
                break;
            case TKT_TIROP_RFORLOOP:
                emitf(b, "    d_r%u += 1.0;\n", (unsigned)in->a);
                emitf(b, "    if (tki_likely(d_r%u <= d_r%u)) goto bb_%d;\n",
                      (unsigned)in->a, (unsigned)(in->a + 1), (int)in->imm);
                break;
            case TKT_TIROP_RFORLOOPX:
                emitf(b, "    d_r%u += 1.0;\n", (unsigned)in->a);
                emitf(b, "    if (tki_likely(d_r%u < d_r%u)) goto bb_%d;\n",
                      (unsigned)in->a, (unsigned)(in->a + 1), (int)in->imm);
                break;
            case TKT_TIROP_NFORPREP:
                emitf(b, "    if (!(d_r%u > 0.0 ? (d_r%u %s d_r%u) : (d_r%u %s d_r%u))) goto bb_%d;\n",
                      (unsigned)(in->a + 2),
                      (unsigned)in->a, in->extra ? "<" : "<=", (unsigned)(in->a + 1),
                      (unsigned)in->a, in->extra ? ">" : ">=", (unsigned)(in->a + 1), (int)in->imm);
                break;
            case TKT_TIROP_NFORLOOP:
                emitf(b, "    d_r%u += d_r%u;\n", (unsigned)in->a, (unsigned)(in->a + 2));
                emitf(b, "    if (d_r%u > 0.0 ? (d_r%u %s d_r%u) : (d_r%u %s d_r%u)) goto bb_%d;\n",
                      (unsigned)(in->a + 2),
                      (unsigned)in->a, in->extra ? "<" : "<=", (unsigned)(in->a + 1),
                      (unsigned)in->a, in->extra ? ">" : ">=", (unsigned)(in->a + 1), (int)in->imm);
                break;
            case TKT_TIROP_CALL:
                if (in->direct_proto >= 0) {
                    emit_direct_call_stmt(b, m, p, in, 1);
                } else if (in->packed_op != TKT_PACKED_NONE) {
                    if (in->packed_op == TKT_PACKED_APPEND) {
                        emitf(b, "    tka_packed_append(L, pa_r%u, %s%d_r%u);\n",
                              (unsigned)(in->a + 1u), in->struct_is_ptr ? "p" : "&s", (int)in->struct_id, (unsigned)(in->a + 2u));
                    } else if (in->packed_op == TKT_PACKED_COUNT && in->c == 2) {
                        emitf(b, "    d_r%u = (double)pa_r%u->len;\n", (unsigned)in->a, (unsigned)(in->a + 1u));
                    } else if (in->packed_op == TKT_PACKED_CLEAR) {
                        emitf(b, "    tka_packed_clear(pa_r%u);\n", (unsigned)(in->a + 1u));
                    } else if (in->packed_op == TKT_PACKED_POPLAST) {
                        if (in->c == 2 && in->struct_id >= 0 && in->struct_id < 64 &&
                            (p->reg_val_mask[in->a] & (1ULL << (unsigned)in->struct_id)))
                            emitf(b, "    s%d_r%u = *(const tork_s_%d *)tka_packed_poplast(L, pa_r%u);\n",
                                  (int)in->struct_id, (unsigned)in->a, (int)in->struct_id, (unsigned)(in->a + 1u));
                        else
                            emitf(b, "    (void)tka_packed_poplast(L, pa_r%u);\n", (unsigned)(in->a + 1u));
                    } else if (in->packed_op == TKT_PACKED_COPY) {
                        if (in->c == 2 && in->struct_id >= 0 && in->struct_id < 64 &&
                            (p->reg_val_mask[in->a] & (1ULL << (unsigned)in->struct_id)))
                            emitf(b, "    s%d_r%u = %s%d_r%u;\n",
                                  (int)in->struct_id, (unsigned)in->a,
                                  in->struct_is_ptr ? "*p" : "s",
                                  (int)in->struct_id, (unsigned)(in->a + 1u));
                    } else if (in->packed_op == TKT_PACKED_NOOP) {
                        /* Elided __fill on stack struct */
                    }
                } else if (in->extern_id >= 0) {
                    emit_extern_call_stmt(b, m, p, in, 1);
                } else if (in->math_op != TKT_MATH_NONE) {
                    emitf(b, "    ");
                    if (in->c == 2 && p->reg_is_unboxed[in->a])
                        emitf(b, "d_r%u = ", (unsigned)in->a);
                    else
                        emitf(b, "(void)");
                    emit_math_call_expr(b, p, in);
                    emitf(b, ";\n");
                }
                break;
            case TKT_TIROP_RET:
                if (p->nrets == 1) {
                    if (p->ret_ty == TKT_TIR_STRUCT && p->ret_struct >= 0) {
                        if (in->struct_is_ptr)
                            emitf(b, "    return *p%d_r%u;\n", (int)p->ret_struct, (unsigned)in->a);
                        else
                            emitf(b, "    return s%d_r%u;\n", (int)p->ret_struct, (unsigned)in->a);
                    } else {
                        emitf(b, "    return %s%u;\n", reg_prefix(p->ret_ty), (unsigned)in->a);
                    }
                } else {
                    emitf(b, "    return;\n");
                }
                break;
            default:
                break;
            }
        }
    }

    if (p->nrets == 1) {
        switch (p->ret_ty) {
        case TKT_TIR_DOUBLE: emitf(b, "    return 0.0;\n}\n\n"); break;
        case TKT_TIR_INT:    emitf(b, "    return 0;\n}\n\n"); break;
        case TKT_TIR_BOOL:   emitf(b, "    return 0;\n}\n\n"); break;
        case TKT_TIR_VECTOR: emitf(b, "    return tka_v3_make(0.0f, 0.0f, 0.0f);\n}\n\n"); break;
        case TKT_TIR_STRUCT:
            if (p->ret_struct >= 0) emitf(b, "    return tka_init_s%d();\n}\n\n", (int)p->ret_struct);
            else emitf(b, "}\n\n");
            break;
        default:             emitf(b, "}\n\n"); break;
        }
    } else {
        emitf(b, "}\n\n");
    }
    free(bb_used);
}

/* ---- Emit Dual-ABI VM entry thunk (p<id>_entry -> p<id>_fast or p<id>_boxed) ---- */

static void emit_fast_thunk(const tkt_TirModule *m, const tkt_TirProto *p, Buf *b)
{
    uint32_t i;
    int first = 1;
    int needs_safeenv = 0;

    for (i = 0; i < p->ninsts; i++) {
        if (p->insts[i].math_op != TKT_MATH_NONE ||
            (p->insts[i].op == TKT_TIROP_BUILTIN && p->insts[i].ty == TKT_TIR_VECTOR)) {
            needs_safeenv = 1;
            break;
        }
    }
    emitf(b, "static int p%u_entry(tk_State *L)\n{\n", (unsigned)p->id);
    emitf(b, "    tki_Frame *ci = L->ci;\n");
    if (needs_safeenv)
        emitf(b, "    tki_CClosure *cl = (tki_CClosure *)tki_clv(L->stack + ci->func);\n");
    emitf(b, "    tk_Value *args = L->stack + ci->base;\n");
    emitf(b, "    int nargs = (int)(L->top - args);\n");
    for (i = 0; i < p->nparams; i++) {
        if (p->param_ty[i] == TKT_TIR_PACKED_ARRAY && p->param_struct[i] >= 0) {
            emitf(b, "    tka_PackedArr *_pa%u = (nargs > %u) ? tka_packed_check(args + %u, 0x%08xU) : NULL;\n",
                  (unsigned)i, (unsigned)i, (unsigned)i, (unsigned)struct_type_hash(m, p->param_struct[i]));
        } else if (p->param_ty[i] == TKT_TIR_STRUCT && p->param_struct[i] >= 0) {
            emitf(b, "    tork_s_%d _sa%u = tka_init_s%d();\n",
                  (int)p->param_struct[i], (unsigned)i, (int)p->param_struct[i]);
            emitf(b, "    int _sok%u = (nargs > %u && args[%u].tag == TKI_TTABLE) ? tka_unbox_s%d(L, %u, &_sa%u) : 0;\n",
                  (unsigned)i, (unsigned)i, (unsigned)i, (int)p->param_struct[i], (unsigned)(i + 1u), (unsigned)i);
        }
    }
    emitf(b, "    if (tki_likely(%snargs >= %u", needs_safeenv ? "(cl->env->flags & TKI_TF_SAFEENV) && " : "", (unsigned)p->nparams);
    for (i = 0; i < p->nparams; i++) {
        if (p->param_ty[i] == TKT_TIR_PACKED_ARRAY)
            emitf(b, " && _pa%u != NULL", (unsigned)i);
        else if (p->param_ty[i] == TKT_TIR_STRUCT)
            emitf(b, " && _sok%u", (unsigned)i);
        else
            emitf(b, " && args[%u].tag == %s", (unsigned)i, tki_tag_for_tir(p->param_ty[i]));
    }
    emitf(b, ")) {\n");

    if (p->nrets == 1) {
        emitf(b, "        ");
        emit_c_type_ext(b, p->ret_ty, p->ret_struct, 0);
        emitf(b, " _res = p%u_fast(", (unsigned)p->id);
    } else {
        emitf(b, "        p%u_fast(", (unsigned)p->id);
    }
    if (p->fast_needs_L) {
        emitf(b, "L");
        first = 0;
    }
    if (p->is_recursive) {
        emitf(b, "%s0", first ? "" : ", ");
        first = 0;
    }
    for (i = 0; i < p->nparams; i++) {
        emitf(b, "%s", first ? "" : ", ");
        switch (p->param_ty[i]) {
        case TKT_TIR_DOUBLE:       emitf(b, "args[%u].u.num", (unsigned)i); break;
        case TKT_TIR_INT:          emitf(b, "args[%u].u.i64", (unsigned)i); break;
        case TKT_TIR_BOOL:         emitf(b, "args[%u].u.b", (unsigned)i); break;
        case TKT_TIR_VECTOR:       emitf(b, "tka_v3_from(args + %u)", (unsigned)i); break;
        case TKT_TIR_PACKED_ARRAY: emitf(b, "_pa%u", (unsigned)i); break;
        case TKT_TIR_STRUCT:       emitf(b, "&_sa%u", (unsigned)i); break;
        default:                   emitf(b, "0"); break;
        }
        first = 0;
    }
    emitf(b, ");\n");
    if (p->nrets == 1) {
        emitf(b, "        args = L->stack + L->ci->base;\n");
        switch (p->ret_ty) {
        case TKT_TIR_DOUBLE: emitf(b, "        tki_setnum(args, _res);\n        L->top = args + 1;\n"); break;
        case TKT_TIR_INT:    emitf(b, "        tki_setint(args, _res);\n        L->top = args + 1;\n"); break;
        case TKT_TIR_BOOL:   emitf(b, "        tki_setbool(args, _res);\n        L->top = args + 1;\n"); break;
        case TKT_TIR_VECTOR: emitf(b, "        tka_v3_box(args, _res);\n        L->top = args + 1;\n"); break;
        case TKT_TIR_STRUCT:
            if (p->ret_struct >= 0) {
                emitf(b, "        tka_box_s%d(L, &_res);\n", (int)p->ret_struct);
                emitf(b, "        args = L->stack + L->ci->base;\n");
                emitf(b, "        args[0] = *(L->top - 1);\n");
                emitf(b, "        L->top = args + 1;\n");
            }
            break;
        default: break;
        }
        emitf(b, "        return 1;\n");
    } else {
        emitf(b, "        return 0;\n");
    }
    emitf(b, "    }\n");
    emitf(b, "    return p%u_boxed(L);\n}\n\n", (unsigned)p->id);
}

/* ---- Emit general (boxed + unboxed-scalar-local) prototype body ---- */

static void emit_proto_funcs(const tkt_TirModule *m, const tkt_TirProto *p,
                             int strip_lines, Buf *b)
{
    uint32_t bi, ii, r;
    int has_try = p->has_try != 0;
    int may_yield = p->may_yield != 0;
    int is_vararg = (p->flags & TKT_TIR_PF_VARARG) != 0;
    uint32_t frame_top = p->maxregs;
    uint32_t last_line;
    uint8_t *bb_used;
    const char *entry_name = p->has_fast_abi ? "boxed" : "entry";

    /* If Dual-ABI fast entrypoint is enabled, emit p<id>_fast first. */
    if (p->has_fast_abi)
        emit_fast_proto(m, p, NULL, b);

    bb_used = compute_bb_used(p);
    if (!bb_used) {
        b->failed = 1;
        return;
    }

    if (has_try) {
        emitf(b, "static int p%u_body(tk_State *L, tka_ProtoState *ps, tka_TryCtx *ctx)\n{\n",
              (unsigned)p->id);
        emitf(b, "    tki_Global * const g = L->g;\n");
        emitf(b, "    tki_CClosure * const cl = (tki_CClosure *)tki_clv(L->stack + L->ci->func);\n");
        emitf(b, "    const tk_Value * const k = ps->k;\n");
        emitf(b, "    uint16_t * const caches = ps->caches;\n");
        emitf(b, "    tk_Value *base = L->stack + L->ci->base;\n");
        emitf(b, "    (void)g; (void)cl; (void)k; (void)caches; (void)ps; (void)base; (void)ctx;\n");
        emitf(b, "    if (tki_unlikely(ctx->is_catch)) {\n");
        emitf(b, "        switch (ctx->state) {\n");
        for (bi = 0; bi < p->nblocks; bi++) {
            const tkt_TirBlock *blk = &p->blocks[bi];
            for (ii = 0; ii < blk->ninsts; ii++) {
                const tkt_TirInst *in = &p->insts[blk->first_inst + ii];
                if (in->op == TKT_TIROP_TRY) {
                    uint32_t k;
                    int dup = 0;
                    for (k = 0; k < blk->first_inst + ii; k++) {
                        if (p->insts[k].op == TKT_TIROP_TRY && p->insts[k].imm == in->imm) {
                            dup = 1;
                            break;
                        }
                    }
                    if (!dup)
                        emitf(b, "        case %d: goto bb_%d;\n", (int)in->imm, (int)in->imm);
                }
            }
        }
        emitf(b, "        default: break;\n        }\n    }\n");
        if (may_yield) {
            emitf(b, "    if (tki_unlikely(ctx->state != 0)) {\n");
            emitf(b, "        switch (ctx->state) {\n");
            for (bi = 0; bi < p->nblocks; bi++) {
                const tkt_TirBlock *blk = &p->blocks[bi];
                for (ii = 0; ii < blk->ninsts; ii++) {
                    const tkt_TirInst *in = &p->insts[blk->first_inst + ii];
                    if (in->yield_id) {
                        if (blk->handler_bb >= 0) {
                            emitf(b, "        case %u: if (ctx->status != TK_OK) goto bb_%d; goto y_%u;\n",
                                  (unsigned)in->yield_id, (int)blk->handler_bb, (unsigned)in->yield_id);
                        } else {
                            emitf(b, "        case %u: goto y_%u;\n",
                                  (unsigned)in->yield_id, (unsigned)in->yield_id);
                        }
                    }
                }
            }
            emitf(b, "        default: break;\n        }\n    }\n");
        }
    } else if (may_yield) {
        emitf(b, "static int p%u_body(tk_State *L, tka_ProtoState *ps, tk_Value *base, int rstate)\n{\n",
              (unsigned)p->id);
        emitf(b, "    tki_Global * const g = L->g;\n");
        emitf(b, "    tki_CClosure * const cl = (tki_CClosure *)tki_clv(L->stack + L->ci->func);\n");
        emitf(b, "    const tk_Value * const k = ps->k;\n");
        emitf(b, "    uint16_t * const caches = ps->caches;\n");
        for (r = 0; r < p->maxregs; r++) {
            uint32_t sid;
            if (p->reg_is_unboxed[r]) {
                switch (p->reg_ty[r]) {
                case TKT_TIR_DOUBLE: emitf(b, "    double d_r%u = 0.0;\n", (unsigned)r); break;
                case TKT_TIR_INT:    emitf(b, "    int64_t i_r%u = 0;\n", (unsigned)r); break;
                case TKT_TIR_BOOL:   emitf(b, "    int b_r%u = 0;\n", (unsigned)r); break;
                case TKT_TIR_VECTOR: emitf(b, "    tka_Vec3 v_r%u = {0.0f, 0.0f, 0.0f};\n", (unsigned)r); break;
                default: break;
                }
            }
            for (sid = 0; sid < m->nstructs && sid < 64; sid++) {
                if (p->reg_val_mask[r] & (1ULL << sid))
                    emitf(b, "    tork_s_%u s%u_r%u = tka_init_s%u();\n", (unsigned)sid, (unsigned)sid, (unsigned)r, (unsigned)sid);
                if (p->reg_ptr_mask[r] & (1ULL << sid))
                    emitf(b, "    tork_s_%u *p%u_r%u = NULL;\n", (unsigned)sid, (unsigned)sid, (unsigned)r);
            }
            if (p->reg_pa_struct[r] >= 0)
                emitf(b, "    tka_PackedArr *pa_r%u = NULL;\n", (unsigned)r);
        }
        emitf(b, "    (void)g; (void)cl; (void)k; (void)caches; (void)ps; (void)base;\n");
        for (r = 0; r < p->maxregs; r++) {
            uint32_t sid;
            if (p->reg_is_unboxed[r] && p->reg_ty[r] != TKT_TIR_STRUCT && p->reg_ty[r] != TKT_TIR_PACKED_ARRAY)
                emitf(b, "    (void)%s%u;\n", reg_prefix(p->reg_ty[r]), (unsigned)r);
            for (sid = 0; sid < m->nstructs && sid < 64; sid++) {
                if (p->reg_val_mask[r] & (1ULL << sid)) emitf(b, "    (void)s%u_r%u;\n", (unsigned)sid, (unsigned)r);
                if (p->reg_ptr_mask[r] & (1ULL << sid)) emitf(b, "    (void)p%u_r%u;\n", (unsigned)sid, (unsigned)r);
            }
            if (p->reg_pa_struct[r] >= 0)  emitf(b, "    (void)pa_r%u;\n", (unsigned)r);
        }
        emitf(b, "    if (tki_unlikely(rstate != 0)) {\n");
        emitf(b, "        switch (rstate) {\n");
        for (ii = 0; ii < p->ninsts; ii++) {
            const tkt_TirInst *in = &p->insts[ii];
            if (in->yield_id)
                emitf(b, "        case %u: goto y_%u;\n", (unsigned)in->yield_id, (unsigned)in->yield_id);
        }
        emitf(b, "        default: break;\n        }\n    }\n");
    } else {
        /* If p->has_fast_abi, this boxed fallback only handles mismatched dynamic calls,
           so its registers stay boxed on base[] (p->reg_is_unboxed is for p<id>_fast!). */
        emitf(b, "static int p%u_%s(tk_State *L)\n{\n", (unsigned)p->id, entry_name);
        emitf(b, "    tki_Global * const g = L->g;\n");
        emitf(b, "    tki_CClosure * const cl = (tki_CClosure *)tki_clv(L->stack + L->ci->func);\n");
        emitf(b, "    tka_ProtoState *ps = &((tka_ModState *)cl->up[cl->nupvals - 1].u.ptr)->protos[%uU];\n", (unsigned)p->id);
        emitf(b, "    const tk_Value * const k = ps->k;\n");
        emitf(b, "    uint16_t * const caches = ps->caches;\n");
        if (is_vararg) {
            emitf(b, "    tk_Value *base = tka_enter(L, %uU, %uU, 1, %uU);\n",
                  (unsigned)p->nparams, (unsigned)p->maxregs, (unsigned)p->linedefined);
        } else {
            emitf(b, "    tk_Value *base = tka_enter_fixed(L, %uU, %uU, %uU);\n",
                  (unsigned)p->nparams, (unsigned)p->maxregs, (unsigned)p->linedefined);
        }
        if (!p->has_fast_abi) {
            for (r = 0; r < p->maxregs; r++) {
                uint32_t sid;
                if (p->reg_is_unboxed[r]) {
                    switch (p->reg_ty[r]) {
                    case TKT_TIR_DOUBLE: emitf(b, "    double d_r%u = 0.0;\n", (unsigned)r); break;
                    case TKT_TIR_INT:    emitf(b, "    int64_t i_r%u = 0;\n", (unsigned)r); break;
                    case TKT_TIR_BOOL:   emitf(b, "    int b_r%u = 0;\n", (unsigned)r); break;
                    case TKT_TIR_VECTOR: emitf(b, "    tka_Vec3 v_r%u = {0.0f, 0.0f, 0.0f};\n", (unsigned)r); break;
                    default: break;
                    }
                }
                for (sid = 0; sid < m->nstructs && sid < 64; sid++) {
                    if (p->reg_val_mask[r] & (1ULL << sid))
                        emitf(b, "    tork_s_%u s%u_r%u = tka_init_s%u();\n", (unsigned)sid, (unsigned)sid, (unsigned)r, (unsigned)sid);
                    if (p->reg_ptr_mask[r] & (1ULL << sid))
                        emitf(b, "    tork_s_%u *p%u_r%u = NULL;\n", (unsigned)sid, (unsigned)sid, (unsigned)r);
                }
                if (p->reg_pa_struct[r] >= 0)
                    emitf(b, "    tka_PackedArr *pa_r%u = NULL;\n", (unsigned)r);
            }
            for (r = 0; r < p->maxregs; r++) {
                uint32_t sid;
                if (p->reg_is_unboxed[r] && p->reg_ty[r] != TKT_TIR_STRUCT && p->reg_ty[r] != TKT_TIR_PACKED_ARRAY)
                    emitf(b, "    (void)%s%u;\n", reg_prefix(p->reg_ty[r]), (unsigned)r);
                for (sid = 0; sid < m->nstructs && sid < 64; sid++) {
                    if (p->reg_val_mask[r] & (1ULL << sid)) emitf(b, "    (void)s%u_r%u;\n", (unsigned)sid, (unsigned)r);
                    if (p->reg_ptr_mask[r] & (1ULL << sid)) emitf(b, "    (void)p%u_r%u;\n", (unsigned)sid, (unsigned)r);
                }
                if (p->reg_pa_struct[r] >= 0)  emitf(b, "    (void)pa_r%u;\n", (unsigned)r);
            }
        }
        emitf(b, "    (void)g; (void)cl; (void)k; (void)caches; (void)ps; (void)base;\n");
    }

    /* When emitting p<id>_boxed fallback for a has_fast_abi proto, treat all regs as boxed
       because dynamic callers may pass mismatched types or metamethod tables. */
    {
        tkt_TirProto p_eff = *p;
        if (p->has_fast_abi) {
            memset(p_eff.reg_is_unboxed, 0, sizeof p_eff.reg_is_unboxed);
            memset(p_eff.reg_ty, 0, sizeof p_eff.reg_ty);
            memset(p_eff.reg_scalar_mask, 0, sizeof p_eff.reg_scalar_mask);
            memset(p_eff.reg_val_mask, 0, sizeof p_eff.reg_val_mask);
            memset(p_eff.reg_ptr_mask, 0, sizeof p_eff.reg_ptr_mask);
            for (r = 0; r < 256; r++) {
                p_eff.reg_struct[r] = -1;
                p_eff.reg_ptr_struct[r] = -1;
                p_eff.reg_val_struct[r] = -1;
                p_eff.reg_pa_struct[r] = -1;
            }
        }
        const tkt_TirProto *pe = &p_eff;

        for (bi = 0; bi < p->nblocks; bi++) {
            const tkt_TirBlock *blk = &p->blocks[bi];
            if (bb_used[bi])
                emitf(b, "bb_%u:\n", (unsigned)bi);
            if (has_try) {
                emitf(b, "    ctx->handler_bb = %d; ctx->try_reg = %uU;\n",
                      (int)blk->handler_bb, (unsigned)blk->try_reg);
            }
            last_line = 0;

            for (ii = 0; ii < blk->ninsts; ii++) {
                const tkt_TirInst *in = &p->insts[blk->first_inst + ii];
                int allow_unbox_op = !p->has_fast_abi;

                if (!strip_lines && in->line && in->line != last_line &&
                    (in->flags & (TKT_TIR_F_MAY_THROW | TKT_TIR_F_MAY_YIELD))) {
                    emitf(b, "    tka_set_line(L, %uU);\n", (unsigned)in->line);
                    last_line = in->line;
                }

                switch (in->op) {
                case TKT_TIROP_NOP:
                    break;
                case TKT_TIROP_MOV:
                    if (allow_unbox_op && in->ty == TKT_TIR_STRUCT && in->struct_id >= 0 && in->struct_id < 64 &&
                        !in->struct_is_ptr &&
                        (pe->reg_val_mask[in->a] & (1ULL << (unsigned)in->struct_id)) &&
                        (pe->reg_val_mask[in->b] & (1ULL << (unsigned)in->struct_id))) {
                        emitf(b, "    s%d_r%u = s%d_r%u;\n", (int)in->struct_id, (unsigned)in->a,
                              (int)in->struct_id, (unsigned)in->b);
                    } else if (allow_unbox_op && in->ty == TKT_TIR_STRUCT && in->struct_id >= 0 && in->struct_id < 64 &&
                        in->struct_is_ptr &&
                        (pe->reg_ptr_mask[in->a] & (1ULL << (unsigned)in->struct_id)) &&
                        (pe->reg_ptr_mask[in->b] & (1ULL << (unsigned)in->struct_id))) {
                        emitf(b, "    p%d_r%u = p%d_r%u;\n", (int)in->struct_id, (unsigned)in->a,
                              (int)in->struct_id, (unsigned)in->b);
                    } else if (pe->reg_is_unboxed[in->a] && pe->reg_is_unboxed[in->b] &&
                        pe->reg_ty[in->a] == pe->reg_ty[in->b] && pe->reg_ty[in->a] != TKT_TIR_STRUCT) {
                        emitf(b, "    %s%u = %s%u;\n",
                              reg_prefix(pe->reg_ty[in->a]), (unsigned)in->a,
                              reg_prefix(pe->reg_ty[in->b]), (unsigned)in->b);
                        if (pe->reg_ty[in->a] == TKT_TIR_PACKED_ARRAY)
                            emitf(b, "    base[%u] = base[%u];\n", (unsigned)in->a, (unsigned)in->b);
                    } else if (in->ty == TKT_TIR_PACKED_ARRAY && pe->reg_pa_struct[in->a] >= 0) {
                        emitf(b, "    base[%u] = base[%u];\n", (unsigned)in->a, (unsigned)in->b);
                        if (pe->reg_pa_struct[in->b] == pe->reg_pa_struct[in->a])
                            emitf(b, "    pa_r%u = pa_r%u;\n", (unsigned)in->a, (unsigned)in->b);
                        else
                            emitf(b, "    pa_r%u = tka_packed_check(base + %u, 0x%08xU);\n",
                                  (unsigned)in->a, (unsigned)in->a, (unsigned)struct_type_hash(m, pe->reg_pa_struct[in->a]));
                    } else if (pe->reg_is_unboxed[in->a] && pe->reg_ty[in->a] == TKT_TIR_PACKED_ARRAY && pe->reg_struct[in->a] >= 0) {
                        emitf(b, "    base[%u] = base[%u];\n", (unsigned)in->a, (unsigned)in->b);
                        emitf(b, "    pa_r%u = tka_packed_check(base + %u, 0x%08xU);\n",
                              (unsigned)in->a, (unsigned)in->a, (unsigned)struct_type_hash(m, pe->reg_struct[in->a]));
                    } else if (pe->reg_is_unboxed[in->a] && pe->reg_ty[in->a] != TKT_TIR_STRUCT) {
                        emitf(b, "    %s%u = ", reg_prefix(pe->reg_ty[in->a]), (unsigned)in->a);
                        emit_read_scalar(b, pe, in->b, pe->reg_ty[in->a]);
                        emitf(b, ";\n");
                    } else if (pe->reg_is_unboxed[in->b]) {
                        if (pe->reg_ty[in->b] == TKT_TIR_PACKED_ARRAY) {
                            emitf(b, "    base[%u] = base[%u];\n", (unsigned)in->a, (unsigned)in->b);
                        } else if (pe->reg_ty[in->b] == TKT_TIR_STRUCT && pe->reg_struct[in->b] >= 0) {
                            emitf(b, "    { tk_Value *_ts = L->top; tka_box_s%d(L, &s%d_r%u); base = L->stack + L->ci->base; base[%u] = *(L->top - 1); L->top = _ts; }\n",
                                  (int)pe->reg_struct[in->b], (int)pe->reg_struct[in->b], (unsigned)in->b, (unsigned)in->a);
                        } else {
                            char dst[32];
                            snprintf(dst, sizeof dst, "base + %u", (unsigned)in->a);
                            emitf(b, "    ");
                            emit_box_reg_into(b, pe, in->b, dst);
                            emitf(b, ";\n");
                        }
                    } else {
                        emitf(b, "    base[%u] = base[%u];\n", (unsigned)in->a, (unsigned)in->b);
                    }
                    break;
                case TKT_TIROP_KNIL:
                    emitf(b, "    { int _i; for (_i = %u; _i <= %u; _i++) tki_setnil(base + _i); }\n",
                          (unsigned)in->a, (unsigned)in->a + (unsigned)in->b);
                    break;
                case TKT_TIROP_KBOOL:
                    if (pe->reg_is_unboxed[in->a] && pe->reg_ty[in->a] == TKT_TIR_BOOL)
                        emitf(b, "    b_r%u = %u;\n", (unsigned)in->a, (unsigned)(in->b != 0));
                    else
                        emitf(b, "    tki_setbool(base + %u, %u);\n", (unsigned)in->a, (unsigned)(in->b != 0));
                    if (in->c != 0)
                        emitf(b, "    goto bb_%d;\n", (int)in->imm);
                    break;
                case TKT_TIROP_KNUM:
                    if (pe->reg_is_unboxed[in->a] && pe->reg_ty[in->a] == TKT_TIR_DOUBLE)
                        emitf(b, "    d_r%u = (double)%d;\n", (unsigned)in->a, (int)in->imm);
                    else
                        emitf(b, "    tki_setnum(base + %u, (double)%d);\n", (unsigned)in->a, (int)in->imm);
                    break;
                case TKT_TIROP_KCONST:
                    if (pe->reg_is_unboxed[in->a]) {
                        emitf(b, "    %s%u = ", reg_prefix(pe->reg_ty[in->a]), (unsigned)in->a);
                        emit_const_scalar(b, &p->consts[in->imm]);
                        emitf(b, ";\n");
                    } else {
                        emitf(b, "    base[%u] = k[%d];\n", (unsigned)in->a, (int)in->imm);
                    }
                    break;
                case TKT_TIROP_UGET:
                    emitf(b, "    tka_uget(cl, base, %uU, %uU);\n", (unsigned)in->a, (unsigned)in->b);
                    if (pe->reg_is_unboxed[in->a]) {
                        switch (pe->reg_ty[in->a]) {
                        case TKT_TIR_DOUBLE: emitf(b, "    d_r%u = base[%u].u.num;\n", (unsigned)in->a, (unsigned)in->a); break;
                        case TKT_TIR_INT:    emitf(b, "    i_r%u = base[%u].u.i64;\n", (unsigned)in->a, (unsigned)in->a); break;
                        case TKT_TIR_BOOL:   emitf(b, "    b_r%u = base[%u].u.b;\n", (unsigned)in->a, (unsigned)in->a); break;
                        case TKT_TIR_VECTOR: emitf(b, "    v_r%u = tka_v3_from(base + %u);\n", (unsigned)in->a, (unsigned)in->a); break;
                        default: break;
                        }
                    }
                    if (pe->reg_pa_struct[in->a] >= 0)
                        emitf(b, "    pa_r%u = tka_packed_check(base + %u, 0x%08xU);\n",
                              (unsigned)in->a, (unsigned)in->a, (unsigned)struct_type_hash(m, pe->reg_pa_struct[in->a]));
                    break;
                case TKT_TIROP_USET:
                    emit_sync_reg(b, pe, in->a);
                    emitf(b, "    tka_uset(g, cl, base, %uU, %uU);\n", (unsigned)in->a, (unsigned)in->b);
                    break;
                case TKT_TIROP_UCLOSE:
                    emitf(b, "    tka_uclose(L, base, %uU);\n", (unsigned)in->a);
                    break;
                case TKT_TIROP_GGET:
                    emitf(b, "    tka_gget(L, ps, %uU, %dU, %uU);\n",
                          (unsigned)in->a, (int)in->imm, (unsigned)in->extra);
                    emit_reload_base(b);
                    break;
                case TKT_TIROP_GSET:
                    emit_sync_reg(b, pe, in->a);
                    emitf(b, "    tka_gset(L, ps, %uU, %dU, %uU);\n",
                          (unsigned)in->a, (int)in->imm, (unsigned)in->extra);
                    emit_reload_base(b);
                    break;
                case TKT_TIROP_GPATH:
                    emitf(b, "    tka_gpath(L, ps, %uU, %dU);\n", (unsigned)in->a, (int)in->imm);
                    emit_reload_base(b);
                    break;
                case TKT_TIROP_TNEW:
                    if (allow_unbox_op && in->packed_op == TKT_PACKED_NEW && in->struct_id >= 0) {
                        if (pe->reg_pa_struct[in->a] == in->struct_id)
                            emitf(b, "    pa_r%u = tka_packed_new(L, %uU, &s%d_packed_ops);\n",
                                  (unsigned)in->a, (unsigned)in->a, (int)in->struct_id);
                        else
                            emitf(b, "    (void)tka_packed_new(L, %uU, &s%d_packed_ops);\n",
                                  (unsigned)in->a, (int)in->struct_id);
                        emit_reload_base(b);
                    } else {
                        emitf(b, "    tka_tnew(L, %uU, %uU, %uU, %uU);\n",
                              (unsigned)in->a, (unsigned)in->b, (unsigned)in->c, (unsigned)(uint32_t)in->imm);
                        emit_reload_base(b);
                    }
                    break;
                case TKT_TIROP_TCLONE:
                    emitf(b, "    tka_tclone(L, ps, %uU, %dU, 0);\n", (unsigned)in->a, (int)in->imm);
                    emit_reload_base(b);
                    break;
                case TKT_TIROP_TCLONER:
                    emitf(b, "    tka_tclone(L, ps, %uU, %dU, 1);\n", (unsigned)in->a, (int)in->imm);
                    emit_reload_base(b);
                    break;
                case TKT_TIROP_TOBJ:
                    if (in->struct_id >= 0 && in->struct_id < 64) {
                        emitf(b, "    if (tki_unlikely(!(ps->mod->struct_mt_mask & (1ULL << %uU)))) { tka_reg_struct_mt(L, &s%d_packed_ops, base + %u); base = L->stack + L->ci->base; ps->mod->struct_mt_mask |= (1ULL << %uU); }\n",
                              (unsigned)in->struct_id, (int)in->struct_id, (unsigned)in->b, (unsigned)in->struct_id);
                    }
                    if (allow_unbox_op && in->ty == TKT_TIR_STRUCT && in->struct_id >= 0 && in->struct_id < 64 &&
                        (pe->reg_val_mask[in->a] & (1ULL << (unsigned)in->struct_id))) {
                        emitf(b, "    s%d_r%u = tka_init_s%d();\n", (int)in->struct_id, (unsigned)in->a, (int)in->struct_id);
                    } else {
                        emitf(b, "    tka_tobj(L, ps, %uU, %uU, %uU, %dU);\n",
                              (unsigned)in->a, (unsigned)in->b, (unsigned)in->c, (int)in->imm);
                        emit_reload_base(b);
                    }
                    break;
                case TKT_TIROP_TGET:
                    if (allow_unbox_op && in->ty == TKT_TIR_STRUCT && in->struct_id >= 0 && in->struct_id < 64 &&
                        (pe->reg_ptr_mask[in->a] & (1ULL << (unsigned)in->struct_id))) {
                        emitf(b, "    p%d_r%u = (tork_s_%d *)tka_packed_at(L, ", (int)in->struct_id, (unsigned)in->a, (int)in->struct_id);
                        if (pe->reg_pa_struct[in->b] == in->struct_id)
                            emitf(b, "pa_r%u", (unsigned)in->b);
                        else
                            emitf(b, "tka_packed_check(base + %u, 0x%08xU)", (unsigned)in->b, (unsigned)struct_type_hash(m, in->struct_id));
                        emitf(b, ", ");
                        emit_read_scalar(b, pe, in->c, TKT_TIR_DOUBLE);
                        emitf(b, ");\n");
                    } else if (pe->reg_is_unboxed[in->c] && pe->reg_ty[in->c] == TKT_TIR_DOUBLE) {
                        emitf(b, "    tka_tget_didx(L, g, &base, %uU, %uU, d_r%u);\n",
                              (unsigned)in->a, (unsigned)in->b, (unsigned)in->c);
                    } else {
                        emit_sync_reg(b, pe, in->b);
                        emit_sync_reg(b, pe, in->c);
                        emitf(b, "    tka_tget(L, g, &base, %uU, %uU, %uU);\n", (unsigned)in->a, (unsigned)in->b, (unsigned)in->c);
                    }
                    break;
                case TKT_TIROP_TSET:
                    if (allow_unbox_op && in->ty == TKT_TIR_STRUCT && in->struct_id >= 0) {
                        emitf(b, "    *((tork_s_%d *)tka_packed_at(L, ", (int)in->struct_id);
                        if (pe->reg_pa_struct[in->b] == in->struct_id)
                            emitf(b, "pa_r%u", (unsigned)in->b);
                        else
                            emitf(b, "tka_packed_check(base + %u, 0x%08xU)", (unsigned)in->b, (unsigned)struct_type_hash(m, in->struct_id));
                        emitf(b, ", ");
                        emit_read_scalar(b, pe, in->c, TKT_TIR_DOUBLE);
                        emitf(b, ")) = %s%d_r%u;\n", in->struct_is_ptr ? "*p" : "s", (int)in->struct_id, (unsigned)in->a);
                        break;
                    }
                    emit_sync_reg(b, pe, in->a);
                    if (pe->reg_is_unboxed[in->c] && pe->reg_ty[in->c] == TKT_TIR_DOUBLE) {
                        emitf(b, "    tka_tset_didx(L, g, &base, %uU, %uU, d_r%u);\n",
                              (unsigned)in->a, (unsigned)in->b, (unsigned)in->c);
                    } else {
                        emit_sync_reg(b, pe, in->b);
                        emit_sync_reg(b, pe, in->c);
                        emitf(b, "    tka_tset(L, g, &base, %uU, %uU, %uU);\n", (unsigned)in->a, (unsigned)in->b, (unsigned)in->c);
                    }
                    break;
                case TKT_TIROP_TGETN:
                    if (allow_unbox_op && in->ty == TKT_TIR_STRUCT && in->struct_id >= 0 && in->struct_id < 64 &&
                        (pe->reg_ptr_mask[in->a] & (1ULL << (unsigned)in->struct_id))) {
                        emitf(b, "    p%d_r%u = (tork_s_%d *)tka_packed_at_u(L, ", (int)in->struct_id, (unsigned)in->a, (int)in->struct_id);
                        if (pe->reg_pa_struct[in->b] == in->struct_id)
                            emitf(b, "pa_r%u", (unsigned)in->b);
                        else
                            emitf(b, "tka_packed_check(base + %u, 0x%08xU)", (unsigned)in->b, (unsigned)struct_type_hash(m, in->struct_id));
                        emitf(b, ", %uU);\n", (unsigned)in->c + 1u);
                        break;
                    }
                    emit_sync_reg(b, pe, in->b);
                    emitf(b, "    tka_tgetn(L, g, &base, %uU, %uU, %uU);\n", (unsigned)in->a, (unsigned)in->b, (unsigned)in->c);
                    break;
                case TKT_TIROP_TSETN:
                    if (allow_unbox_op && in->ty == TKT_TIR_STRUCT && in->struct_id >= 0) {
                        emitf(b, "    *((tork_s_%d *)tka_packed_at_u(L, ", (int)in->struct_id);
                        if (pe->reg_pa_struct[in->b] == in->struct_id)
                            emitf(b, "pa_r%u", (unsigned)in->b);
                        else
                            emitf(b, "tka_packed_check(base + %u, 0x%08xU)", (unsigned)in->b, (unsigned)struct_type_hash(m, in->struct_id));
                        emitf(b, ", %uU)) = %s%d_r%u;\n", (unsigned)in->c + 1u,
                              in->struct_is_ptr ? "*p" : "s", (int)in->struct_id, (unsigned)in->a);
                        break;
                    }
                    emit_sync_reg(b, pe, in->a);
                    emit_sync_reg(b, pe, in->b);
                    emitf(b, "    tka_tsetn(L, g, &base, %uU, %uU, %uU);\n", (unsigned)in->a, (unsigned)in->b, (unsigned)in->c);
                    break;
                case TKT_TIROP_TGETF:
                    if (allow_unbox_op && in->struct_id == -2 && in->field_idx >= 0 && in->field_idx <= 2) {
                        static const char vcomp[3] = {'x', 'y', 'z'};
                        if (pe->reg_is_unboxed[in->a] && pe->reg_ty[in->a] == TKT_TIR_DOUBLE) {
                            emitf(b, "    d_r%u = (double)(", (unsigned)in->a);
                            emit_read_scalar(b, pe, in->b, TKT_TIR_VECTOR);
                            emitf(b, ").%c;\n", vcomp[in->field_idx]);
                        } else {
                            emitf(b, "    tki_setnum(base + %u, (double)(", (unsigned)in->a);
                            emit_read_scalar(b, pe, in->b, TKT_TIR_VECTOR);
                            emitf(b, ").%c);\n", vcomp[in->field_idx]);
                        }
                        break;
                    }
                    if (allow_unbox_op && in->struct_id >= 0 && in->field_idx >= 0) {
                        const tkt_TirStruct *ts = &m->structs[in->struct_id];
                        const char *fnm = ts->fields[in->field_idx].name;
                        int16_t nsid = ts->fields[in->field_idx].nested_sid;
                        if (in->ty == TKT_TIR_STRUCT && nsid >= 0 && nsid < 64 &&
                            (pe->reg_ptr_mask[in->a] & (1ULL << (unsigned)nsid))) {
                            emitf(b, "    p%d_r%u = &%s%d_r%u%s", (int)nsid, (unsigned)in->a,
                                  in->struct_is_ptr ? "p" : "s", (int)in->struct_id, (unsigned)in->b,
                                  in->struct_is_ptr ? "->" : ".");
                            emit_c_field_name(b, fnm);
                            emitf(b, ";\n");
                        } else if (in->ty == TKT_TIR_STRUCT && nsid >= 0 && nsid < 64 &&
                                   (pe->reg_val_mask[in->a] & (1ULL << (unsigned)nsid))) {
                            emitf(b, "    s%d_r%u = %s%d_r%u%s", (int)nsid, (unsigned)in->a,
                                  in->struct_is_ptr ? "p" : "s", (int)in->struct_id, (unsigned)in->b,
                                  in->struct_is_ptr ? "->" : ".");
                            emit_c_field_name(b, fnm);
                            emitf(b, ";\n");
                        } else if (pe->reg_is_unboxed[in->a] && pe->reg_ty[in->a] == in->ty) {
                            emitf(b, "    %s%u = %s%d_r%u%s", reg_prefix(in->ty), (unsigned)in->a,
                                  in->struct_is_ptr ? "p" : "s", (int)in->struct_id, (unsigned)in->b,
                                  in->struct_is_ptr ? "->" : ".");
                            emit_c_field_name(b, fnm);
                            emitf(b, ";\n");
                        } else if (in->ty == TKT_TIR_STRUCT && nsid >= 0) {
                            emitf(b, "    { tk_Value *_ts = L->top; tka_box_s%d(L, &(%s%d_r%u%s",
                                  (int)nsid, in->struct_is_ptr ? "p" : "s", (int)in->struct_id, (unsigned)in->b,
                                  in->struct_is_ptr ? "->" : ".");
                            emit_c_field_name(b, fnm);
                            emitf(b, ")); base = L->stack + L->ci->base; base[%u] = *(L->top - 1); L->top = _ts; }\n", (unsigned)in->a);
                        } else {
                            if (in->ty == TKT_TIR_DOUBLE) emitf(b, "    tki_setnum(base + %u, ", (unsigned)in->a);
                            else if (in->ty == TKT_TIR_INT) emitf(b, "    tki_setint(base + %u, ", (unsigned)in->a);
                            else if (in->ty == TKT_TIR_BOOL) emitf(b, "    tki_setbool(base + %u, ", (unsigned)in->a);
                            else emitf(b, "    tka_v3_box(base + %u, ", (unsigned)in->a);
                            emitf(b, "%s%d_r%u%s", in->struct_is_ptr ? "p" : "s", (int)in->struct_id, (unsigned)in->b,
                                  in->struct_is_ptr ? "->" : ".");
                            emit_c_field_name(b, fnm);
                            emitf(b, ");\n");
                        }
                        break;
                    }
                    emit_sync_reg(b, pe, in->b);
                    emitf(b, "    tka_tgetf(L, g, ps, &base, k, caches, %uU, %uU, %dU, %uU);\n",
                          (unsigned)in->a, (unsigned)in->b, (int)in->imm, (unsigned)in->extra);
                    break;
                case TKT_TIROP_TSETF:
                    if (allow_unbox_op && in->struct_id >= 0 && in->field_idx >= 0) {
                        const tkt_TirStruct *ts = &m->structs[in->struct_id];
                        emitf(b, "    %s%d_r%u%s", (in->struct_is_ptr & 1u) ? "p" : "s", (int)in->struct_id, (unsigned)in->b,
                              (in->struct_is_ptr & 1u) ? "->" : ".");
                        emit_c_field_name(b, ts->fields[in->field_idx].name);
                        emitf(b, " = ");
                        if (in->ty == TKT_TIR_STRUCT) {
                            int16_t nsid = ts->fields[in->field_idx].nested_sid;
                            if ((in->struct_is_ptr & 2u) != 0)
                                emitf(b, "*p%d_r%u", (int)nsid, (unsigned)in->a);
                            else
                                emitf(b, "s%d_r%u", (int)nsid, (unsigned)in->a);
                        } else {
                            emit_read_scalar(b, pe, in->a, in->ty);
                        }
                        emitf(b, ";\n");
                        break;
                    }
                    emit_sync_reg(b, pe, in->a);
                    emit_sync_reg(b, pe, in->b);
                    emitf(b, "    tka_tsetf(L, g, ps, &base, k, caches, %uU, %uU, %dU, %uU);\n",
                          (unsigned)in->a, (unsigned)in->b, (int)in->imm, (unsigned)in->extra);
                    break;
                case TKT_TIROP_TFILL:
                    if (in->b > 0)
                        emit_sync_range(b, pe, (uint8_t)(in->a + 1), (uint8_t)(in->a + in->b));
                    else
                        emit_sync_range(b, pe, (uint8_t)(in->a + 1), (uint8_t)(p->maxregs - 1));
                    emitf(b, "    tka_tfill(L, %uU, %uU, %uU, %uU, %uU);\n",
                          (unsigned)in->a, (unsigned)in->b, (unsigned)in->c,
                          (unsigned)(uint32_t)in->imm, (unsigned)frame_top);
                    emit_reload_base(b);
                    break;
                case TKT_TIROP_TSEAL:
                    emitf(b, "    tka_tseal(base, %uU);\n", (unsigned)in->a);
                    break;
                case TKT_TIROP_SELF:
                    if (allow_unbox_op && in->packed_op != TKT_PACKED_NONE) {
                        if (pe->reg_is_unboxed[in->a + 1u] && pe->reg_ty[in->a + 1u] == TKT_TIR_PACKED_ARRAY) {
                            if (pe->reg_is_unboxed[in->b] && pe->reg_ty[in->b] == TKT_TIR_PACKED_ARRAY)
                                emitf(b, "    pa_r%u = pa_r%u;\n", (unsigned)(in->a + 1u), (unsigned)in->b);
                            else
                                emitf(b, "    pa_r%u = tka_packed_check(base + %u, 0x%08xU);\n",
                                      (unsigned)(in->a + 1u), (unsigned)in->b, (unsigned)struct_type_hash(m, in->struct_id));
                        }
                        emitf(b, "    base[%u] = base[%u];\n", (unsigned)(in->a + 1u), (unsigned)in->b);
                        break;
                    }
                    if (allow_unbox_op && in->direct_proto >= 0 && in->struct_id >= 0) {
                        if (in->struct_id < 64 && (pe->reg_ptr_mask[in->a + 1u] & (1ULL << (unsigned)in->struct_id))) {
                            if (in->struct_is_ptr)
                                emitf(b, "    p%d_r%u = p%d_r%u;\n", (int)in->struct_id, (unsigned)(in->a + 1u), (int)in->struct_id, (unsigned)in->b);
                            else
                                emitf(b, "    p%d_r%u = &s%d_r%u;\n", (int)in->struct_id, (unsigned)(in->a + 1u), (int)in->struct_id, (unsigned)in->b);
                        }
                        break;
                    }
                    emit_sync_reg(b, pe, in->b);
                    emitf(b, "    tka_self(L, ps, %uU, %uU, %dU, %uU);\n",
                          (unsigned)in->a, (unsigned)in->b, (int)in->imm, (unsigned)in->extra);
                    emit_reload_base(b);
                    break;
                case TKT_TIROP_BUILTIN:
                    if (in->b > 1)
                        emit_sync_range(b, pe, (uint8_t)(in->a + 1), (uint8_t)(in->a + in->b - 1));
                    else if (in->b == 0)
                        emit_sync_range(b, pe, (uint8_t)(in->a + 1), (uint8_t)(p->maxregs - 1));
                    emitf(b, "    if (tka_builtin(L, ps, %uU, %uU, %uU, 0x%xU)) { base = L->stack + L->ci->base; goto bb_%d; }\n",
                          (unsigned)in->a, (unsigned)in->b, (unsigned)in->c,
                          (unsigned)in->extra, (int)in->imm);
                    emit_reload_base(b);
                    break;
                case TKT_TIROP_CALL: {
                    int32_t lidx = (in->extra == TKT_TIR_NONE) ? -1 : (int32_t)in->extra;
                    int in_try = (blk->handler_bb >= 0) ? 1 : 0;

                    if (allow_unbox_op && in->direct_proto >= 0 && !in_try) {
                        const tkt_TirProto *tp = &m->protos[in->direct_proto];
                        int need_guard = 0;
                        uint32_t ai;
                        for (ai = 0; ai < tp->nparams; ai++) {
                            uint8_t ar = (uint8_t)(in->a + 1u + ai);
                            uint8_t pt = tp->param_ty[ai];
                            if ((pt == TKT_TIR_DOUBLE || pt == TKT_TIR_INT || pt == TKT_TIR_BOOL || pt == TKT_TIR_VECTOR) &&
                                !(pe->reg_is_unboxed[ar] && pe->reg_ty[ar] == pt))
                                need_guard = 1;
                        }
                        if (!need_guard) {
                            emit_direct_call_stmt(b, m, pe, in, 0);
                            break;
                        }
                        emitf(b, "    if (tki_likely(1");
                        for (ai = 0; ai < tp->nparams; ai++) {
                            uint8_t ar = (uint8_t)(in->a + 1u + ai);
                            uint8_t pt = tp->param_ty[ai];
                            if (pt == TKT_TIR_DOUBLE && !(pe->reg_is_unboxed[ar] && pe->reg_ty[ar] == pt))
                                emitf(b, " && base[%u].tag == TKI_TNUMBER", (unsigned)ar);
                            else if (pt == TKT_TIR_INT && !(pe->reg_is_unboxed[ar] && pe->reg_ty[ar] == pt))
                                emitf(b, " && base[%u].tag == TKI_TINTEGER", (unsigned)ar);
                            else if (pt == TKT_TIR_BOOL && !(pe->reg_is_unboxed[ar] && pe->reg_ty[ar] == pt))
                                emitf(b, " && base[%u].tag == TKI_TBOOLEAN", (unsigned)ar);
                            else if (pt == TKT_TIR_VECTOR && !(pe->reg_is_unboxed[ar] && pe->reg_ty[ar] == pt))
                                emitf(b, " && base[%u].tag == TKI_TVECTOR", (unsigned)ar);
                        }
                        emitf(b, ")) {\n");
                        emit_direct_call_stmt(b, m, pe, in, 0);
                        emitf(b, "    } else {\n");
                        if (in->b > 1)
                            emit_sync_range(b, pe, (uint8_t)(in->a + 1), (uint8_t)(in->a + in->b - 1));
                        if (in->c == 0) {
                            emitf(b, "        if (tki_unlikely(tka_call(L, ps, %uU, %uU, 0U, -1, 0, 0U, %uU) < 0)) {\n",
                                  (unsigned)in->a, (unsigned)in->b, (unsigned)frame_top);
                            emit_spill_all_unboxed(b, pe, "            ");
                            emitf(b, "            return -1;\n        }\n");
                            emitf(b, "        base = L->stack + L->ci->base;\n");
                        } else {
                            emitf(b, "        if (tki_unlikely(tka_call_fast(L, ps, &base, %uU, %uU, %uU, %uU, %u) < 0)) {\n",
                                  (unsigned)in->a, (unsigned)in->b, (unsigned)in->c,
                                  (unsigned)frame_top, (unsigned)in->yield_id);
                            emit_spill_all_unboxed(b, pe, "            ");
                            emitf(b, "            return -1;\n        }\n");
                        }
                        if (in->c == 2 && pe->reg_is_unboxed[in->a])
                            emit_reload_all_unboxed(b, m, pe, "        ");
                        emitf(b, "    }\n");
                        if (in->yield_id) {
                            emitf(b, "    if (0) {\ny_%u:\n", (unsigned)in->yield_id);
                            emitf(b, "        L->top = L->stack + L->ci->top;\n");
                            emitf(b, "        base = L->stack + L->ci->base;\n");
                            emit_reload_all_unboxed(b, m, pe, "        ");
                            emitf(b, "    }\n");
                        }
                        break;
                    }
                    if (allow_unbox_op && in->packed_op != TKT_PACKED_NONE && !in_try) {
                        uint8_t pr = (uint8_t)(in->a + 1u);
                        int pr_unb = (pe->reg_is_unboxed[pr] && pe->reg_ty[pr] == TKT_TIR_PACKED_ARRAY);
                        if (in->packed_op == TKT_PACKED_APPEND) {
                            emitf(b, "    tka_packed_append(L, ");
                            if (pr_unb) emitf(b, "pa_r%u", (unsigned)pr);
                            else emitf(b, "tka_packed_check(base + %u, 0x%08xU)", (unsigned)pr, (unsigned)struct_type_hash(m, in->struct_id));
                            emitf(b, ", %s%d_r%u);\n", in->struct_is_ptr ? "p" : "&s", (int)in->struct_id, (unsigned)(in->a + 2u));
                            emit_reload_base(b);
                        } else if (in->packed_op == TKT_PACKED_COUNT && in->c == 2) {
                            if (pe->reg_is_unboxed[in->a] && pe->reg_ty[in->a] == TKT_TIR_DOUBLE)
                                emitf(b, "    d_r%u = (double)(", (unsigned)in->a);
                            else
                                emitf(b, "    tki_setnum(base + %u, (double)(", (unsigned)in->a);
                            if (pr_unb) emitf(b, "pa_r%u", (unsigned)pr);
                            else emitf(b, "tka_packed_check(base + %u, 0x%08xU)", (unsigned)pr, (unsigned)struct_type_hash(m, in->struct_id));
                            if (pe->reg_is_unboxed[in->a] && pe->reg_ty[in->a] == TKT_TIR_DOUBLE)
                                emitf(b, "->len);\n");
                            else
                                emitf(b, "->len));\n");
                        } else if (in->packed_op == TKT_PACKED_CLEAR) {
                            emitf(b, "    tka_packed_clear(");
                            if (pr_unb) emitf(b, "pa_r%u", (unsigned)pr);
                            else emitf(b, "tka_packed_check(base + %u, 0x%08xU)", (unsigned)pr, (unsigned)struct_type_hash(m, in->struct_id));
                            emitf(b, ");\n");
                    } else if (in->packed_op == TKT_PACKED_POPLAST) {
                        if (in->c == 2 && in->struct_id >= 0 && in->struct_id < 64 &&
                            (pe->reg_val_mask[in->a] & (1ULL << (unsigned)in->struct_id))) {
                            emitf(b, "    s%d_r%u = *(const tork_s_%d *)tka_packed_poplast(L, ",
                                  (int)in->struct_id, (unsigned)in->a, (int)in->struct_id);
                            if (pr_unb) emitf(b, "pa_r%u", (unsigned)pr);
                            else emitf(b, "tka_packed_check(base + %u, 0x%08xU)", (unsigned)pr, (unsigned)struct_type_hash(m, in->struct_id));
                            emitf(b, ");\n");
                        } else {
                            emitf(b, "    (void)tka_packed_poplast(L, ");
                            if (pr_unb) emitf(b, "pa_r%u", (unsigned)pr);
                            else emitf(b, "tka_packed_check(base + %u, 0x%08xU)", (unsigned)pr, (unsigned)struct_type_hash(m, in->struct_id));
                            emitf(b, ");\n");
                        }
                    } else if (in->packed_op == TKT_PACKED_COPY) {
                        if (in->c == 2 && in->struct_id >= 0 && in->struct_id < 64 &&
                            (pe->reg_val_mask[in->a] & (1ULL << (unsigned)in->struct_id))) {
                            emitf(b, "    s%d_r%u = %s%d_r%u;\n",
                                  (int)in->struct_id, (unsigned)in->a,
                                  in->struct_is_ptr ? "*p" : "s",
                                  (int)in->struct_id, (unsigned)(in->a + 1u));
                        }
                    } else if (in->packed_op == TKT_PACKED_NOOP) {
                        /* Elided __fill on stack struct */
                    }
                        break;
                    }
                    if (allow_unbox_op && in->extern_id >= 0 && !in_try) {
                        const tkt_TirExtern *ef = &m->externs[in->extern_id];
                        int has_str_arg = 0;
                        uint32_t ai;
                        for (ai = 0; ai < ef->nparams; ai++) {
                            if (ef->param_types[ai] == TKT_TIR_STRING)
                                has_str_arg = 1;
                        }
                        if (!has_str_arg) {
                            emit_extern_call_stmt(b, m, pe, in, 0);
                            break;
                        }
                        /* Guard string args against dynamic nil/non-string at runtime. */
                        emitf(b, "    if (tki_likely(1");
                        for (ai = 0; ai < ef->nparams; ai++) {
                            if (ef->param_types[ai] == TKT_TIR_STRING)
                                emitf(b, " && base[%u].tag == TKI_TSTRING", (unsigned)(in->a + 1u + ai));
                        }
                        emitf(b, ")) {\n");
                        emit_extern_call_stmt(b, m, pe, in, 0);
                        emitf(b, "    } else {\n");
                        if (in->b > 1)
                            emit_sync_range(b, pe, (uint8_t)(in->a + 1), (uint8_t)(in->a + in->b - 1));
                        if (in->c == 0) {
                            emitf(b, "        if (tki_unlikely(tka_call(L, ps, %uU, %uU, 0U, -1, 0, 0U, %uU) < 0)) {\n",
                                  (unsigned)in->a, (unsigned)in->b, (unsigned)frame_top);
                            emit_spill_all_unboxed(b, pe, "            ");
                            emitf(b, "            return -1;\n        }\n");
                            emitf(b, "        base = L->stack + L->ci->base;\n");
                        } else {
                            emitf(b, "        if (tki_unlikely(tka_call_fast(L, ps, &base, %uU, %uU, %uU, %uU, %u) < 0)) {\n",
                                  (unsigned)in->a, (unsigned)in->b, (unsigned)in->c,
                                  (unsigned)frame_top, (unsigned)in->yield_id);
                            emit_spill_all_unboxed(b, pe, "            ");
                            emitf(b, "            return -1;\n        }\n");
                        }
                        if (in->c == 2 && pe->reg_is_unboxed[in->a])
                            emit_reload_all_unboxed(b, m, pe, "        ");
                        emitf(b, "    }\n");
                        if (in->yield_id) {
                            emitf(b, "    if (0) {\ny_%u:\n", (unsigned)in->yield_id);
                            emitf(b, "        L->top = L->stack + L->ci->top;\n");
                            emitf(b, "        base = L->stack + L->ci->base;\n");
                            emit_reload_all_unboxed(b, m, pe, "        ");
                            emitf(b, "    }\n");
                        }
                        break;
                    }
                    if (allow_unbox_op && in->math_op != TKT_MATH_NONE && !in_try) {
                        emitf(b, "    if (tki_likely(cl->env->flags & TKI_TF_SAFEENV)) {\n");
                        emitf(b, "        ");
                        if (in->c == 2) {
                            if (pe->reg_is_unboxed[in->a])
                                emitf(b, "d_r%u = ", (unsigned)in->a);
                            else
                                emitf(b, "tki_setnum(base + %u, ", (unsigned)in->a);
                        } else {
                            emitf(b, "(void)");
                        }
                        emit_math_call_expr(b, pe, in);
                        if (in->c == 2 && !pe->reg_is_unboxed[in->a])
                            emitf(b, ")");
                        emitf(b, ";\n    } else {\n");
                        if (in->b > 1)
                            emit_sync_range(b, pe, (uint8_t)(in->a + 1), (uint8_t)(in->a + in->b - 1));
                        if (in->c == 0) {
                            emitf(b, "        if (tki_unlikely(tka_call(L, ps, %uU, %uU, 0U, -1, 0, 0U, %uU) < 0)) {\n",
                                  (unsigned)in->a, (unsigned)in->b, (unsigned)frame_top);
                            emit_spill_all_unboxed(b, pe, "            ");
                            emitf(b, "            return -1;\n        }\n");
                            emitf(b, "        base = L->stack + L->ci->base;\n");
                        } else {
                            emitf(b, "        if (tki_unlikely(tka_call_fast(L, ps, &base, %uU, %uU, %uU, %uU, %u) < 0)) {\n",
                                  (unsigned)in->a, (unsigned)in->b, (unsigned)in->c,
                                  (unsigned)frame_top, (unsigned)in->yield_id);
                            emit_spill_all_unboxed(b, pe, "            ");
                            emitf(b, "            return -1;\n        }\n");
                        }
                        if (in->c == 2 && pe->reg_is_unboxed[in->a])
                            emitf(b, "        d_r%u = base[%u].u.num;\n", (unsigned)in->a, (unsigned)in->a);
                        emitf(b, "    }\n");
                        break;
                    }

                    /* Dynamic / boxed CALL. */
                    if (in->b > 1)
                        emit_sync_range(b, pe, (uint8_t)(in->a + 1), (uint8_t)(in->a + in->b - 1));
                    else if (in->b == 0)
                        emit_sync_range(b, pe, (uint8_t)(in->a + 1), (uint8_t)(p->maxregs - 1));

                    if (lidx < 0 && !in_try && in->b > 0 && in->c > 0) {
                        emitf(b, "    if (tki_unlikely(tka_call_fast(L, ps, &base, %uU, %uU, %uU, %uU, %u) < 0)) {\n",
                              (unsigned)in->a, (unsigned)in->b, (unsigned)in->c,
                              (unsigned)frame_top, (unsigned)in->yield_id);
                        emit_spill_all_unboxed(b, pe, "        ");
                        emitf(b, "        return -1;\n    }\n");
                        if (in->yield_id) {
                            emitf(b, "    if (0) {\ny_%u:\n", (unsigned)in->yield_id);
                            if (has_try) {
                                emitf(b, "        ctx->handler_bb = %d; ctx->try_reg = %uU;\n",
                                      (int)blk->handler_bb, (unsigned)blk->try_reg);
                            }
                            emitf(b, "        L->top = L->stack + L->ci->top;\n");
                            emitf(b, "        base = L->stack + L->ci->base;\n");
                            emit_reload_all_unboxed(b, m, pe, "        ");
                            emitf(b, "    }\n");
                        }
                    } else {
                        emitf(b, "    tka_set_state(L, %u);\n", (unsigned)in->yield_id);
                        emitf(b, "    if (tki_unlikely(tka_call(L, ps, %uU, %uU, %uU, %d, %d, %uU, %uU) < 0)) {\n",
                              (unsigned)in->a, (unsigned)in->b, (unsigned)in->c,
                              (int)lidx, in_try, (unsigned)blk->try_reg, (unsigned)frame_top);
                        emit_spill_all_unboxed(b, pe, "        ");
                        emitf(b, "        return -1;\n    }\n");
                        if (in->yield_id)
                            emitf(b, "y_%u:\n", (unsigned)in->yield_id);
                        if (has_try) {
                            emitf(b, "    ctx->handler_bb = %d; ctx->try_reg = %uU;\n",
                                  (int)blk->handler_bb, (unsigned)blk->try_reg);
                        }
                        if (in->c != 0)
                            emitf(b, "    L->top = L->stack + L->ci->top;\n");
                        emit_reload_base(b);
                        if (in->yield_id)
                            emit_reload_all_unboxed(b, m, pe, "    ");
                    }
                    break;
                }
                case TKT_TIROP_RET:
                    if (in->b == 2 && allow_unbox_op && in->ty == TKT_TIR_STRUCT && in->struct_id >= 0 &&
                        !pe->reg_is_unboxed[in->a]) {
                        emitf(b, "    { tk_Value *_ts = L->top; tka_box_s%d(L, %s%d_r%u); base = L->stack + L->ci->base; base[%u] = *(L->top - 1); L->top = _ts; }\n",
                              (int)in->struct_id, in->struct_is_ptr ? "p" : "&s", (int)in->struct_id, (unsigned)in->a, (unsigned)in->a);
                    } else if (in->b > 1)
                        emit_sync_range(b, pe, in->a, (uint8_t)(in->a + in->b - 2));
                    else if (in->b == 0)
                        emit_sync_range(b, pe, in->a, (uint8_t)(p->maxregs - 1));
                    emitf(b, "    return tka_return_fast(L, base, %uU, %uU, %d);\n",
                          (unsigned)in->a, (unsigned)in->b, (int)p->uses_open_uv);
                    break;
                case TKT_TIROP_VARARG:
                    emitf(b, "    tka_vararg(L, %uU, %uU);\n", (unsigned)in->a, (unsigned)in->b);
                    emit_reload_base(b);
                    break;
                case TKT_TIROP_VARPACK:
                    emitf(b, "    tka_varpack(L, %uU);\n", (unsigned)in->a);
                    emit_reload_base(b);
                    break;
                case TKT_TIROP_ADD: case TKT_TIROP_SUB: case TKT_TIROP_MUL:
                case TKT_TIROP_DIV: case TKT_TIROP_MOD: case TKT_TIROP_POW:
                case TKT_TIROP_IDIV: {
                    static const char *const opfn[7] = { "add", "sub", "mul", "div", "mod", "pow", "idiv" };
                    int can_unbox_arith = (allow_unbox_op && in->ty != TKT_TIR_ANY &&
                                           (in->ty == TKT_TIR_DOUBLE || in->ty == TKT_TIR_INT ||
                                            (in->ty == TKT_TIR_VECTOR && pe->reg_ty[in->b] != TKT_TIR_ANY && pe->reg_ty[in->c] != TKT_TIR_ANY)));
                    if (can_unbox_arith && pe->reg_is_unboxed[in->a]) {
                        emitf(b, "    %s%u = ", reg_prefix(in->ty), (unsigned)in->a);
                        emit_unboxed_arith_expr(b, pe, in, 0, 0);
                        emitf(b, ";\n");
                    } else if (can_unbox_arith) {
                        if (in->ty == TKT_TIR_DOUBLE) emitf(b, "    tki_setnum(base + %u, ", (unsigned)in->a);
                        else if (in->ty == TKT_TIR_INT) emitf(b, "    tki_setint(base + %u, ", (unsigned)in->a);
                        else emitf(b, "    tka_v3_box(base + %u, ", (unsigned)in->a);
                        emit_unboxed_arith_expr(b, pe, in, 0, 0);
                        emitf(b, ");\n");
                    } else if (allow_unbox_op && in->op == TKT_TIROP_MUL &&
                               pe->reg_is_unboxed[in->b] && pe->reg_ty[in->b] == TKT_TIR_DOUBLE &&
                               !pe->reg_is_unboxed[in->c] && !pe->reg_is_unboxed[in->a]) {
                        emitf(b, "    tka_mul_dn(L, &base, %uU, d_r%u, %uU);\n",
                              (unsigned)in->a, (unsigned)in->b, (unsigned)in->c);
                    } else if (allow_unbox_op && in->op == TKT_TIROP_ADD &&
                               pe->reg_is_unboxed[in->b] && pe->reg_ty[in->b] == TKT_TIR_DOUBLE &&
                               !pe->reg_is_unboxed[in->c] && !pe->reg_is_unboxed[in->a]) {
                        emitf(b, "    tka_add_dn(L, &base, %uU, d_r%u, %uU);\n",
                              (unsigned)in->a, (unsigned)in->b, (unsigned)in->c);
                    } else {
                        emit_sync_reg(b, pe, in->b);
                        emit_sync_reg(b, pe, in->c);
                        emitf(b, "    tka_%s(L, &base, %uU, %uU, %uU);\n",
                              opfn[in->op - TKT_TIROP_ADD], (unsigned)in->a, (unsigned)in->b, (unsigned)in->c);
                    }
                    break;
                }
                case TKT_TIROP_ADDK: case TKT_TIROP_SUBK: case TKT_TIROP_MULK:
                case TKT_TIROP_DIVK: case TKT_TIROP_MODK: case TKT_TIROP_POWK:
                case TKT_TIROP_IDIVK: {
                    static const char *const opfn[7] = { "addk", "subk", "mulk", "divk", "modk", "powk", "idivk" };
                    int can_unbox_arith = (allow_unbox_op && in->ty != TKT_TIR_ANY &&
                                           (in->ty == TKT_TIR_DOUBLE || in->ty == TKT_TIR_INT ||
                                            (in->ty == TKT_TIR_VECTOR && pe->reg_ty[in->b] != TKT_TIR_ANY)));
                    if (can_unbox_arith && pe->reg_is_unboxed[in->a]) {
                        emitf(b, "    %s%u = ", reg_prefix(in->ty), (unsigned)in->a);
                        emit_unboxed_arith_expr(b, pe, in, 1, 0);
                        emitf(b, ";\n");
                    } else if (can_unbox_arith) {
                        if (in->ty == TKT_TIR_DOUBLE) emitf(b, "    tki_setnum(base + %u, ", (unsigned)in->a);
                        else if (in->ty == TKT_TIR_INT) emitf(b, "    tki_setint(base + %u, ", (unsigned)in->a);
                        else emitf(b, "    tka_v3_box(base + %u, ", (unsigned)in->a);
                        emit_unboxed_arith_expr(b, pe, in, 1, 0);
                        emitf(b, ");\n");
                    } else {
                        emit_sync_reg(b, pe, in->b);
                        emitf(b, "    tka_%s(L, k, &base, %uU, %uU, %uU);\n",
                              opfn[in->op - TKT_TIROP_ADDK], (unsigned)in->a, (unsigned)in->b, (unsigned)in->c);
                    }
                    break;
                }
                case TKT_TIROP_RSUBK:
                case TKT_TIROP_RDIVK: {
                    int can_unbox_arith = (allow_unbox_op && in->ty != TKT_TIR_ANY &&
                                           (in->ty == TKT_TIR_DOUBLE || in->ty == TKT_TIR_INT ||
                                            (in->ty == TKT_TIR_VECTOR && pe->reg_ty[in->b] != TKT_TIR_ANY)));
                    if (can_unbox_arith && pe->reg_is_unboxed[in->a]) {
                        emitf(b, "    %s%u = ", reg_prefix(in->ty), (unsigned)in->a);
                        emit_unboxed_arith_expr(b, pe, in, 1, 1);
                        emitf(b, ";\n");
                    } else if (can_unbox_arith) {
                        if (in->ty == TKT_TIR_DOUBLE) emitf(b, "    tki_setnum(base + %u, ", (unsigned)in->a);
                        else if (in->ty == TKT_TIR_INT) emitf(b, "    tki_setint(base + %u, ", (unsigned)in->a);
                        else emitf(b, "    tka_v3_box(base + %u, ", (unsigned)in->a);
                        emit_unboxed_arith_expr(b, pe, in, 1, 1);
                        emitf(b, ");\n");
                    } else {
                        emit_sync_reg(b, pe, in->b);
                        emitf(b, "    tka_%s(L, k, &base, %uU, %uU, %uU);\n",
                              in->op == TKT_TIROP_RSUBK ? "rsubk" : "rdivk",
                              (unsigned)in->a, (unsigned)in->b, (unsigned)in->c);
                    }
                    break;
                }
                case TKT_TIROP_NEG:
                    if (allow_unbox_op && in->ty != TKT_TIR_ANY && pe->reg_is_unboxed[in->a] && pe->reg_is_unboxed[in->b]) {
                        if (in->ty == TKT_TIR_DOUBLE)
                            emitf(b, "    d_r%u = -d_r%u;\n", (unsigned)in->a, (unsigned)in->b);
                        else if (in->ty == TKT_TIR_INT)
                            emitf(b, "    i_r%u = tka_ineg(i_r%u);\n", (unsigned)in->a, (unsigned)in->b);
                        else if (in->ty == TKT_TIR_VECTOR)
                            emitf(b, "    v_r%u = tka_v3_neg(v_r%u);\n", (unsigned)in->a, (unsigned)in->b);
                    } else {
                        emit_sync_reg(b, pe, in->b);
                        emitf(b, "    tka_neg(L, &base, %uU, %uU);\n", (unsigned)in->a, (unsigned)in->b);
                    }
                    break;
                case TKT_TIROP_NOT:
                    if (pe->reg_is_unboxed[in->a] && pe->reg_is_unboxed[in->b]) {
                        if (pe->reg_ty[in->b] == TKT_TIR_BOOL)
                            emitf(b, "    b_r%u = !b_r%u;\n", (unsigned)in->a, (unsigned)in->b);
                        else
                            emitf(b, "    b_r%u = 0;\n", (unsigned)in->a);
                    } else {
                        emit_sync_reg(b, pe, in->b);
                        if (pe->reg_is_unboxed[in->a])
                            emitf(b, "    b_r%u = tki_isfalse(base + %u);\n", (unsigned)in->a, (unsigned)in->b);
                        else
                            emitf(b, "    tki_setbool(base + %u, tki_isfalse(base + %u));\n", (unsigned)in->a, (unsigned)in->b);
                    }
                    break;
                case TKT_TIROP_LEN:
                    if (allow_unbox_op && in->packed_op == TKT_PACKED_COUNT && in->struct_id >= 0) {
                        int br_unb = (pe->reg_is_unboxed[in->b] && pe->reg_ty[in->b] == TKT_TIR_PACKED_ARRAY);
                        if (pe->reg_is_unboxed[in->a] && pe->reg_ty[in->a] == TKT_TIR_DOUBLE)
                            emitf(b, "    d_r%u = (double)(", (unsigned)in->a);
                        else
                            emitf(b, "    tki_setnum(base + %u, (double)(", (unsigned)in->a);
                        if (br_unb) emitf(b, "pa_r%u", (unsigned)in->b);
                        else emitf(b, "tka_packed_check(base + %u, 0x%08xU)", (unsigned)in->b, (unsigned)struct_type_hash(m, in->struct_id));
                        if (pe->reg_is_unboxed[in->a] && pe->reg_ty[in->a] == TKT_TIR_DOUBLE)
                            emitf(b, "->len);\n");
                        else
                            emitf(b, "->len));\n");
                        break;
                    }
                    emit_sync_reg(b, pe, in->b);
                    emitf(b, "    tka_len(L, g, &base, %uU, %uU);\n", (unsigned)in->a, (unsigned)in->b);
                    if (pe->reg_is_unboxed[in->a] && pe->reg_ty[in->a] == TKT_TIR_DOUBLE)
                        emitf(b, "    d_r%u = base[%u].u.num;\n", (unsigned)in->a, (unsigned)in->a);
                    break;
                case TKT_TIROP_CAT:
                    emit_sync_range(b, pe, in->b, in->c);
                    emitf(b, "    tka_cat(L, %uU, %uU, %uU, %uU);\n",
                          (unsigned)in->a, (unsigned)in->b, (unsigned)in->c, (unsigned)frame_top);
                    emit_reload_base(b);
                    break;
                case TKT_TIROP_ICAT:
                    emit_sync_range(b, pe, in->b, in->c);
                    emitf(b, "    tka_icat(L, %uU, %uU, %uU, %uU);\n",
                          (unsigned)in->a, (unsigned)in->b, (unsigned)in->c, (unsigned)frame_top);
                    emit_reload_base(b);
                    break;
                case TKT_TIROP_ISTYPE:
                    emit_sync_reg(b, pe, in->b);
                    if (pe->reg_is_unboxed[in->a])
                        emitf(b, "    b_r%u = (base[%u].tag == %uU);\n", (unsigned)in->a, (unsigned)in->b, (unsigned)in->c);
                    else
                        emitf(b, "    tki_setbool(base + %u, base[%u].tag == %uU);\n",
                              (unsigned)in->a, (unsigned)in->b, (unsigned)in->c);
                    break;
                case TKT_TIROP_ISA:
                    emit_sync_reg(b, pe, in->b);
                    emit_sync_reg(b, pe, in->c);
                    if (pe->reg_is_unboxed[in->a])
                        emitf(b, "    b_r%u = tka_isa(g, base, %uU, %uU);\n", (unsigned)in->a, (unsigned)in->b, (unsigned)in->c);
                    else
                        emitf(b, "    tki_setbool(base + %u, tka_isa(g, base, %uU, %uU));\n",
                              (unsigned)in->a, (unsigned)in->b, (unsigned)in->c);
                    break;
                case TKT_TIROP_UNWRAP:
                    if (!pe->reg_is_unboxed[in->a])
                        emitf(b, "    if (tki_unlikely(tki_isnil(base + %u))) tka_unwrap_err(L);\n", (unsigned)in->a);
                    break;
                case TKT_TIROP_JMP:
                    emitf(b, "    goto bb_%d;\n", (int)in->imm);
                    break;
                case TKT_TIROP_LOOP:
                    if (in->yield_id) {
                        emitf(b, "    if (tki_unlikely(g->interruptreq)) {\n");
                        emitf(b, "        tka_set_state(L, %u); if (tka_interrupt_slow(L) < 0) {\n", (unsigned)in->yield_id);
                        emit_spill_all_unboxed(b, pe, "            ");
                        emitf(b, "            return -1;\n        }\n");
                        emitf(b, "y_%u:\n", (unsigned)in->yield_id);
                        if (has_try) emitf(b, "        ctx->handler_bb = %d; ctx->try_reg = %uU;\n", (int)blk->handler_bb, (unsigned)blk->try_reg);
                        emitf(b, "        base = L->stack + L->ci->base;\n");
                        emit_reload_all_unboxed(b, m, pe, "        ");
                        emitf(b, "    }\n");
                    }
                    emitf(b, "    goto bb_%d;\n", (int)in->imm);
                    break;
                case TKT_TIROP_JT:
                    if (pe->reg_is_unboxed[in->a]) {
                        if (pe->reg_ty[in->a] == TKT_TIR_BOOL)
                            emitf(b, "    if (b_r%u) goto bb_%d;\n", (unsigned)in->a, (int)in->imm);
                        else
                            emitf(b, "    goto bb_%d;\n", (int)in->imm);
                    } else {
                        emitf(b, "    if (!tki_isfalse(base + %u)) goto bb_%d;\n", (unsigned)in->a, (int)in->imm);
                    }
                    break;
                case TKT_TIROP_JF:
                    if (pe->reg_is_unboxed[in->a]) {
                        if (pe->reg_ty[in->a] == TKT_TIR_BOOL)
                            emitf(b, "    if (!b_r%u) goto bb_%d;\n", (unsigned)in->a, (int)in->imm);
                    } else {
                        emitf(b, "    if (tki_isfalse(base + %u)) goto bb_%d;\n", (unsigned)in->a, (int)in->imm);
                    }
                    break;
                case TKT_TIROP_JNIL:
                    if (!pe->reg_is_unboxed[in->a])
                        emitf(b, "    if (tki_isnil(base + %u)) goto bb_%d;\n", (unsigned)in->a, (int)in->imm);
                    break;
                case TKT_TIROP_JNNIL:
                    if (pe->reg_is_unboxed[in->a])
                        emitf(b, "    goto bb_%d;\n", (int)in->imm);
                    else
                        emitf(b, "    if (!tki_isnil(base + %u)) goto bb_%d;\n", (unsigned)in->a, (int)in->imm);
                    break;
                case TKT_TIROP_JEQ: case TKT_TIROP_JNE:
                case TKT_TIROP_JLT: case TKT_TIROP_JLE:
                case TKT_TIROP_JNLT: case TKT_TIROP_JNLE:
                    if (allow_unbox_op &&
                        (in->ty == TKT_TIR_DOUBLE || in->ty == TKT_TIR_INT || in->ty == TKT_TIR_BOOL ||
                         (in->ty == TKT_TIR_VECTOR && (in->op == TKT_TIROP_JEQ || in->op == TKT_TIROP_JNE))) &&
                        pe->reg_is_unboxed[in->a] && pe->reg_is_unboxed[in->b]) {
                        if (in->ty == TKT_TIR_VECTOR) {
                            emitf(b, "    if (%stka_v3_eq(v_r%u, v_r%u)) goto bb_%d;\n",
                                  in->op == TKT_TIROP_JNE ? "!" : "",
                                  (unsigned)in->a, (unsigned)in->b, (int)in->imm);
                        } else {
                            const char *pf = reg_prefix(in->ty);
                            const char *opstr = "==";
                            int neg = 0;
                            if (in->op == TKT_TIROP_JEQ) opstr = "==";
                            else if (in->op == TKT_TIROP_JNE) opstr = "!=";
                            else if (in->op == TKT_TIROP_JLT) opstr = "<";
                            else if (in->op == TKT_TIROP_JLE) opstr = "<=";
                            else if (in->op == TKT_TIROP_JNLT) { opstr = "<"; neg = 1; }
                            else if (in->op == TKT_TIROP_JNLE) { opstr = "<="; neg = 1; }
                            if (neg)
                                emitf(b, "    if (!(%s%u %s %s%u)) goto bb_%d;\n",
                                      pf, (unsigned)in->a, opstr, pf, (unsigned)in->b, (int)in->imm);
                            else
                                emitf(b, "    if (%s%u %s %s%u) goto bb_%d;\n",
                                      pf, (unsigned)in->a, opstr, pf, (unsigned)in->b, (int)in->imm);
                        }
                    } else {
                        const char *fn = (in->op == TKT_TIROP_JEQ || in->op == TKT_TIROP_JNE) ? "tka_eq"
                                       : (in->op == TKT_TIROP_JLT || in->op == TKT_TIROP_JNLT) ? "tka_lt" : "tka_le";
                        int neg = (in->op == TKT_TIROP_JNE || in->op == TKT_TIROP_JNLT || in->op == TKT_TIROP_JNLE);
                        emit_sync_reg(b, pe, in->a);
                        emit_sync_reg(b, pe, in->b);
                        emitf(b, "    if (%s%s(L, &base, %uU, %uU)) goto bb_%d;\n",
                              neg ? "!" : "", fn, (unsigned)in->a, (unsigned)in->b, (int)in->imm);
                    }
                    break;
                case TKT_TIROP_JEQK:
                case TKT_TIROP_JNEK: {
                    const tkt_TirConst *kc = &p->consts[in->extra];
                    uint8_t kty = (kc->kind == TKT_TIR_KNUMBER) ? TKT_TIR_DOUBLE
                                : (kc->kind == TKT_TIR_KINTEGER) ? TKT_TIR_INT
                                : (kc->kind == TKT_TIR_KTRUE || kc->kind == TKT_TIR_KFALSE) ? TKT_TIR_BOOL
                                : (kc->kind == TKT_TIR_KVECTOR) ? TKT_TIR_VECTOR : TKT_TIR_ANY;
                    if (allow_unbox_op && pe->reg_is_unboxed[in->a] && pe->reg_ty[in->a] == kty && kty != TKT_TIR_ANY) {
                        if (kty == TKT_TIR_VECTOR) {
                            emitf(b, "    if (%stka_v3_eq(v_r%u, ",
                                  in->op == TKT_TIROP_JNEK ? "!" : "", (unsigned)in->a);
                            emit_const_scalar(b, kc);
                            emitf(b, ")) goto bb_%d;\n", (int)in->imm);
                        } else {
                            emitf(b, "    if (%s%u %s ", reg_prefix(kty), (unsigned)in->a,
                                  in->op == TKT_TIROP_JEQK ? "==" : "!=");
                            emit_const_scalar(b, kc);
                            emitf(b, ") goto bb_%d;\n", (int)in->imm);
                        }
                    } else {
                        emit_sync_reg(b, pe, in->a);
                        emitf(b, "    if (%stka_eqk(k, base, %uU, %uU)) goto bb_%d;\n",
                              in->op == TKT_TIROP_JNEK ? "!" : "",
                              (unsigned)in->a, (unsigned)in->extra, (int)in->imm);
                    }
                    break;
                }
                case TKT_TIROP_JTABLE: {
                    const tkt_TirConst *kc = &p->consts[in->imm];
                    uint32_t j, k;
                    emit_sync_reg(b, pe, in->a);
                    emitf(b, "    switch (tka_jtable(L, ps, %uU, %dU)) {\n", (unsigned)in->a, (int)in->imm);
                    for (j = 0; j < kc->u.jumps.nentries; j++) {
                        uint32_t tbb = kc->u.jumps.entries[j].target_bb;
                        int dup = 0;
                        for (k = 0; k < j; k++) {
                            if (kc->u.jumps.entries[k].target_bb == tbb) {
                                dup = 1;
                                break;
                            }
                        }
                        if (!dup)
                            emitf(b, "    case %u: goto bb_%u;\n", (unsigned)tbb, (unsigned)tbb);
                    }
                    emitf(b, "    default: break;\n    }\n");
                    break;
                }
                case TKT_TIROP_NFORPREP:
                    if (allow_unbox_op && pe->reg_is_unboxed[in->a] &&
                        pe->reg_is_unboxed[in->a + 1] && pe->reg_is_unboxed[in->a + 2]) {
                        emitf(b, "    if (!(d_r%u > 0.0 ? (d_r%u %s d_r%u) : (d_r%u %s d_r%u))) goto bb_%d;\n",
                              (unsigned)(in->a + 2),
                              (unsigned)in->a, in->extra ? "<" : "<=", (unsigned)(in->a + 1),
                              (unsigned)in->a, in->extra ? ">" : ">=", (unsigned)(in->a + 1), (int)in->imm);
                    } else {
                        emit_sync_range(b, pe, in->a, (uint8_t)(in->a + 2));
                        emitf(b, "    if (tka_nforprep(L, %uU, %u)) { base = L->stack + L->ci->base; goto bb_%d; }\n",
                              (unsigned)in->a, (unsigned)in->extra, (int)in->imm);
                        emit_reload_base(b);
                    }
                    break;
                case TKT_TIROP_NFORLOOP:
                    if (allow_unbox_op && pe->reg_is_unboxed[in->a] &&
                        pe->reg_is_unboxed[in->a + 1] && pe->reg_is_unboxed[in->a + 2]) {
                        emitf(b, "    d_r%u += d_r%u;\n", (unsigned)in->a, (unsigned)(in->a + 2));
                        emitf(b, "    if (d_r%u > 0.0 ? (d_r%u %s d_r%u) : (d_r%u %s d_r%u)) {\n",
                              (unsigned)(in->a + 2),
                              (unsigned)in->a, in->extra ? "<" : "<=", (unsigned)(in->a + 1),
                              (unsigned)in->a, in->extra ? ">" : ">=", (unsigned)(in->a + 1));
                    } else {
                        emitf(b, "    if (tka_nforloop(base, %uU, %u)) {\n", (unsigned)in->a, (unsigned)in->extra);
                    }
                    if (in->yield_id) {
                        emitf(b, "        if (tki_unlikely(g->interruptreq)) {\n");
                        emitf(b, "            tka_set_state(L, %u); if (tka_interrupt_slow(L) < 0) {\n", (unsigned)in->yield_id);
                        emit_spill_all_unboxed(b, pe, "                ");
                        emitf(b, "                return -1;\n            }\n");
                        emitf(b, "y_%u:\n", (unsigned)in->yield_id);
                        if (has_try) emitf(b, "            ctx->handler_bb = %d; ctx->try_reg = %uU;\n", (int)blk->handler_bb, (unsigned)blk->try_reg);
                        emitf(b, "            base = L->stack + L->ci->base;\n");
                        emit_reload_all_unboxed(b, m, pe, "            ");
                        emitf(b, "        }\n");
                    }
                    emitf(b, "        goto bb_%d;\n    }\n", (int)in->imm);
                    break;
                case TKT_TIROP_RFORPREP:
                    if (allow_unbox_op && pe->reg_is_unboxed[in->a] && pe->reg_is_unboxed[in->a + 1]) {
                        emitf(b, "    if (!(d_r%u %s d_r%u)) goto bb_%d;\n",
                              (unsigned)in->a, in->extra ? "<" : "<=", (unsigned)(in->a + 1), (int)in->imm);
                    } else {
                        emit_sync_range(b, pe, in->a, (uint8_t)(in->a + 1));
                        emitf(b, "    if (tka_rforprep(L, %uU, %u)) { base = L->stack + L->ci->base; goto bb_%d; }\n",
                              (unsigned)in->a, (unsigned)in->extra, (int)in->imm);
                        emit_reload_base(b);
                    }
                    break;
                case TKT_TIROP_RFORLOOP:
                case TKT_TIROP_RFORLOOPX:
                    if (allow_unbox_op && pe->reg_is_unboxed[in->a] && pe->reg_is_unboxed[in->a + 1]) {
                        emitf(b, "    d_r%u += 1.0;\n", (unsigned)in->a);
                        emitf(b, "    if (tki_likely(d_r%u %s d_r%u)) {\n",
                              (unsigned)in->a, in->op == TKT_TIROP_RFORLOOPX ? "<" : "<=", (unsigned)(in->a + 1));
                    } else {
                        emitf(b, "    if (tki_likely(%s(base, %uU))) {\n",
                              in->op == TKT_TIROP_RFORLOOPX ? "tka_rforloopx" : "tka_rforloop", (unsigned)in->a);
                    }
                    if (in->yield_id) {
                        emitf(b, "        if (tki_unlikely(g->interruptreq)) {\n");
                        emitf(b, "            tka_set_state(L, %u); if (tka_interrupt_slow(L) < 0) {\n", (unsigned)in->yield_id);
                        emit_spill_all_unboxed(b, pe, "                ");
                        emitf(b, "                return -1;\n            }\n");
                        emitf(b, "y_%u:\n", (unsigned)in->yield_id);
                        if (has_try) emitf(b, "            ctx->handler_bb = %d; ctx->try_reg = %uU;\n", (int)blk->handler_bb, (unsigned)blk->try_reg);
                        emitf(b, "            base = L->stack + L->ci->base;\n");
                        emit_reload_all_unboxed(b, m, pe, "            ");
                        emitf(b, "        }\n");
                    }
                    emitf(b, "        goto bb_%d;\n    }\n", (int)in->imm);
                    break;
                case TKT_TIROP_AFORPREP:
                    emit_sync_reg(b, pe, in->a);
                    emitf(b, "    tka_aforprep(L, %uU, %u);\n", (unsigned)in->a, (unsigned)in->extra);
                    emit_reload_base(b);
                    emitf(b, "    goto bb_%d;\n", (int)in->imm);
                    break;
                case TKT_TIROP_AFORLOOP:
                    emitf(b, "    if (tka_aforloop(L, &base, %uU, %u, %uU)) {\n",
                          (unsigned)in->a, (unsigned)in->extra, (unsigned)frame_top);
                    if (in->yield_id) {
                        emitf(b, "        if (tki_unlikely(g->interruptreq)) {\n");
                        emitf(b, "            tka_set_state(L, %u); if (tka_interrupt_slow(L) < 0) {\n", (unsigned)in->yield_id);
                        emit_spill_all_unboxed(b, pe, "                ");
                        emitf(b, "                return -1;\n            }\n");
                        emitf(b, "y_%u:\n", (unsigned)in->yield_id);
                        if (has_try) emitf(b, "            ctx->handler_bb = %d; ctx->try_reg = %uU;\n", (int)blk->handler_bb, (unsigned)blk->try_reg);
                        emitf(b, "            base = L->stack + L->ci->base;\n");
                        emit_reload_all_unboxed(b, m, pe, "            ");
                        emitf(b, "        }\n");
                    }
                    emitf(b, "        goto bb_%d;\n    }\n", (int)in->imm);
                    break;
                case TKT_TIROP_GFORPREP:
                    emit_sync_range(b, pe, in->a, (uint8_t)(in->a + 2));
                    emitf(b, "    tka_gforprep(L, %uU);\n", (unsigned)in->a);
                    emit_reload_base(b);
                    emitf(b, "    goto bb_%d;\n", (int)in->imm);
                    break;
                case TKT_TIROP_GFORLOOP:
                    emitf(b, "    if (tka_gforloop(L, %uU, %uU)) {\n", (unsigned)in->a, (unsigned)frame_top);
                    if (in->yield_id) {
                        emitf(b, "        if (tki_unlikely(g->interruptreq)) {\n");
                        emitf(b, "            tka_set_state(L, %u); if (tka_interrupt_slow(L) < 0) {\n", (unsigned)in->yield_id);
                        emit_spill_all_unboxed(b, pe, "                ");
                        emitf(b, "                return -1;\n            }\n");
                        emitf(b, "y_%u:\n", (unsigned)in->yield_id);
                        if (has_try) emitf(b, "            ctx->handler_bb = %d; ctx->try_reg = %uU;\n", (int)blk->handler_bb, (unsigned)blk->try_reg);
                        emitf(b, "            base = L->stack + L->ci->base;\n");
                        emit_reload_all_unboxed(b, m, pe, "            ");
                        emitf(b, "        }\n");
                    }
                    emitf(b, "        base = L->stack + L->ci->base;\n");
                    emitf(b, "        goto bb_%d;\n    }\n", (int)in->imm);
                    emit_reload_base(b);
                    break;
                case TKT_TIROP_CLOSURE:
                    /* Ensure any immutable UPVAL-captured unboxed register is synced to base[] before tka_closure reads it! */
                    {
                        const tkt_TirProto *ch = &m->protos[p->children[in->imm]];
                        uint32_t u;
                        for (u = 0; u < ch->nupvals; u++) {
                            if (ch->upvals[u].kind == TKT_TIR_UPVAL)
                                emit_sync_reg(b, pe, ch->upvals[u].idx);
                        }
                    }
                    emitf(b, "    tka_closure(L, ps, %dU, %uU);\n", (int)in->imm, (unsigned)in->a);
                    emit_reload_base(b);
                    break;
                case TKT_TIROP_TRY:
                case TKT_TIROP_ENDTRY:
                    break;
                case TKT_TIROP_THROW:
                    emit_sync_reg(b, pe, in->a);
                    emitf(b, "    tka_throw(L, %uU, %uU);\n", (unsigned)in->a, (unsigned)frame_top);
                    break;
                default:
                    break;
                }
            }
        }
    }

    emitf(b, "    return 0;\n}\n\n");
    free(bb_used);

    if (has_try) {
        emitf(b, "static int p%u_%s(tk_State *L)\n{\n", (unsigned)p->id, entry_name);
        emitf(b, "    tka_ProtoState *ps = tka_pstate(L, %uU);\n", (unsigned)p->id);
        if (is_vararg) {
            emitf(b, "    (void)tka_enter(L, %uU, %uU, 1, %uU);\n",
                  (unsigned)p->nparams, (unsigned)p->maxregs, (unsigned)p->linedefined);
        } else {
            emitf(b, "    (void)tka_enter_fixed(L, %uU, %uU, %uU);\n",
                  (unsigned)p->nparams, (unsigned)p->maxregs, (unsigned)p->linedefined);
        }
        emitf(b, "    return tka_run_protected(L, p%u_body, ps, 0, TK_OK, %uU);\n}\n\n",
              (unsigned)p->id, (unsigned)frame_top);
        if (may_yield) {
            emitf(b, "static int p%u_cont(tk_State *L, int status)\n{\n", (unsigned)p->id);
            emitf(b, "    tka_ProtoState *ps = tka_pstate(L, %uU);\n", (unsigned)p->id);
            emitf(b, "    return tka_run_protected(L, p%u_body, ps, tka_get_state(L), status, %uU);\n}\n\n",
                  (unsigned)p->id, (unsigned)frame_top);
        }
    } else if (may_yield) {
        emitf(b, "static int p%u_%s(tk_State *L)\n{\n", (unsigned)p->id, entry_name);
        emitf(b, "    tka_ProtoState *ps = tka_pstate(L, %uU);\n", (unsigned)p->id);
        if (is_vararg) {
            emitf(b, "    tk_Value *base = tka_enter(L, %uU, %uU, 1, %uU);\n",
                  (unsigned)p->nparams, (unsigned)p->maxregs, (unsigned)p->linedefined);
        } else {
            emitf(b, "    tk_Value *base = tka_enter_fixed(L, %uU, %uU, %uU);\n",
                  (unsigned)p->nparams, (unsigned)p->maxregs, (unsigned)p->linedefined);
        }
        emitf(b, "    return p%u_body(L, ps, base, 0);\n}\n\n", (unsigned)p->id);
        emitf(b, "static int p%u_cont(tk_State *L, int status)\n{\n", (unsigned)p->id);
        emitf(b, "    tka_ProtoState *ps = tka_pstate(L, %uU);\n", (unsigned)p->id);
        emitf(b, "    (void)status;\n");
        emitf(b, "    return p%u_body(L, ps, L->stack + L->ci->base, tka_get_state(L));\n}\n\n",
              (unsigned)p->id);
    }

    if (p->has_fast_abi)
        emit_fast_thunk(m, p, b);
}

/* ---- Emit cross-module leaf header (tork_inlines.h) ---- */

int aot_emit_inlines_h(const tkt_TirModule *const *mods, const char *const *syms,
                       uint32_t nmods, Buf *b)
{
    uint32_t mi, pi;
    emitf(b, "/* Generated by tork build --aot. Cross-module pure inline leaf helpers. */\n");
    emitf(b, "#ifndef TORK_AOT_INLINES_H\n#define TORK_AOT_INLINES_H\n\n");
    emitf(b, "#include \"tork_aot.h\"\n\n");
    for (mi = 0; mi < nmods; mi++) {
        const tkt_TirModule *m = mods[mi];
        char pfx[96];
        snprintf(pfx, sizeof pfx, "%s_", syms[mi]);
        for (pi = 0; pi < m->nprotos; pi++) {
            const tkt_TirProto *p = &m->protos[pi];
            if (p->has_fast_abi && p->is_inline_leaf) {
                /* Only emit scalar leaf functions with no intra-module calls or module-local struct types. */
                uint32_t ii, ri;
                int self_contained = 1;
                if (p->ret_ty == TKT_TIR_STRUCT || p->ret_ty == TKT_TIR_PACKED_ARRAY)
                    self_contained = 0;
                for (ri = 0; self_contained && ri < p->nparams; ri++) {
                    if (p->param_ty[ri] == TKT_TIR_STRUCT || p->param_ty[ri] == TKT_TIR_PACKED_ARRAY)
                        self_contained = 0;
                }
                for (ri = 0; self_contained && ri < p->maxregs; ri++) {
                    if (p->reg_ty[ri] == TKT_TIR_STRUCT || p->reg_ty[ri] == TKT_TIR_PACKED_ARRAY ||
                        p->reg_ptr_struct[ri] >= 0)
                        self_contained = 0;
                }
                for (ii = 0; self_contained && ii < p->ninsts; ii++) {
                    if (p->insts[ii].op == TKT_TIROP_CALL &&
                        (p->insts[ii].direct_proto >= 0 || p->insts[ii].extern_id >= 0)) {
                        self_contained = 0;
                        break;
                    }
                }
                if (self_contained)
                    emit_fast_proto(m, p, pfx, b);
            }
        }
    }
    emitf(b, "#endif /* TORK_AOT_INLINES_H */\n");
    return !b->failed;
}

/* ---- Emit full C99 module translation unit ---- */

static int is_export_scalar(uint8_t ty)
{
    return ty == TKT_TIR_DOUBLE || ty == TKT_TIR_INT || ty == TKT_TIR_BOOL || ty == TKT_TIR_VECTOR;
}

static int proto_is_c_exportable(const tkt_TirModule *m, const tkt_TirProto *p)
{
    uint32_t k;
    if (!p->is_public || !p->has_fast_abi || p->owner_struct >= 0 || p->name_str == 0)
        return 0;
    if (p->nrets > 1)
        return 0;
    if (p->nrets == 1) {
        if (is_export_scalar(p->ret_ty)) {
            /* ok */
        } else if (p->ret_ty == TKT_TIR_STRUCT && p->ret_struct >= 0 &&
                   (uint32_t)p->ret_struct < m->nstructs &&
                   m->structs[p->ret_struct].is_value && m->structs[p->ret_struct].is_public) {
            /* ok */
        } else {
            return 0;
        }
    }
    for (k = 0; k < p->nparams; k++) {
        uint8_t pt = p->param_ty[k];
        if (is_export_scalar(pt) || pt == TKT_TIR_PACKED_ARRAY) {
            /* ok */
        } else if (pt == TKT_TIR_STRUCT && p->param_struct[k] >= 0 &&
                   (uint32_t)p->param_struct[k] < m->nstructs &&
                   m->structs[p->param_struct[k]].is_value && m->structs[p->param_struct[k]].is_public) {
            /* ok */
        } else {
            return 0;
        }
    }
    return 1;
}

static void emit_export_ident(Buf *b, const char *s, size_t len)
{
    size_t i;
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        char out = ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '_') ? (char)c : '_';
        buf_add(b, &out, 1);
    }
}

static void emit_export_type(Buf *b, const tkt_TirModule *m, uint8_t ty, int16_t sid, int as_ptr)
{
    switch (ty) {
    case TKT_TIR_DOUBLE: emitf(b, "double"); break;
    case TKT_TIR_INT:    emitf(b, "int64_t"); break;
    case TKT_TIR_BOOL:   emitf(b, "int"); break;
    case TKT_TIR_VECTOR: emitf(b, "tka_Vec3"); break;
    case TKT_TIR_PACKED_ARRAY: emitf(b, "tka_PackedArr *"); break;
    case TKT_TIR_STRUCT:
        emitf(b, "tork_");
        emit_export_ident(b, m->structs[sid].name, strlen(m->structs[sid].name));
        if (as_ptr)
            emitf(b, " *");
        break;
    default:
        emitf(b, "void");
        break;
    }
}

int aot_emit_module_c99(const tkt_TirModule *m, const char *mod_sym,
                        int strip_lines, const char *extern_header,
                        int has_inlines_h, const char *export_mod_alias,
                        Buf *b)
{
    uint32_t i, j, k;

    emitf(b, "/* Generated by tork build --aot (%s). Do not edit. */\n",
          m->chunkname ? m->chunkname : "<chunk>");
    emitf(b, "#define TORK_AOT_INLINE_VM 1\n");
    emitf(b, "#include \"tork_aot.h\"\n");
    if (has_inlines_h)
        emitf(b, "#include \"tork_inlines.h\"\n");
    if (extern_header && *extern_header)
        emitf(b, "#include \"%s\"\n", extern_header);
    emitf(b, "\n");

    /* Emit extern prototypes for any referenced direct host symbols when no header was given. */
    if ((!extern_header || !*extern_header) && m->nexterns > 0) {
        uint8_t *used = (uint8_t *)calloc(m->nexterns, 1);
        if (used) {
            for (i = 0; i < m->nprotos; i++) {
                const tkt_TirProto *p = &m->protos[i];
                for (j = 0; j < p->ninsts; j++) {
                    if (p->insts[j].op == TKT_TIROP_CALL && p->insts[j].extern_id >= 0 &&
                        (uint32_t)p->insts[j].extern_id < m->nexterns)
                        used[p->insts[j].extern_id] = 1;
                }
            }
            for (i = 0; i < m->nexterns; i++) {
                const tkt_TirExtern *ef = &m->externs[i];
                int first = 1;
                if (!used[i])
                    continue;
                emitf(b, "extern %s %s(",
                      ef->nrets == 1 ? c_type_for_tir(ef->ret_type) : "void", ef->c_symbol);
                if (ef->pass_state) {
                    emitf(b, "tk_State *");
                    first = 0;
                }
                for (j = 0; j < ef->nparams; j++) {
                    emitf(b, "%s%s", first ? "" : ", ", c_type_for_tir(ef->param_types[j]));
                    first = 0;
                }
                if (first)
                    emitf(b, "void");
                emitf(b, ");\n");
            }
            emitf(b, "\n");
            free(used);
        }
    }

    /* Emit value struct flat C99 layouts, _Static_assert checks, and box/unbox helpers. */
    for (i = 0; i < m->nstructs; i++) {
        const tkt_TirStruct *st = &m->structs[i];
        uint32_t th;
        if (!st->is_value)
            continue;
        th = struct_type_hash(m, (int16_t)i);
        if (st->is_public && st->name) {
            emitf(b, "typedef struct tork_");
            emit_export_ident(b, st->name, strlen(st->name));
            emitf(b, " {\n");
        } else {
            emitf(b, "typedef struct tork_s_%u {\n", (unsigned)i);
        }
        if (st->nfields == 0) {
            emitf(b, "    int _empty;\n");
        } else {
            for (j = 0; j < st->nfields; j++) {
                const tkt_TirStructField *fld = &st->fields[j];
                emitf(b, "    ");
                emit_c_type_ext(b, fld->ty, fld->nested_sid, 0);
                emitf(b, " ");
                emit_c_field_name(b, fld->name);
                emitf(b, ";\n");
            }
        }
        if (st->is_public && st->name) {
            emitf(b, "} tork_");
            emit_export_ident(b, st->name, strlen(st->name));
            emitf(b, ";\ntypedef tork_");
            emit_export_ident(b, st->name, strlen(st->name));
            emitf(b, " tork_s_%u;\n", (unsigned)i);
        } else {
            emitf(b, "} tork_s_%u;\n", (unsigned)i);
        }
        emitf(b, "#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L\n");
        emitf(b, "_Static_assert(sizeof(tork_s_%u) == %uU, \"tork_s_%u size mismatch\");\n",
              (unsigned)i, (unsigned)st->c_size, (unsigned)i);
        for (j = 0; j < st->nfields; j++) {
            emitf(b, "_Static_assert(offsetof(tork_s_%u, ", (unsigned)i);
            emit_c_field_name(b, st->fields[j].name);
            emitf(b, ") == %uU, \"tork_s_%u offset mismatch\");\n",
                  (unsigned)st->fields[j].c_offset, (unsigned)i);
        }
        emitf(b, "#endif\n");

        /* Default initializer helper. */
        emitf(b, "static inline tork_s_%u tka_init_s%u(void)\n{\n", (unsigned)i, (unsigned)i);
        emitf(b, "    tork_s_%u s;\n    memset(&s, 0, sizeof s);\n", (unsigned)i);
        for (j = 0; j < st->nfields; j++) {
            const tkt_TirStructField *fld = &st->fields[j];
            if (fld->ty == TKT_TIR_STRUCT && fld->nested_sid >= 0) {
                emitf(b, "    s."); emit_c_field_name(b, fld->name);
                emitf(b, " = tka_init_s%d();\n", (int)fld->nested_sid);
            } else if (fld->has_default) {
                emitf(b, "    s."); emit_c_field_name(b, fld->name); emitf(b, " = ");
                if (fld->ty == TKT_TIR_DOUBLE) emit_double_expr(b, fld->def_num);
                else if (fld->ty == TKT_TIR_INT) emit_i64_lit(b, fld->def_i64);
                else if (fld->ty == TKT_TIR_BOOL) emitf(b, "%d", fld->def_bool ? 1 : 0);
                else emitf(b, "tka_v3_make((float)%g, (float)%g, (float)%g)",
                           (double)fld->def_vec[0], (double)fld->def_vec[1], (double)fld->def_vec[2]);
                emitf(b, ";\n");
            }
        }
        emitf(b, "    return s;\n}\n");

        /* Cold dynamic boxing helper (for Any/VM escape). */
        emitf(b, "static const tka_PackedOps s%u_packed_ops;\n", (unsigned)i);
        emitf(b, "static void tka_box_s%u(tk_State *L, const void *elem)\n{\n", (unsigned)i);
        emitf(b, "    const tork_s_%u *s = (const tork_s_%u *)elem;\n", (unsigned)i, (unsigned)i);
        emitf(b, "    (void)s;\n    tk_createtable(L, 0, %u);\n", (unsigned)st->nfields);
        for (j = 0; j < st->nfields; j++) {
            const tkt_TirStructField *fld = &st->fields[j];
            if (fld->ty == TKT_TIR_DOUBLE) {
                emitf(b, "    tk_pushnumber(L, s->"); emit_c_field_name(b, fld->name); emitf(b, ");\n");
            } else if (fld->ty == TKT_TIR_INT) {
                emitf(b, "    tk_pushinteger(L, s->"); emit_c_field_name(b, fld->name); emitf(b, ");\n");
            } else if (fld->ty == TKT_TIR_BOOL) {
                emitf(b, "    tk_pushboolean(L, s->"); emit_c_field_name(b, fld->name); emitf(b, ");\n");
            } else if (fld->ty == TKT_TIR_VECTOR) {
                emitf(b, "    tk_pushvector(L, s->"); emit_c_field_name(b, fld->name);
                emitf(b, ".x, s->"); emit_c_field_name(b, fld->name);
                emitf(b, ".y, s->"); emit_c_field_name(b, fld->name); emitf(b, ".z);\n");
            } else if (fld->ty == TKT_TIR_STRUCT && fld->nested_sid >= 0) {
                emitf(b, "    tka_box_s%d(L, &s->", (int)fld->nested_sid);
                emit_c_field_name(b, fld->name); emitf(b, ");\n");
            }
            emitf(b, "    tk_setfield(L, -2, ");
            emit_c_string_lit(b, fld->name, strlen(fld->name));
            emitf(b, ");\n");
        }
        emitf(b, "    tka_set_struct_mt(L, &s%u_packed_ops);\n}\n", (unsigned)i);

        /* Cold dynamic unboxing helper (from Tork table into flat C struct). */
        emitf(b, "static int tka_unbox_s%u(tk_State *L, int idx, void *out)\n{\n", (unsigned)i);
        emitf(b, "    tork_s_%u *s = (tork_s_%u *)out;\n", (unsigned)i, (unsigned)i);
        emitf(b, "    int aidx = tk_absindex(L, idx);\n");
        emitf(b, "    (void)s; (void)aidx;\n");
        emitf(b, "    if (!tk_istable(L, aidx)) return 0;\n");
        emitf(b, "    *s = tka_init_s%u();\n", (unsigned)i);
        for (j = 0; j < st->nfields; j++) {
            const tkt_TirStructField *fld = &st->fields[j];
            emitf(b, "    tk_getfield(L, aidx, ");
            emit_c_string_lit(b, fld->name, strlen(fld->name));
            emitf(b, ");\n");
            if (fld->ty == TKT_TIR_DOUBLE) {
                emitf(b, "    if (tk_type(L, -1) != TK_TNUMBER) { tk_pop(L, 1); return 0; }\n");
                emitf(b, "    s->"); emit_c_field_name(b, fld->name); emitf(b, " = tk_tonumber(L, -1);\n");
            } else if (fld->ty == TKT_TIR_INT) {
                emitf(b, "    if (tk_type(L, -1) != TK_TINTEGER) { tk_pop(L, 1); return 0; }\n");
                emitf(b, "    s->"); emit_c_field_name(b, fld->name); emitf(b, " = tk_tointeger(L, -1);\n");
            } else if (fld->ty == TKT_TIR_BOOL) {
                emitf(b, "    if (tk_type(L, -1) != TK_TBOOLEAN) { tk_pop(L, 1); return 0; }\n");
                emitf(b, "    s->"); emit_c_field_name(b, fld->name); emitf(b, " = tk_toboolean(L, -1);\n");
            } else if (fld->ty == TKT_TIR_VECTOR) {
                emitf(b, "    { const float *_v = tk_tovector(L, -1); if (!_v) { tk_pop(L, 1); return 0; } s->");
                emit_c_field_name(b, fld->name); emitf(b, " = tka_v3_make(_v[0], _v[1], _v[2]); }\n");
            } else if (fld->ty == TKT_TIR_STRUCT && fld->nested_sid >= 0) {
                emitf(b, "    if (!tka_unbox_s%d(L, -1, &s->", (int)fld->nested_sid);
                emit_c_field_name(b, fld->name); emitf(b, ")) { tk_pop(L, 1); return 0; }\n");
            }
            emitf(b, "    tk_pop(L, 1);\n");
        }
        emitf(b, "    return 1;\n}\n");

        emitf(b, "static const tka_PackedOps s%u_packed_ops = { ", (unsigned)i);
        emit_c_string_lit(b, st->name, strlen(st->name));
        emitf(b, ", (uint32_t)sizeof(tork_s_%u), 0x%08xU, tka_box_s%u, tka_unbox_s%u };\n\n",
              (unsigned)i, (unsigned)th, (unsigned)i, (unsigned)i);
    }

    /* Forward declarations of prototype entry, fast-ABI, and continuation functions. */
    for (i = 0; i < m->nprotos; i++) {
        const tkt_TirProto *p = &m->protos[i];
        emitf(b, "static int p%u_entry(tk_State *L);\n", (unsigned)i);
        if (p->has_fast_abi) {
            emit_fast_sig(b, p, NULL);
            emitf(b, ";\n");
            emitf(b, "static int p%u_boxed(tk_State *L);\n", (unsigned)i);
        }
        if (p->may_yield)
            emitf(b, "static int p%u_cont(tk_State *L, int status);\n", (unsigned)i);
    }
    emitf(b, "\n");

    /* Emit string pool (byte arrays for long/binary strings to stay C99 pedantic-clean). */
    for (i = 0; i < m->nstrings; i++) {
        const tkt_TirString *s = &m->strings[i];
        int has_nul = (s->len > 0 && memchr(s->data, '\0', s->len) != NULL);
        if (s->len > 512 || has_nul) {
            emitf(b, "static const unsigned char str_%u[%u] = {", (unsigned)i, (unsigned)(s->len + 1));
            for (j = 0; j < s->len; j++) {
                if ((j & 15u) == 0) emitf(b, "\n    ");
                emitf(b, "0x%02xU,", (unsigned)(unsigned char)s->data[j]);
            }
            emitf(b, " 0x00U\n};\n");
        } else {
            emitf(b, "static const char str_%u[] = ", (unsigned)i);
            emit_c_string_lit(b, s->data, s->len);
            emitf(b, ";\n");
        }
    }
    if (m->nstrings > 0) {
        emitf(b, "static const tka_StrDesc mod_strings[%u] = {\n", (unsigned)m->nstrings);
        for (i = 0; i < m->nstrings; i++)
            emitf(b, "    { (const char *)str_%u, %uU },\n", (unsigned)i, (unsigned)m->strings[i].len);
        emitf(b, "};\n\n");
    }

    /* Emit per-prototype static metadata. */
    for (i = 0; i < m->nprotos; i++) {
        const tkt_TirProto *p = &m->protos[i];
        if (p->nupvals > 0) {
            emitf(b, "static const tka_UpvalDesc p%u_upvals[%u] = {\n", (unsigned)i, (unsigned)p->nupvals);
            for (j = 0; j < p->nupvals; j++)
                emitf(b, "    { %uU, %uU },\n", (unsigned)p->upvals[j].kind, (unsigned)p->upvals[j].idx);
            emitf(b, "};\n");
        }
        if (p->nchildren > 0) {
            emitf(b, "static const uint32_t p%u_children[%u] = {", (unsigned)i, (unsigned)p->nchildren);
            for (j = 0; j < p->nchildren; j++)
                emitf(b, " %uU,", (unsigned)p->children[j]);
            emitf(b, " };\n");
        }
        for (j = 0; j < p->nconsts; j++) {
            const tkt_TirConst *kc = &p->consts[j];
            if (kc->kind == TKT_TIR_KTEMPLATE && kc->u.tmpl.nfields > 0) {
                emitf(b, "static const tka_TmplFieldDesc p%u_k%u_tmpl[%u] = {\n",
                      (unsigned)i, (unsigned)j, (unsigned)kc->u.tmpl.nfields);
                for (k = 0; k < kc->u.tmpl.nfields; k++) {
                    emitf(b, "    { %uU, ", (unsigned)kc->u.tmpl.fields[k].key_str);
                    emit_simple_k_init(b, &kc->u.tmpl.fields[k].val);
                    emitf(b, " },\n");
                }
                emitf(b, "};\n");
            } else if (kc->kind == TKT_TIR_KJUMPS && kc->u.jumps.nentries > 0) {
                emitf(b, "static const tka_JumpEntryDesc p%u_k%u_jmp[%u] = {\n",
                      (unsigned)i, (unsigned)j, (unsigned)kc->u.jumps.nentries);
                for (k = 0; k < kc->u.jumps.nentries; k++) {
                    emitf(b, "    { ");
                    emit_simple_k_init(b, &kc->u.jumps.entries[k].key);
                    emitf(b, ", %d },\n", (int)kc->u.jumps.entries[k].target_bb);
                }
                emitf(b, "};\n");
            }
        }
        if (p->nconsts > 0) {
            emitf(b, "static const tka_KDesc p%u_consts[%u] = {\n", (unsigned)i, (unsigned)p->nconsts);
            for (j = 0; j < p->nconsts; j++) {
                const tkt_TirConst *kc = &p->consts[j];
                uint64_t dbits = 0;
                uint32_t vbits[3] = {0, 0, 0};
                if (kc->kind == TKT_TIR_KNUMBER)
                    memcpy(&dbits, &kc->u.num, 8);
                else if (kc->kind == TKT_TIR_KVECTOR) {
                    memcpy(&vbits[0], &kc->u.vec[0], 4);
                    memcpy(&vbits[1], &kc->u.vec[1], 4);
                    memcpy(&vbits[2], &kc->u.vec[2], 4);
                }
                emitf(b, "    { %uU, 0x%016" PRIx64 "ULL, ", (unsigned)kc->kind, dbits);
                emit_i64_lit(b, kc->kind == TKT_TIR_KINTEGER ? kc->u.i64 : 0);
                emitf(b, ", { 0x%08xU, 0x%08xU, 0x%08xU }, %uU, ",
                      (unsigned)vbits[0], (unsigned)vbits[1], (unsigned)vbits[2],
                      (unsigned)(kc->kind == TKT_TIR_KSTRING ? kc->u.str_idx : 0u));
                if (kc->kind == TKT_TIR_KTEMPLATE && kc->u.tmpl.nfields > 0)
                    emitf(b, "p%u_k%u_tmpl, %uU, ", (unsigned)i, (unsigned)j, (unsigned)kc->u.tmpl.nfields);
                else
                    emitf(b, "NULL, 0U, ");
                if (kc->kind == TKT_TIR_KIMPORT)
                    emitf(b, "{ %uU, %uU, %uU }, %uU, ",
                          (unsigned)kc->u.imp.names[0], (unsigned)kc->u.imp.names[1],
                          (unsigned)kc->u.imp.names[2], (unsigned)kc->u.imp.n);
                else
                    emitf(b, "{ 0U, 0U, 0U }, 0U, ");
                if (kc->kind == TKT_TIR_KJUMPS && kc->u.jumps.nentries > 0)
                    emitf(b, "p%u_k%u_jmp, %uU },\n", (unsigned)i, (unsigned)j, (unsigned)kc->u.jumps.nentries);
                else
                    emitf(b, "NULL, 0U },\n");
            }
            emitf(b, "};\n");
        }
        for (j = 0; j < p->ncall_labels; j++) {
            const tkt_TirCallLabel *cl = &p->call_labels[j];
            if (cl->nlabels > 0) {
                emitf(b, "static const uint32_t p%u_cl%u[%u] = {",
                      (unsigned)i, (unsigned)j, (unsigned)cl->nlabels);
                for (k = 0; k < cl->nlabels; k++)
                    emitf(b, " %uU,", (unsigned)cl->labels[k]);
                emitf(b, " };\n");
            }
        }
        if (p->ncall_labels > 0) {
            emitf(b, "static const tka_CallLabelDesc p%u_clabels[%u] = {\n", (unsigned)i, (unsigned)p->ncall_labels);
            for (j = 0; j < p->ncall_labels; j++) {
                if (p->call_labels[j].nlabels > 0)
                    emitf(b, "    { %uU, %uU, p%u_cl%u },\n",
                          (unsigned)p->call_labels[j].has_recv, (unsigned)p->call_labels[j].nlabels,
                          (unsigned)i, (unsigned)j);
                else
                    emitf(b, "    { %uU, 0U, NULL },\n", (unsigned)p->call_labels[j].has_recv);
            }
            emitf(b, "};\n");
        }
    }

    /* Emit prototype descriptor table. */
    emitf(b, "\nstatic const tka_ProtoDesc mod_protos[%u] = {\n", (unsigned)m->nprotos);
    for (i = 0; i < m->nprotos; i++) {
        const tkt_TirProto *p = &m->protos[i];
        emitf(b, "    { ");
        if (p->name_str > 0)
            emit_c_string_lit(b, m->strings[p->name_str - 1].data, m->strings[p->name_str - 1].len);
        else
            emitf(b, "NULL");
        emitf(b, ", p%u_entry, ", (unsigned)i);
        if (p->may_yield)
            emitf(b, "p%u_cont, ", (unsigned)i);
        else
            emitf(b, "NULL, ");
        emitf(b, "%uU, %uU, %uU, %uU, %uU, %uU, %d, ",
              (unsigned)p->maxregs, (unsigned)p->nparams, (unsigned)p->flags,
              (unsigned)p->nupvals, (unsigned)p->linedefined, (unsigned)p->ncaches,
              (int)p->ctor_tmpl_k);
        if (p->nupvals > 0) emitf(b, "p%u_upvals, ", (unsigned)i);
        else emitf(b, "NULL, ");
        if (p->nconsts > 0) emitf(b, "p%u_consts, %uU, ", (unsigned)i, (unsigned)p->nconsts);
        else emitf(b, "NULL, 0U, ");
        if (p->nchildren > 0) emitf(b, "p%u_children, %uU, ", (unsigned)i, (unsigned)p->nchildren);
        else emitf(b, "NULL, 0U, ");
        if (p->ncall_labels > 0) emitf(b, "p%u_clabels, %uU },\n", (unsigned)i, (unsigned)p->ncall_labels);
        else emitf(b, "NULL, 0U },\n");
    }
    emitf(b, "};\n\n");

    emitf(b, "static const tka_ModuleDesc mod_desc = {\n    ");
    if (m->chunkname)
        emit_c_string_lit(b, m->chunkname, strlen(m->chunkname));
    else
        emitf(b, "\"@aot\"");
    emitf(b, ",\n    %s, %uU,\n    mod_protos, %uU, %uU\n};\n\n",
          m->nstrings > 0 ? "mod_strings" : "NULL", (unsigned)m->nstrings,
          (unsigned)m->nprotos, (unsigned)m->main_proto);

    /* Emit function bodies. */
    for (i = 0; i < m->nprotos; i++)
        emit_proto_funcs(m, &m->protos[i], strip_lines, b);

    /* Public module loader symbol. */
    emitf(b, "const tka_ModuleDesc *%s_desc(void) {\n", mod_sym);
    for (i = 0; i < m->nstructs; i++) {
        if (m->structs[i].is_value)
            emitf(b, "    (void)s%u_packed_ops;\n", (unsigned)i);
    }
    emitf(b, "    return &mod_desc;\n}\n");
    emitf(b, "int %s_load(tk_State *L, int env_idx) { return tka_init_module_env(L, &mod_desc, env_idx); }\n",
          mod_sym);
    if (export_mod_alias != NULL) {
        if (export_mod_alias[0] != '\0') {
            emitf(b, "int tork_");
            emit_export_ident(b, export_mod_alias, strlen(export_mod_alias));
            emitf(b, "_load(tk_State *L, int env_idx) { return tka_init_module_env(L, &mod_desc, env_idx); }\n");
        }
        for (i = 0; i < m->nprotos; i++) {
            const tkt_TirProto *p = &m->protos[i];
            const tkt_TirString *nm;
            int first = 1;
            if (!proto_is_c_exportable(m, p))
                continue;
            nm = &m->strings[p->name_str - 1];
            if (p->nrets == 1)
                emit_export_type(b, m, p->ret_ty, p->ret_struct, 0);
            else
                emitf(b, "void");
            emitf(b, " tork_");
            emit_export_ident(b, nm->data, nm->len);
            emitf(b, "(");
            if (p->fast_needs_L) {
                emitf(b, "tk_State *L");
                first = 0;
            }
            for (k = 0; k < p->nparams; k++) {
                if (!first) emitf(b, ", ");
                emit_export_type(b, m, p->param_ty[k], p->param_struct[k], 1);
                emitf(b, " arg%u", (unsigned)k);
                first = 0;
            }
            if (first) emitf(b, "void");
            emitf(b, ")\n{\n    ");
            if (p->nrets == 1) emitf(b, "return ");
            emitf(b, "p%u_fast(", (unsigned)i);
            first = 1;
            if (p->fast_needs_L) {
                emitf(b, "L");
                first = 0;
            }
            for (k = 0; k < p->nparams; k++) {
                if (!first) emitf(b, ", ");
                emitf(b, "arg%u", (unsigned)k);
                first = 0;
            }
            emitf(b, ");\n}\n");
        }
    }

    return !b->failed;
}

/* ---- Emit standalone / package entry harness (tork_aot_main.c) ---- */

int aot_emit_main_c99(const AotPkgSpec *spec, Buf *b)
{
    uint32_t i, j;

    emitf(b, "/* Generated by tork build --aot. Do not edit. */\n");
    if (!spec->is_portable_c99) {
        emitf(b, "#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)\n");
        emitf(b, "#define _POSIX_C_SOURCE 200809L\n");
        emitf(b, "#endif\n");
    }
    emitf(b, "#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#include <time.h>\n");
    if (!spec->is_portable_c99) {
        emitf(b, "#if defined(_WIN32)\n#include <windows.h>\n#endif\n");
    }
    emitf(b, "\n#include \"tork.h\"\n#include \"tork_lib.h\"\n#include \"tork_aot.h\"\n");
    if (spec->nhybrid_mods > 0 || spec->is_portable_c99)
        emitf(b, "#include \"tork_host.h\"\n");
    if (!spec->is_portable_c99) {
        emitf(b, "#include \"tork_math.h\"\n#include \"tork_concurrency.h\"\n");
        emitf(b, "#include \"tork_foundation.h\"\n#include \"tork_logging.h\"\n");
        emitf(b, "#include \"tork_inspect.h\"\n#include \"tork_testing.h\"\n");
        emitf(b, "#ifndef TORK_AOT_NO_OS_BATTERIES\n");
        emitf(b, "#include \"tork_io.h\"\n#include \"tork_system.h\"\n");
        emitf(b, "#endif\n");
    }
    emitf(b, "\n");

    for (i = 0; i < spec->nmods; i++) {
        emitf(b, "extern const tka_ModuleDesc *%s_desc(void);\n", spec->mods[i].sym);
        emitf(b, "extern int %s_load(tk_State *L, int env_idx);\n", spec->mods[i].sym);
    }
    emitf(b, "\n");

    /* Monotonic clock and sleep for tk_taskstep. */
    emitf(b, "static double aot_now(tk_State *L)\n{\n    (void)L;\n");
    if (!spec->is_portable_c99) {
        emitf(b, "#if defined(_WIN32)\n");
        emitf(b, "    static LARGE_INTEGER freq;\n    LARGE_INTEGER t;\n");
        emitf(b, "    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);\n");
        emitf(b, "    QueryPerformanceCounter(&t);\n    return (double)t.QuadPart / (double)freq.QuadPart;\n");
        emitf(b, "#elif defined(CLOCK_MONOTONIC)\n");
        emitf(b, "    struct timespec ts;\n    clock_gettime(CLOCK_MONOTONIC, &ts);\n");
        emitf(b, "    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;\n");
        emitf(b, "#else\n    return (double)clock() / (double)CLOCKS_PER_SEC;\n#endif\n}\n\n");
    } else {
        emitf(b, "    return (double)clock() / (double)CLOCKS_PER_SEC;\n}\n\n");
    }

    emitf(b, "static void aot_sleep(double sec)\n{\n    if (sec <= 0.0) return;\n");
    if (!spec->is_portable_c99) {
        emitf(b, "#if defined(_WIN32)\n    Sleep((DWORD)(sec * 1000.0));\n");
        emitf(b, "#elif defined(CLOCK_MONOTONIC)\n");
        emitf(b, "    struct timespec ts;\n    ts.tv_sec = (time_t)sec;\n");
        emitf(b, "    ts.tv_nsec = (long)((sec - (double)ts.tv_sec) * 1e9);\n    nanosleep(&ts, NULL);\n");
        emitf(b, "#else\n    (void)sec;\n#endif\n}\n\n");
    } else {
        emitf(b, "    (void)sec;\n}\n\n");
    }

    if (spec->nhybrid_mods == 0 && (!spec->is_release || spec->allow_modding)) {
        emitf(b, "static int aot_loadstring(tk_State *L)\n{\n");
        emitf(b, "#ifndef TORK_NO_COMPILER\n");
        emitf(b, "    size_t len;\n    const char *src = tkL_checklstring(L, 1, &len);\n");
        emitf(b, "    const char *name = tkL_optstring(L, 2, \"=(load)\");\n");
        emitf(b, "    if (tk_loadstring(L, name, src, len, TK_GLOBALSINDEX) == TK_OK) return 1;\n");
        emitf(b, "    tk_pushnil(L); tk_insert(L, -2); return 2;\n");
        emitf(b, "#else\n    tk_pushnil(L); tk_pushstring(L, \"compiler disabled in AOT build\"); return 2;\n#endif\n}\n\n");
    }

    /* Emit hybrid product path via hosts/torkhost when hybrid modules exist. */
    if (spec->nhybrid_mods > 0) {
        for (i = 0; i < spec->nmods; i++) {
            emitf(b, "static int tkh_wrap_%u(tk_State *L) { if (%s_load(L, TK_GLOBALSINDEX) != TK_OK) tk_error(L); return 1; }\n",
                  (unsigned)i, spec->mods[i].sym);
        }
        for (i = 0; i < spec->nhybrid_mods; i++) {
            size_t bi;
            emitf(b, "static const unsigned char tkh_hyb_bc_%u[] = {", (unsigned)i);
            for (bi = 0; bi < spec->hybrid_mods[i].bc_len; bi++) {
                if ((bi % 16) == 0) emitf(b, "\n    ");
                emitf(b, "%u,", (unsigned)spec->hybrid_mods[i].bc[bi]);
            }
            emitf(b, "\n    0\n};\n");
        }
        if (spec->nmods > 0) {
            emitf(b, "static const tkh_AotModule tkh_aot_mods[] = {\n");
            for (i = 0; i < spec->nmods; i++) {
                emitf(b, "    { ");
                emit_c_string_lit(b, spec->mods[i].name, strlen(spec->mods[i].name));
                emitf(b, ", tkh_wrap_%u, %d },\n", (unsigned)i, spec->mods[i].uses_exports);
            }
            emitf(b, "};\n");
        }
        emitf(b, "static const tkh_HybridModule tkh_hyb_mods[] = {\n");
        for (i = 0; i < spec->nhybrid_mods; i++) {
            emitf(b, "    { ");
            emit_c_string_lit(b, spec->hybrid_mods[i].name, strlen(spec->hybrid_mods[i].name));
            emitf(b, ", ");
            emit_c_string_lit(b, spec->hybrid_mods[i].disk_path, strlen(spec->hybrid_mods[i].disk_path));
            emitf(b, ", tkh_hyb_bc_%u, %luUL },\n", (unsigned)i, (unsigned long)spec->hybrid_mods[i].bc_len);
        }
        emitf(b, "};\n");
        for (i = 0; i < spec->nlibs; i++) {
            emitf(b, "static const char *const tkh_lib_files_%u[] = {", (unsigned)i);
            for (j = 0; j < spec->libs[i].nfiles; j++) {
                emitf(b, "%s", j ? ", " : " ");
                emit_c_string_lit(b, spec->libs[i].files[j], strlen(spec->libs[i].files[j]));
            }
            emitf(b, " };\n");
        }
        if (spec->nlibs > 0) {
            emitf(b, "static const tkh_Library tkh_libs[] = {\n");
            for (i = 0; i < spec->nlibs; i++) {
                emitf(b, "    { ");
                emit_c_string_lit(b, spec->libs[i].name, strlen(spec->libs[i].name));
                emitf(b, ", tkh_lib_files_%u, %u },\n", (unsigned)i, (unsigned)spec->libs[i].nfiles);
            }
            emitf(b, "};\n");
        }
        if (spec->naliases > 0) {
            emitf(b, "static const tkh_Alias tkh_aliases[] = {\n");
            for (i = 0; i < spec->naliases; i++) {
                emitf(b, "    { ");
                emit_c_string_lit(b, spec->aliases[i].name, strlen(spec->aliases[i].name));
                emitf(b, ", ");
                emit_c_string_lit(b, spec->aliases[i].path, strlen(spec->aliases[i].path));
                emitf(b, " },\n");
            }
            emitf(b, "};\n");
        }

        emitf(b, "\nconst tkh_Product *tork_product_desc(void)\n{\n");
        emitf(b, "    static const tkh_Product prod = {\n");
        emitf(b, "        \"tork_product\",\n");
        if (spec->nmods > 0)
            emitf(b, "        tkh_aot_mods, %u,\n", (unsigned)spec->nmods);
        else
            emitf(b, "        NULL, 0,\n");
        emitf(b, "        tkh_hyb_mods, %u,\n", (unsigned)spec->nhybrid_mods);
        if (spec->nlibs > 0)
            emitf(b, "        tkh_libs, %u,\n", (unsigned)spec->nlibs);
        else
            emitf(b, "        NULL, 0,\n");
        if (spec->naliases > 0)
            emitf(b, "        tkh_aliases, %u,\n", (unsigned)spec->naliases);
        else
            emitf(b, "        NULL, 0,\n");
        emitf(b, "        '%c', ", (char)spec->entry_kind);
        emit_c_string_lit(b, spec->entry_name, strlen(spec->entry_name));
        emitf(b, ",\n        %d, %d, aot_now, aot_sleep\n    };\n    return &prod;\n}\n\n",
              spec->is_release ? 0 : 1, spec->allow_modding ? 1 : 0);

        emitf(b, "int main(int argc, char **argv)\n{\n");
        emitf(b, "    tk_State *L = tk_newstate(NULL, NULL, NULL);\n");
        emitf(b, "    int status;\n");
        emitf(b, "    if (!L) { fprintf(stderr, \"not enough memory\\n\"); return 1; }\n");
        emitf(b, "    tk_openlibs(L);\n");
        if (!spec->is_portable_c99) {
            emitf(b, "    tork_open_math(L);\n    tork_open_concurrency(L);\n    tork_open_foundation(L);\n");
            emitf(b, "    tork_open_logging(L);\n    tork_open_inspect(L);\n    tork_open_testing(L);\n");
            emitf(b, "#ifndef TORK_AOT_NO_OS_BATTERIES\n");
            emitf(b, "    tork_open_io(L);\n    tork_open_system(L);\n");
            emitf(b, "    tork_system_setarguments(L, argc, argv);\n");
            emitf(b, "#endif\n");
        }
        emitf(b, "    tkh_open_product(L, tork_product_desc());\n");
        emitf(b, "    status = tkh_run_entry(L, tork_product_desc(), argc, argv);\n");
        emitf(b, "    if (status != TK_OK) {\n");
        emitf(b, "        const char *msg = tk_tostring(L, -1);\n");
        emitf(b, "        fprintf(stderr, \"%%s\\n\", msg ? msg : \"error\");\n    }\n");
        emitf(b, "    tk_close(L);\n    return status == TK_OK ? 0 : 1;\n}\n");
        return !b->failed;
    }

    if (!spec->is_single_file) {
        emitf(b, "static int aot_cyclicget(tk_State *L)\n{\n");
        emitf(b, "    const char *k = tk_type(L, 2) == TK_TSTRING ? tk_tostring(L, 2) : \"unknown\";\n");
        emitf(b, "    tkL_error(L, \"Cannot access the exported field '%%s' because it has a cyclic dependency on its requiring module\", k);\n");
        emitf(b, "    return 0;\n}\n\n");
        emitf(b, "static int aot_cyclicset(tk_State *L)\n{\n");
        emitf(b, "    const char *k = tk_type(L, 2) == TK_TSTRING ? tk_tostring(L, 2) : \"unknown\";\n");
        emitf(b, "    tkL_error(L, \"Cannot set the exported field '%%s' because it has a cyclic dependency on its requiring module\", k);\n");
        emitf(b, "    return 0;\n}\n\n");
        emitf(b, "static int aot_fileloader(tk_State *L)\n{\n");
        emitf(b, "    const tka_ModuleDesc *desc = (const tka_ModuleDesc *)tk_tolightuserdata(L, tk_upvalueindex(1), NULL);\n");
        emitf(b, "    int exports = tk_toboolean(L, tk_upvalueindex(2));\n");
        emitf(b, "    const char *name = tk_tostring(L, 1);\n");
        emitf(b, "    int base;\n");
        emitf(b, "    tka_init_module(L, desc);\n");
        emitf(b, "    if (exports) {\n");
        emitf(b, "        tk_createtable(L, 0, 0); tk_createtable(L, 0, 2);\n");
        emitf(b, "        tk_pushcfunction(L, aot_cyclicget, \"CyclicDependencyIndexError\"); tk_setfield(L, -2, \"__index\");\n");
        emitf(b, "        tk_pushcfunction(L, aot_cyclicset, \"CyclicDependencyNewIndexError\"); tk_setfield(L, -2, \"__newindex\");\n");
        emitf(b, "        tk_setmetatable(L, -2);\n");
        emitf(b, "        tkL_findtable(L, TK_REGISTRYINDEX, \"_MODULES\", 4);\n");
        emitf(b, "        tk_pushvalue(L, -2); tk_setfield(L, -2, name); tk_pop(L, 1);\n");
        emitf(b, "        tk_insert(L, -2);\n    }\n");
        emitf(b, "    base = tk_gettop(L) - 1;\n    tk_call(L, 0, TK_MULTRET);\n");
        emitf(b, "    if (tk_gettop(L) - base != 1) tkL_error(L, \"module must return a single value\");\n");
        emitf(b, "    if (exports && tk_type(L, -1) == TK_TTABLE) {\n");
        emitf(b, "        int ph = tk_gettop(L) - 1, res = tk_gettop(L);\n");
        emitf(b, "        tk_pushnil(L); tk_setmetatable(L, ph); tk_pushnil(L);\n");
        emitf(b, "        while (tk_next(L, res)) { tk_pushvalue(L, -2); tk_insert(L, -2); tk_rawset(L, ph); }\n");
        emitf(b, "        if (!tk_getmetatable(L, res)) tk_pushnil(L);\n");
        emitf(b, "        tk_setmetatable(L, ph); tk_freeze(L, ph); tkL_sealtypes(L, ph); tk_settop(L, ph);\n    }\n");
        emitf(b, "    return 1;\n}\n\n");
        if (spec->nlibs > 0) {
            emitf(b, "static int aot_libloader(tk_State *L)\n{\n");
            emitf(b, "    int i, n, files = tk_upvalueindex(1), res, from;\n");
            emitf(b, "    n = (int)tk_objlen(L, files);\n");
            emitf(b, "    tk_createtable(L, 0, 0); res = tk_gettop(L);\n");
            emitf(b, "    tk_createtable(L, 0, 0); from = tk_gettop(L);\n");
            emitf(b, "    for (i = 1; i <= n; i++) {\n");
            emitf(b, "        const char *file;\n        tk_rawgeti(L, files, i); file = tk_tostring(L, -1);\n");
            emitf(b, "        if (!tkL_findmodule(L, file)) tkL_error(L, \"no module for %%s\", file);\n");
            emitf(b, "        if (tk_type(L, -1) != TK_TTABLE) tkL_error(L, \"library file must return a table\");\n");
            emitf(b, "        tk_pushnil(L);\n        while (tk_next(L, -2)) {\n");
            emitf(b, "            tk_pushvalue(L, -2);\n");
            emitf(b, "            if (tk_rawget(L, from) != TK_TNIL) tkL_error(L, \"duplicate public symbol in library\");\n");
            emitf(b, "            tk_pop(L, 1); tk_pushvalue(L, -2); tk_pushvalue(L, -5); tk_rawset(L, from);\n");
            emitf(b, "            tk_pushvalue(L, -2); tk_insert(L, -2); tk_rawset(L, res);\n        }\n");
            emitf(b, "        tk_pop(L, 2);\n    }\n");
            emitf(b, "    tk_freeze(L, res); tkL_sealtypes(L, res); tk_settop(L, res); return 1;\n}\n\n");
        }
    }

    emitf(b, "int main(int argc, char **argv)\n{\n");
    emitf(b, "    tk_State *L = tk_newstate(NULL, NULL, NULL);\n");
    emitf(b, "    int status, i;\n    double t0;\n");
    emitf(b, "    if (!L) { fprintf(stderr, \"not enough memory\\n\"); return 1; }\n");
    emitf(b, "    tk_openlibs(L);\n");
    emitf(b, "    tk_callbacks(L)->clock = aot_now;\n");
    if (spec->nhybrid_mods == 0 && (!spec->is_release || spec->allow_modding)) {
        emitf(b, "    tk_pushcfunction(L, aot_loadstring, \"loadString\");\n");
        emitf(b, "    tk_setglobal(L, \"loadString\");\n");
    }
    emitf(b, "    tka_openrequire(L);\n");
    if (!spec->is_portable_c99) {
        emitf(b, "    tork_open_math(L);\n    tork_open_concurrency(L);\n    tork_open_foundation(L);\n");
        emitf(b, "    tork_open_logging(L);\n    tork_open_inspect(L);\n    tork_open_testing(L);\n");
        emitf(b, "#ifndef TORK_AOT_NO_OS_BATTERIES\n");
        emitf(b, "    tork_open_io(L);\n    tork_open_system(L);\n");
        emitf(b, "    tork_system_setarguments(L, argc, argv);\n");
        emitf(b, "#endif\n");
    }

    if (spec->is_single_file) {
        emitf(b, "    %s_load(L, TK_GLOBALSINDEX);\n", spec->mods[0].sym);
        emitf(b, "    for (i = 1; i < argc; i++) tk_pushstring(L, argv[i]);\n");
        emitf(b, "    t0 = aot_now(L);\n");
        emitf(b, "    status = tk_pcall(L, argc - 1, 0, TK_NOHANDLER);\n");
    } else {
        emitf(b, "    tkL_findtable(L, TK_REGISTRYINDEX, \"_LOADERS\", %u);\n",
              (unsigned)(spec->nmods + spec->nlibs + 4));
        for (i = 0; i < spec->nmods; i++) {
            emitf(b, "    tk_pushlightuserdata(L, (void *)(uintptr_t)%s_desc(), 0);\n", spec->mods[i].sym);
            emitf(b, "    tk_pushboolean(L, %d);\n", spec->mods[i].uses_exports);
            emitf(b, "    tk_pushcclosure(L, aot_fileloader, \"aot_fileloader\", 2);\n");
            emitf(b, "    tk_setfield(L, -2, ");
            emit_c_string_lit(b, spec->mods[i].name, strlen(spec->mods[i].name));
            emitf(b, ");\n");
        }
        for (i = 0; i < spec->nlibs; i++) {
            emitf(b, "    tk_createtable(L, %u, 0);\n", (unsigned)spec->libs[i].nfiles);
            for (j = 0; j < spec->libs[i].nfiles; j++) {
                emitf(b, "    tk_pushstring(L, ");
                emit_c_string_lit(b, spec->libs[i].files[j], strlen(spec->libs[i].files[j]));
                emitf(b, "); tk_rawseti(L, -2, %u);\n", (unsigned)(j + 1));
            }
            emitf(b, "    tk_pushcclosure(L, aot_libloader, \"aot_libloader\", 1);\n");
            emitf(b, "    tk_setfield(L, -2, ");
            emit_c_string_lit(b, spec->libs[i].name, strlen(spec->libs[i].name));
            emitf(b, ");\n");
        }
        emitf(b, "    tk_pop(L, 1);\n");
        if (spec->naliases > 0) {
            emitf(b, "    tkL_findtable(L, TK_REGISTRYINDEX, \"_ALIASES\", %u);\n", (unsigned)spec->naliases);
            for (i = 0; i < spec->naliases; i++) {
                emitf(b, "    tk_pushstring(L, ");
                emit_c_string_lit(b, spec->aliases[i].path, strlen(spec->aliases[i].path));
                emitf(b, "); tk_setfield(L, -2, ");
                emit_c_string_lit(b, spec->aliases[i].name, strlen(spec->aliases[i].name));
                emitf(b, ");\n");
            }
            emitf(b, "    tk_pop(L, 1);\n");
        }
        emitf(b, "    t0 = aot_now(L);\n");
        if (spec->entry_kind == 'l') {
            emitf(b, "    tk_getglobal(L, \"require\"); tk_pushstring(L, ");
            emit_c_string_lit(b, spec->entry_name, strlen(spec->entry_name));
            emitf(b, ");\n    status = tk_pcall(L, 1, 0, TK_NOHANDLER);\n    (void)i;\n");
        } else {
            uint32_t entry_idx = 0;
            for (i = 0; i < spec->nmods; i++) {
                if (strcmp(spec->mods[i].name, spec->entry_name) == 0) {
                    entry_idx = i;
                    break;
                }
            }
            emitf(b, "    %s_load(L, TK_GLOBALSINDEX);\n", spec->mods[entry_idx].sym);
            emitf(b, "    for (i = 1; i < argc; i++) tk_pushstring(L, argv[i]);\n");
            emitf(b, "    status = tk_pcall(L, argc - 1, 0, TK_NOHANDLER);\n");
        }
    }

    emitf(b, "    if (status != TK_OK) {\n");
    emitf(b, "        const char *msg = tk_tostring(L, -1);\n");
    emitf(b, "        fprintf(stderr, \"%%s\\n\", msg ? msg : \"(error object is not a string)\");\n");
    emitf(b, "        tk_close(L);\n        return 1;\n    }\n");
    emitf(b, "    while (tk_taskstep(L, aot_now(L) - t0, 0.0) > 0) {\n");
    emitf(b, "        double w = tk_tasknext(L);\n");
    emitf(b, "        if (w < 0) break;\n        if (w > 0) aot_sleep(w);\n    }\n");
    emitf(b, "    tk_close(L);\n    return 0;\n}\n");

    return !b->failed;
}
