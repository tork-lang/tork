/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Natural loop analysis, loop-invariant packed-array pointer hoisting,
** integer induction variable selection, and preheader bounds-check elimination (BCE).
*/
#include <stdlib.h>
#include <string.h>

#include "aot.h"

static int is_int_const_val(const tkt_TirConst *kc, int64_t *out)
{
    if (kc->kind == TKT_TIR_KNUMBER) {
        double d = kc->u.num;
        int64_t iv = (int64_t)d;
        if ((double)iv == d && d >= -4503599627370496.0 && d <= 4503599627370496.0) {
            if (out) *out = iv;
            return 1;
        }
    } else if (kc->kind == TKT_TIR_KINTEGER) {
        if (out) *out = kc->u.i64;
        return 1;
    }
    return 0;
}

int aot_inst_writes_reg(const tkt_TirInst *in, uint8_t r)
{
    switch (in->op) {
    case TKT_TIROP_MOV: case TKT_TIROP_KBOOL: case TKT_TIROP_KNUM: case TKT_TIROP_KCONST:
    case TKT_TIROP_UGET: case TKT_TIROP_GGET: case TKT_TIROP_GPATH:
    case TKT_TIROP_TNEW: case TKT_TIROP_TCLONE: case TKT_TIROP_TCLONER: case TKT_TIROP_TOBJ:
    case TKT_TIROP_TGET: case TKT_TIROP_TGETN: case TKT_TIROP_TGETF:
    case TKT_TIROP_ADD: case TKT_TIROP_SUB: case TKT_TIROP_MUL: case TKT_TIROP_DIV:
    case TKT_TIROP_MOD: case TKT_TIROP_POW: case TKT_TIROP_IDIV:
    case TKT_TIROP_ADDK: case TKT_TIROP_SUBK: case TKT_TIROP_MULK: case TKT_TIROP_DIVK:
    case TKT_TIROP_MODK: case TKT_TIROP_POWK: case TKT_TIROP_IDIVK:
    case TKT_TIROP_RSUBK: case TKT_TIROP_RDIVK: case TKT_TIROP_NEG: case TKT_TIROP_NOT:
    case TKT_TIROP_LEN: case TKT_TIROP_CAT: case TKT_TIROP_ICAT:
    case TKT_TIROP_ISTYPE: case TKT_TIROP_ISA: case TKT_TIROP_UNWRAP:
    case TKT_TIROP_CLOSURE: case TKT_TIROP_VARPACK:
        return in->a == r;
    case TKT_TIROP_KNIL:
        return r >= in->a && r <= (uint32_t)in->a + (uint32_t)in->b;
    case TKT_TIROP_SELF:
        return r == in->a || r == (uint32_t)in->a + 1u;
    case TKT_TIROP_CALL:
    case TKT_TIROP_BUILTIN:
        if (in->c == 0) return r >= in->a;
        return r >= in->a && r < (uint32_t)in->a + (uint32_t)in->c - 1u;
    case TKT_TIROP_VARARG:
        if (in->b == 0) return r >= in->a;
        return r >= in->a && r < (uint32_t)in->a + (uint32_t)in->b - 1u;
    case TKT_TIROP_AFORPREP:
    case TKT_TIROP_GFORPREP:
        return r >= in->a && r < (uint32_t)in->a + 5u;
    case TKT_TIROP_AFORLOOP:
    case TKT_TIROP_GFORLOOP:
        return r >= (uint32_t)in->a + 3u && r < (uint32_t)in->a + 5u;
    case TKT_TIROP_RFORLOOP:
    case TKT_TIROP_RFORLOOPX:
    case TKT_TIROP_NFORLOOP:
        return in->a == r;
    default:
        return 0;
    }
}

/* Check if start register `idx_reg` is initialized to an exact integer value in `pre_bb`. */
static int preheader_start_is_int(const tkt_TirProto *p, uint32_t pre_bb, uint8_t idx_reg,
                                  const uint8_t *int_regs, int *out_nonneg)
{
    const tkt_TirBlock *blk = &p->blocks[pre_bb];
    uint32_t ii;
    int ok = 0, nonneg = 0;

    for (ii = 0; ii < blk->ninsts; ii++) {
        const tkt_TirInst *in = &p->insts[blk->first_inst + ii];
        if (in->op == TKT_TIROP_RFORPREP && in->a == idx_reg)
            break;
        if (!aot_inst_writes_reg(in, idx_reg))
            continue;
        ok = 0;
        nonneg = 0;
        if (in->op == TKT_TIROP_KNUM) {
            ok = 1;
            nonneg = (in->imm >= 0);
        } else if (in->op == TKT_TIROP_KCONST) {
            int64_t iv = 0;
            if (is_int_const_val(&p->consts[in->imm], &iv)) {
                ok = 1;
                nonneg = (iv >= 0);
            }
        } else if (in->op == TKT_TIROP_ADDK && int_regs[in->b]) {
            int64_t cv = 0;
            if (is_int_const_val(&p->consts[in->c], &cv)) {
                ok = 1;
                nonneg = (cv >= 0 && int_regs[in->b] == 2);
            }
        } else if (in->op == TKT_TIROP_MOV && int_regs[in->b]) {
            ok = 1;
            nonneg = (int_regs[in->b] == 2);
        }
    }
    if (out_nonneg) *out_nonneg = nonneg;
    return ok;
}

static int is_fast_uv_idx(const tkt_TirProto *p, uint8_t u)
{
    uint8_t fi;
    if (!p->has_fast_abi)
        return 0;
    for (fi = 0; fi < p->nfast_uvs; fi++) {
        if (p->fast_uv_idx[fi] == u)
            return 1;
    }
    return 0;
}

static int loop_contains_arr_resize(const tkt_TirModule *m, const tkt_TirProto *p,
                                    const uint8_t *in_loop, uint8_t arr_r, int16_t arr_sid)
{
    uint32_t bi, ii;
    int seen_fast_uv = -1;
    for (bi = 0; bi < p->nblocks; bi++) {
        const tkt_TirBlock *blk = &p->blocks[bi];
        if (!in_loop[bi])
            continue;
        for (ii = 0; ii < blk->ninsts; ii++) {
            const tkt_TirInst *in = &p->insts[blk->first_inst + ii];
            if (aot_inst_writes_reg(in, arr_r)) {
                /* Allow loop-invariant UGET of a single immutable fast packed-array upvalue. */
                if (in->op == TKT_TIROP_UGET && is_fast_uv_idx(p, in->b)) {
                    if (seen_fast_uv < 0)
                        seen_fast_uv = (int)in->b;
                    else if (seen_fast_uv != (int)in->b)
                        return 1;
                    continue;
                }
                /* In fast-ABI, pa_rN is a separate C local from scalar/struct locals (d_rN, pS_rN). */
                if (p->has_fast_abi && in->a == arr_r &&
                    (in->ty == TKT_TIR_DOUBLE || in->ty == TKT_TIR_INT ||
                     in->ty == TKT_TIR_BOOL || in->ty == TKT_TIR_VECTOR ||
                     in->ty == TKT_TIR_STRUCT))
                    continue;
                return 1;
            }
            if (aot_inst_resizes_array(p, blk->first_inst + ii, arr_r, arr_sid))
                return 1;
            if (in->op == TKT_TIROP_CALL) {
                if (in->packed_op == TKT_PACKED_APPEND || in->packed_op == TKT_PACKED_CLEAR ||
                    in->packed_op == TKT_PACKED_POPLAST) {
                    continue; /* another array */
                } else if (in->packed_op == TKT_PACKED_COUNT || in->packed_op == TKT_PACKED_NOOP) {
                    continue;
                } else if (in->math_op != TKT_MATH_NONE) {
                    continue;
                } else if (in->direct_proto >= 0 && (uint32_t)in->direct_proto < m->nprotos) {
                    const tkt_TirProto *tp = &m->protos[in->direct_proto];
                    uint32_t k;
                    int clears = 0;
                    for (k = 0; k < tp->ninsts && !clears; k++)
                        clears = tp->insts[k].op == TKT_TIROP_CALL && tp->insts[k].packed_op == TKT_PACKED_CLEAR;
                    if ((tp->is_inline_leaf && !clears) || tp->is_pure)
                        continue;
                    return 1;
                } else if (in->extern_id >= 0 && (uint32_t)in->extern_id < m->nexterns) {
                    if (m->externs[in->extern_id].is_pure)
                        continue;
                    return 1;
                } else {
                    return 1;
                }
            }
        }
    }
    return 0;
}

static int reg_is_loop_invariant(const tkt_TirProto *p, const uint8_t *in_loop, uint8_t r)
{
    uint32_t bi, ii;
    for (bi = 0; bi < p->nblocks; bi++) {
        const tkt_TirBlock *blk = &p->blocks[bi];
        if (!in_loop[bi])
            continue;
        for (ii = 0; ii < blk->ninsts; ii++) {
            if (aot_inst_writes_reg(&p->insts[blk->first_inst + ii], r))
                return 0;
        }
    }
    return 1;
}

/* Detect affine row+idx+1 pattern in the same basic block immediately preceding inst `idx`:
     ADD  tmp, row_reg, idx_reg
     ADDK dst, tmp, 1.0
   Returns 1 and fills *out_row if matched and row_reg is loop-invariant. */
static int match_affine_row_idx_plus1(const tkt_TirProto *p, const uint8_t *in_loop,
                                      uint32_t bb_first, uint32_t inst_idx,
                                      uint8_t key_reg, uint8_t idx_reg, uint8_t *out_row)
{
    uint32_t k;
    int64_t cv = 0;
    const tkt_TirInst *addk = NULL, *add = NULL;
    uint8_t tmp_reg = 0, row_reg;

    /* Walk backward in the current block to find the def of key_reg. */
    for (k = inst_idx; k > bb_first; k--) {
        const tkt_TirInst *prev = &p->insts[k - 1];
        if (aot_inst_writes_reg(prev, key_reg)) {
            if (prev->op == TKT_TIROP_ADDK && is_int_const_val(&p->consts[prev->c], &cv) && cv == 1) {
                addk = prev;
                tmp_reg = prev->b;
                k--;
                break;
            }
            return 0;
        }
    }
    if (!addk)
        return 0;
    for (; k > bb_first; k--) {
        const tkt_TirInst *prev = &p->insts[k - 1];
        if (aot_inst_writes_reg(prev, tmp_reg)) {
            if (prev->op == TKT_TIROP_ADD) {
                add = prev;
                break;
            }
            return 0;
        }
    }
    if (!add)
        return 0;
    if (add->b == idx_reg && add->c != idx_reg)
        row_reg = add->c;
    else if (add->c == idx_reg && add->b != idx_reg)
        row_reg = add->b;
    else
        return 0;
    if (!reg_is_loop_invariant(p, in_loop, row_reg))
        return 0;
    if (!(p->reg_is_unboxed[row_reg] && p->reg_ty[row_reg] == TKT_TIR_DOUBLE) &&
        !(p->has_fast_abi && (p->reg_scalar_mask[row_reg] & 1u)))
        return 0;
    *out_row = row_reg;
    return 1;
}

/* Whether an instruction from first up to gidx does something that is seen
   after an error at gidx. */
static int effect_before(const tkt_TirProto *p, uint32_t first, uint32_t gidx)
{
    for (; first < gidx; first++) {
        const tkt_TirInst *in = &p->insts[first];
        switch (in->op) {
        case TKT_TIROP_TSET: case TKT_TIROP_TSETN: case TKT_TIROP_TSETF: case TKT_TIROP_TFILL:
        case TKT_TIROP_USET: case TKT_TIROP_GSET:
            return 1;
        case TKT_TIROP_CALL:
            if (in->math_op == TKT_MATH_NONE)
                return 1;
            break;
        default:
            break;
        }
    }
    return 0;
}

/* Checks an array in front of the loop; 0 when there is no room for it, or
   when the first access it stands for comes after an effect. Later accesses
   at the same index are covered by that first one. */
static int add_loop_bce(tkt_TirLoop *lp, uint8_t arr_r, int16_t arr_sid, uint8_t kind, uint8_t row_reg,
                        uint32_t line, int effect)
{
    uint8_t i;
    for (i = 0; i < lp->nbce; i++) {
        if (lp->bce[i].arr_reg == arr_r && lp->bce[i].kind == kind && lp->bce[i].row_reg == row_reg)
            return 1;
    }
    if (effect || lp->nbce == 8)
        return 0;
    lp->bce[lp->nbce].arr_reg = arr_r;
    lp->bce[lp->nbce].arr_sid = arr_sid;
    lp->bce[lp->nbce].kind = kind;
    lp->bce[lp->nbce].row_reg = row_reg;
    lp->bce[lp->nbce].line = line;
    lp->nbce++;
    return 1;
}

/* Check if limit register `lim_reg` is guaranteed Double in `pre_bb`. */
static int preheader_limit_is_double(const tkt_TirProto *p, uint32_t pre_bb, uint8_t lim_reg)
{
    const tkt_TirBlock *blk = &p->blocks[pre_bb];
    uint32_t ii;
    int ok = (p->reg_ty[lim_reg] == TKT_TIR_DOUBLE) ||
             (p->has_fast_abi && (p->reg_scalar_mask[lim_reg] & 1u));

    for (ii = 0; ii < blk->ninsts; ii++) {
        const tkt_TirInst *in = &p->insts[blk->first_inst + ii];
        if (in->op == TKT_TIROP_RFORPREP && (uint8_t)(in->a + 1u) == lim_reg)
            break;
        if (!aot_inst_writes_reg(in, lim_reg))
            continue;
        ok = 0;
        if (in->op == TKT_TIROP_KNUM || in->op == TKT_TIROP_LEN) {
            ok = 1;
        } else if (in->op == TKT_TIROP_KCONST && p->consts[in->imm].kind == TKT_TIR_KNUMBER) {
            ok = 1;
        } else if (in->ty == TKT_TIR_DOUBLE) {
            ok = 1;
        }
    }
    return ok;
}

/* Check if a single-block integer-induction RFOR loop can be lowered to a
   preheader-guarded exact-53-bit int64_t accumulator loop (e.g. `loops.tork`). */
static void analyze_int_accumulators(const tkt_TirProto *p, tkt_TirLoop *lp)
{
    const tkt_TirBlock *blk;
    uint8_t kind[256];       /* 0=uninit, 1=bounded_int, 2=acc_linear, 3=ind_var */
    int64_t lo[256], hi[256];
    uint8_t acc_of[256];
    uint8_t acc_regs[2];
    uint8_t nacc = 0;
    uint32_t ii;

    if (!lp->is_int_ind || lp->boxed_idx || lp->header_bb != lp->latch_bb)
        return;
    blk = &p->blocks[lp->header_bb];
    if (blk->ninsts < 2u || blk->ninsts > 32u)
        return;

    memset(kind, 0, sizeof kind);
    memset(lo, 0, sizeof lo);
    memset(hi, 0, sizeof hi);
    memset(acc_of, 0, sizeof acc_of);
    kind[lp->idx_reg] = 3;

    for (ii = 0; ii + 1u < blk->ninsts; ii++) {
        const tkt_TirInst *in = &p->insts[blk->first_inst + ii];
        int64_t cv = 0;
        if (in->ty != TKT_TIR_DOUBLE || !p->reg_is_unboxed[in->a] || in->a == lp->idx_reg)
            return;
        switch (in->op) {
        case TKT_TIROP_MODK:
            if (!(in->flags & TKT_TIR_F_INT_NARROW) || in->b != lp->idx_reg)
                return;
            if (!is_int_const_val(&p->consts[in->c], &cv) || cv <= 0 || cv > 1000000LL)
                return;
            kind[in->a] = 1;
            lo[in->a] = 0;
            hi[in->a] = cv - 1LL;
            break;
        case TKT_TIROP_KNUM:
            kind[in->a] = 1;
            lo[in->a] = hi[in->a] = (int64_t)in->imm;
            break;
        case TKT_TIROP_KCONST:
            if (!is_int_const_val(&p->consts[in->imm], &cv) || cv < -1000000LL || cv > 1000000LL)
                return;
            kind[in->a] = 1;
            lo[in->a] = hi[in->a] = cv;
            break;
        case TKT_TIROP_MOV:
            if (kind[in->b] == 0 || kind[in->b] == 3)
                return;
            kind[in->a] = kind[in->b];
            lo[in->a] = lo[in->b];
            hi[in->a] = hi[in->b];
            acc_of[in->a] = acc_of[in->b];
            break;
        case TKT_TIROP_NEG:
            if (kind[in->b] != 1)
                return;
            kind[in->a] = 1;
            lo[in->a] = -hi[in->b];
            hi[in->a] = -lo[in->b];
            break;
        case TKT_TIROP_MULK:
            if (kind[in->b] != 1 || !is_int_const_val(&p->consts[in->c], &cv))
                return;
            if (cv < -1000LL || cv > 1000LL)
                return;
            {
                int64_t p1 = lo[in->b] * cv, p2 = hi[in->b] * cv;
                int64_t nl = p1 < p2 ? p1 : p2, nh = p1 > p2 ? p1 : p2;
                if (nl < -1000000LL || nh > 1000000LL)
                    return;
                kind[in->a] = 1;
                lo[in->a] = nl;
                hi[in->a] = nh;
            }
            break;
        case TKT_TIROP_ADDK:
        case TKT_TIROP_SUBK: {
            int64_t d;
            if (!is_int_const_val(&p->consts[in->c], &cv) || cv < -1000000LL || cv > 1000000LL)
                return;
            d = (in->op == TKT_TIROP_ADDK) ? cv : -cv;
            if (kind[in->b] == 0) {
                if (!p->reg_is_unboxed[in->b] || p->reg_ty[in->b] != TKT_TIR_DOUBLE || nacc >= 2)
                    return;
                acc_regs[nacc++] = in->b;
                kind[in->b] = 2;
                acc_of[in->b] = in->b;
                lo[in->b] = hi[in->b] = 0;
            }
            if (kind[in->b] == 1 || kind[in->b] == 2) {
                int64_t nl = lo[in->b] + d, nh = hi[in->b] + d;
                if (nl < -1000000LL || nh > 1000000LL)
                    return;
                kind[in->a] = kind[in->b];
                acc_of[in->a] = acc_of[in->b];
                lo[in->a] = nl;
                hi[in->a] = nh;
            } else {
                return;
            }
            break;
        }
        case TKT_TIROP_RSUBK:
            if (kind[in->b] != 1 || !is_int_const_val(&p->consts[in->c], &cv) ||
                cv < -1000000LL || cv > 1000000LL)
                return;
            {
                int64_t nl = cv - hi[in->b], nh = cv - lo[in->b];
                if (nl < -1000000LL || nh > 1000000LL)
                    return;
                kind[in->a] = 1;
                lo[in->a] = nl;
                hi[in->a] = nh;
            }
            break;
        case TKT_TIROP_ADD:
        case TKT_TIROP_SUB: {
            if (kind[in->b] == 0) {
                if (!p->reg_is_unboxed[in->b] || p->reg_ty[in->b] != TKT_TIR_DOUBLE || nacc >= 2)
                    return;
                acc_regs[nacc++] = in->b;
                kind[in->b] = 2;
                acc_of[in->b] = in->b;
                lo[in->b] = hi[in->b] = 0;
            }
            if (kind[in->c] == 0 && in->op == TKT_TIROP_ADD) {
                if (!p->reg_is_unboxed[in->c] || p->reg_ty[in->c] != TKT_TIR_DOUBLE || nacc >= 2)
                    return;
                acc_regs[nacc++] = in->c;
                kind[in->c] = 2;
                acc_of[in->c] = in->c;
                lo[in->c] = hi[in->c] = 0;
            }
            if (kind[in->b] == 1 && kind[in->c] == 1) {
                int64_t nl = (in->op == TKT_TIROP_ADD) ? (lo[in->b] + lo[in->c]) : (lo[in->b] - hi[in->c]);
                int64_t nh = (in->op == TKT_TIROP_ADD) ? (hi[in->b] + hi[in->c]) : (hi[in->b] - lo[in->c]);
                if (nl < -1000000LL || nh > 1000000LL)
                    return;
                kind[in->a] = 1;
                lo[in->a] = nl;
                hi[in->a] = nh;
            } else if (kind[in->b] == 2 && kind[in->c] == 1) {
                int64_t nl = (in->op == TKT_TIROP_ADD) ? (lo[in->b] + lo[in->c]) : (lo[in->b] - hi[in->c]);
                int64_t nh = (in->op == TKT_TIROP_ADD) ? (hi[in->b] + hi[in->c]) : (hi[in->b] - lo[in->c]);
                if (nl < -1000000LL || nh > 1000000LL)
                    return;
                kind[in->a] = 2;
                acc_of[in->a] = acc_of[in->b];
                lo[in->a] = nl;
                hi[in->a] = nh;
            } else if (in->op == TKT_TIROP_ADD && kind[in->b] == 1 && kind[in->c] == 2) {
                int64_t nl = lo[in->c] + lo[in->b], nh = hi[in->c] + hi[in->b];
                if (nl < -1000000LL || nh > 1000000LL)
                    return;
                kind[in->a] = 2;
                acc_of[in->a] = acc_of[in->c];
                lo[in->a] = nl;
                hi[in->a] = nh;
            } else {
                return;
            }
            break;
        }
        default:
            return;
        }
    }

    if (nacc == 0)
        return;
    for (ii = 0; ii < nacc; ii++) {
        uint8_t r = acc_regs[ii];
        int64_t a1 = lo[r] < 0 ? -lo[r] : lo[r];
        int64_t a2 = hi[r] < 0 ? -hi[r] : hi[r];
        uint64_t md = (uint64_t)(a1 > a2 ? a1 : a2);
        if (kind[r] != 2 || acc_of[r] != r || md == 0 || md > 1000000ULL)
            return;
        lp->acc_regs[ii] = r;
        lp->acc_max_delta[ii] = md;
    }
    lp->nacc = nacc;
    lp->int_acc_ok = 1;
}

/* Check if a boxed-idx loop needs `base[idx_reg]` kept in sync inside the loop body. */
static int loop_needs_boxed_idx_sync(const tkt_TirProto *p, const uint8_t *in_loop, const tkt_TirLoop *lp)
{
    uint32_t bi, ii;
    uint8_t r = lp->idx_reg;
    for (bi = 0; bi < p->nblocks; bi++) {
        const tkt_TirBlock *blk = &p->blocks[bi];
        if (!in_loop[bi])
            continue;
        for (ii = 0; ii < blk->ninsts; ii++) {
            uint32_t gidx = blk->first_inst + ii;
            const tkt_TirInst *in = &p->insts[gidx];
            if (bi == lp->latch_bb && ii + 1u == blk->ninsts)
                continue;
            if (in->op == TKT_TIROP_MODK && (in->flags & TKT_TIR_F_INT_NARROW) && in->b == r)
                continue;
            if ((in->op == TKT_TIROP_TGET || in->op == TKT_TIROP_TSET) &&
                tkt_packed_is_valid(in->struct_id) && p->reg_pa_struct[in->b] == in->struct_id) {
                /* BCE or packed scalar TSET value can read `_il_r` directly. */
                if (in->op == TKT_TIROP_TGET && p->inst_bce[gidx].kind != 0 && in->c == r)
                    continue;
                if (in->op == TKT_TIROP_TSET && (in->flags & TKT_TIR_F_APPEND_SET) && in->a == r && in->c != r)
                    continue;
                if (in->op == TKT_TIROP_TSET && p->inst_bce[gidx].kind != 0 && in->c == r && in->a != r)
                    continue;
            }
            /* Any other instruction touching r reads base[r] (or might need it synced). */
            switch (in->op) {
            case TKT_TIROP_MOV: case TKT_TIROP_NEG: case TKT_TIROP_NOT: case TKT_TIROP_LEN:
            case TKT_TIROP_TGETN: case TKT_TIROP_TSETN: case TKT_TIROP_TGETF:
            case TKT_TIROP_ADDK: case TKT_TIROP_SUBK: case TKT_TIROP_MULK: case TKT_TIROP_DIVK:
            case TKT_TIROP_MODK: case TKT_TIROP_POWK: case TKT_TIROP_IDIVK:
            case TKT_TIROP_RSUBK: case TKT_TIROP_RDIVK: case TKT_TIROP_SELF:
                if (in->b == r) return 1;
                if ((in->op == TKT_TIROP_TSETN || in->op == TKT_TIROP_TSETF) && in->a == r) return 1;
                break;
            case TKT_TIROP_TSETF:
                if (in->a == r || in->b == r) return 1;
                break;
            case TKT_TIROP_TGET:
            case TKT_TIROP_ADD: case TKT_TIROP_SUB: case TKT_TIROP_MUL: case TKT_TIROP_DIV:
            case TKT_TIROP_MOD: case TKT_TIROP_POW: case TKT_TIROP_IDIV:
            case TKT_TIROP_ISA:
                if (in->b == r || in->c == r) return 1;
                break;
            case TKT_TIROP_TSET:
                if (in->a == r || in->b == r || in->c == r) return 1;
                break;
            case TKT_TIROP_JEQ: case TKT_TIROP_JNE: case TKT_TIROP_JLT:
            case TKT_TIROP_JLE: case TKT_TIROP_JNLT: case TKT_TIROP_JNLE:
                if (in->a == r || in->b == r) return 1;
                break;
            case TKT_TIROP_JT: case TKT_TIROP_JF: case TKT_TIROP_JNIL: case TKT_TIROP_JNNIL:
            case TKT_TIROP_JEQK: case TKT_TIROP_JNEK: case TKT_TIROP_JTABLE:
            case TKT_TIROP_USET: case TKT_TIROP_GSET: case TKT_TIROP_THROW: case TKT_TIROP_UNWRAP:
            case TKT_TIROP_ISTYPE:
                if (in->a == r) return 1;
                break;
            case TKT_TIROP_CAT: case TKT_TIROP_ICAT:
                if (r >= in->b && r <= in->c) return 1;
                break;
            case TKT_TIROP_CALL: case TKT_TIROP_BUILTIN:
                if (in->b == 0) return 1;
                if (r >= in->a && r < (uint32_t)in->a + (uint32_t)in->b) return 1;
                break;
            case TKT_TIROP_RET:
                if (in->b == 0 || (r >= in->a && r < (uint32_t)in->a + (uint32_t)in->b - 1u)) return 1;
                break;
            default:
                break;
            }
        }
    }
    return 0;
}

/* Detect loop-accumulated string concatenation `acc = acc .. rhs` across in_loop
   so emit_c99 can promote `acc` to a stack-inline O(N) tka_StrBuf. */
static void analyze_str_accumulator(const tkt_TirProto *p, const uint8_t *in_loop, tkt_TirLoop *lp)
{
    const tkt_TirBlock *lbb;
    uint32_t ii, bi, cat_gidx = TKT_TIR_NONE;
    uint8_t acc_r = 0, lhs_r = 0;
    int found_cat = 0;

    if (!lp->is_int_ind)
        return;
    lbb = &p->blocks[lp->latch_bb];
    for (ii = 0; ii + 1u < lbb->ninsts; ii++) {
        uint32_t gidx = lbb->first_inst + ii;
        const tkt_TirInst *in = &p->insts[gidx];
        if (in->op == TKT_TIROP_CAT && in->packed_op == TKT_PACKED_NONE && in->c > in->b) {
            if (found_cat)
                return; /* multiple CATs in latch: skip */
            found_cat = 1;
            cat_gidx = gidx;
            acc_r = in->a;
            lhs_r = in->b;
        }
    }
    if (!found_cat || p->reg_is_unboxed[acc_r] || tkt_packed_is_any(p->reg_pa_struct[acc_r]))
        return;
    if (acc_r == lp->idx_reg || acc_r == (uint8_t)(lp->idx_reg + 1u))
        return;

    /* Verify acc_r is ONLY read by `MOV lhs_r, acc_r` (or directly when lhs_r == acc_r)
       and ONLY written by cat_gidx across the entire loop body. */
    {
        int saw_lhs_mov = (lhs_r == acc_r);
        for (bi = 0; bi < p->nblocks; bi++) {
            const tkt_TirBlock *b = &p->blocks[bi];
            if (!in_loop[bi])
                continue;
            for (ii = 0; ii < b->ninsts; ii++) {
                uint32_t gidx = b->first_inst + ii;
                const tkt_TirInst *in = &p->insts[gidx];
                if (gidx == cat_gidx) {
                    if (lhs_r != acc_r && acc_r >= in->b && acc_r <= in->c)
                        return;
                    continue;
                }
                if (lhs_r != acc_r && in->op == TKT_TIROP_MOV && in->a == lhs_r && in->b == acc_r) {
                    saw_lhs_mov = 1;
                    continue;
                }
                if (aot_inst_writes_reg(in, acc_r))
                    return;
                /* Check any read of acc_r inside the loop. */
                switch (in->op) {
                case TKT_TIROP_MOV: case TKT_TIROP_NEG: case TKT_TIROP_NOT: case TKT_TIROP_LEN:
                case TKT_TIROP_TGETN: case TKT_TIROP_TGETF: case TKT_TIROP_SELF:
                case TKT_TIROP_ADDK: case TKT_TIROP_SUBK: case TKT_TIROP_MULK: case TKT_TIROP_DIVK:
                case TKT_TIROP_MODK: case TKT_TIROP_POWK: case TKT_TIROP_IDIVK:
                case TKT_TIROP_RSUBK: case TKT_TIROP_RDIVK:
                    if (in->b == acc_r) return;
                    break;
                case TKT_TIROP_TSETN: case TKT_TIROP_TSETF:
                    if (in->a == acc_r || in->b == acc_r) return;
                    break;
                case TKT_TIROP_TGET: case TKT_TIROP_ADD: case TKT_TIROP_SUB: case TKT_TIROP_MUL:
                case TKT_TIROP_DIV: case TKT_TIROP_MOD: case TKT_TIROP_POW: case TKT_TIROP_IDIV:
                case TKT_TIROP_ISA:
                    if (in->b == acc_r || in->c == acc_r) return;
                    break;
                case TKT_TIROP_TSET:
                    if (in->a == acc_r || in->b == acc_r || in->c == acc_r) return;
                    break;
                case TKT_TIROP_CAT: case TKT_TIROP_ICAT:
                    if (acc_r >= in->b && acc_r <= in->c) return;
                    break;
                case TKT_TIROP_CALL: case TKT_TIROP_BUILTIN:
                    if (in->b == 0 || (acc_r >= in->a && acc_r < (uint32_t)in->a + (uint32_t)in->b))
                        return;
                    break;
                case TKT_TIROP_JEQ: case TKT_TIROP_JNE: case TKT_TIROP_JLT:
                case TKT_TIROP_JLE: case TKT_TIROP_JNLT: case TKT_TIROP_JNLE:
                    if (in->a == acc_r || in->b == acc_r) return;
                    break;
                case TKT_TIROP_JT: case TKT_TIROP_JF: case TKT_TIROP_JNIL: case TKT_TIROP_JNNIL:
                case TKT_TIROP_JEQK: case TKT_TIROP_JNEK: case TKT_TIROP_JTABLE:
                case TKT_TIROP_USET: case TKT_TIROP_GSET: case TKT_TIROP_THROW: case TKT_TIROP_UNWRAP:
                case TKT_TIROP_ISTYPE:
                    if (in->a == acc_r) return;
                    break;
                case TKT_TIROP_RET:
                    return;
                default:
                    break;
                }
            }
        }
        if (!saw_lhs_mov)
            return;
    }

    lp->str_acc_ok = 1;
    lp->str_acc_reg = acc_r;
    lp->str_acc_cat = cat_gidx;
}

static void analyze_proto_loops(const tkt_TirModule *m, tkt_TirProto *p)
{
    uint32_t bi, ii, cap = 0;
    uint8_t *in_loop = NULL;
    uint32_t *stack = NULL;
    uint8_t int_regs[256]; /* 0=no, 1=int, 2=non-negative int */

    free(p->loops);
    p->loops = NULL;
    p->nloops = 0;
    free(p->inst_bce);
    p->inst_bce = NULL;
    memset(p->reg_int_narrow, 0, sizeof p->reg_int_narrow);

    if (p->has_try || p->nblocks == 0 || p->ninsts == 0)
        return;

    in_loop = (uint8_t *)malloc(p->nblocks);
    stack = (uint32_t *)malloc(p->nblocks * sizeof(uint32_t));
    p->inst_bce = (tkt_TirInstBce *)calloc(p->ninsts, sizeof(tkt_TirInstBce));
    if (!in_loop || !stack || !p->inst_bce) {
        free(in_loop);
        free(stack);
        return;
    }
    memset(int_regs, 0, sizeof int_regs);

    /* Discover RFOR loops in topological block order (outer loops before inner loops). */
    for (bi = 0; bi < p->nblocks; bi++) {
        const tkt_TirBlock *pre = &p->blocks[bi];
        const tkt_TirInst *prep;
        uint32_t prep_idx, hdr_bb, latch_bb = TKT_TIR_NONE;
        uint32_t lb, sp = 0;
        int nonneg = 0;
        tkt_TirLoop lp;

        if (pre->ninsts == 0)
            continue;
        prep_idx = pre->first_inst + pre->ninsts - 1u;
        prep = &p->insts[prep_idx];
        if (prep->op != TKT_TIROP_RFORPREP)
            continue;
        if (pre->succ0 < 0 || (uint32_t)pre->succ0 >= p->nblocks)
            continue;
        hdr_bb = (uint32_t)pre->succ0;

        /* Allow unboxed Double RFOR loops, OR boxed-idx RFOR loops with proven int start & Double limit. */
        int is_boxed_idx = 0;
        if (p->has_fast_abi) {
            if (!((p->reg_scalar_mask[prep->a] & 1u) && (p->reg_scalar_mask[prep->a + 1u] & 1u)))
                continue;
        } else {
            if (!(p->reg_is_unboxed[prep->a] && p->reg_ty[prep->a] == TKT_TIR_DOUBLE &&
                  p->reg_is_unboxed[prep->a + 1u] && p->reg_ty[prep->a + 1u] == TKT_TIR_DOUBLE)) {
                if (!preheader_start_is_int(p, bi, prep->a, int_regs, &nonneg) ||
                    !preheader_limit_is_double(p, bi, (uint8_t)(prep->a + 1u)))
                    continue;
                is_boxed_idx = !(p->reg_is_unboxed[prep->a] && p->reg_ty[prep->a] == TKT_TIR_DOUBLE);
            }
        }

        /* Find matching RFORLOOP / RFORLOOPX jumping back to hdr_bb. */
        for (lb = hdr_bb; lb < p->nblocks; lb++) {
            const tkt_TirBlock *b = &p->blocks[lb];
            if (b->ninsts == 0)
                continue;
            const tkt_TirInst *last = &p->insts[b->first_inst + b->ninsts - 1u];
            if ((last->op == TKT_TIROP_RFORLOOP || last->op == TKT_TIROP_RFORLOOPX) &&
                last->a == prep->a && (uint32_t)last->imm == hdr_bb) {
                latch_bb = lb;
                break;
            }
        }
        if (latch_bb == TKT_TIR_NONE)
            continue;

        /* Compute natural loop body blocks by reverse reachability from latch_bb to hdr_bb. */
        memset(in_loop, 0, p->nblocks);
        in_loop[hdr_bb] = 1;
        if (!in_loop[latch_bb]) {
            in_loop[latch_bb] = 1;
            stack[sp++] = latch_bb;
        }
        while (sp > 0) {
            uint32_t cur = stack[--sp];
            uint32_t pb;
            for (pb = 0; pb < p->nblocks; pb++) {
                if (in_loop[pb])
                    continue;
                if ((p->blocks[pb].succ0 >= 0 && (uint32_t)p->blocks[pb].succ0 == cur) ||
                    (p->blocks[pb].succ1 >= 0 && (uint32_t)p->blocks[pb].succ1 == cur)) {
                    in_loop[pb] = 1;
                    stack[sp++] = pb;
                }
            }
        }

        /* Ensure idx_reg is never overwritten inside the loop body (except latch),
           detect any early exit or non-latch yield inside the loop. */
        int has_early_exit = 0;
        int has_body_yield = 0;
        int has_only_builtin_fallback_yield = 1;
        {
            int idx_clean = 1;
            for (lb = 0; lb < p->nblocks && idx_clean; lb++) {
                const tkt_TirBlock *b = &p->blocks[lb];
                if (!in_loop[lb]) continue;
                if (lb != latch_bb) {
                    if ((b->succ0 >= 0 && !in_loop[b->succ0]) ||
                        (b->succ1 >= 0 && !in_loop[b->succ1]))
                        has_early_exit = 1;
                }
                for (ii = 0; ii < b->ninsts; ii++) {
                    uint32_t gidx = b->first_inst + ii;
                    const tkt_TirInst *in = &p->insts[gidx];
                    if (in->op == TKT_TIROP_RET || in->op == TKT_TIROP_THROW)
                        has_early_exit = 1;
                    if (lb == latch_bb && ii + 1u == b->ninsts)
                        continue;
                    if (in->yield_id != 0) {
                        has_body_yield = 1;
                        if (!(in->op == TKT_TIROP_CALL && b->ninsts == 1u &&
                              lb > 0 && p->blocks[lb - 1u].ninsts > 0 &&
                              p->insts[p->blocks[lb - 1u].first_inst + p->blocks[lb - 1u].ninsts - 1u].op == TKT_TIROP_BUILTIN))
                            has_only_builtin_fallback_yield = 0;
                    }
                    if (aot_inst_writes_reg(in, prep->a) ||
                        aot_inst_writes_reg(in, (uint8_t)(prep->a + 1u))) {
                        idx_clean = 0;
                        break;
                    }
                }
            }
            if (!idx_clean || (has_body_yield && !has_only_builtin_fallback_yield))
                continue;
        }

        memset(&lp, 0, sizeof lp);
        lp.prep_inst = prep_idx;
        lp.header_bb = hdr_bb;
        lp.latch_bb = latch_bb;
        lp.idx_reg = prep->a;
        lp.excl = (uint8_t)(prep->extra != 0);
        lp.boxed_idx = (uint8_t)is_boxed_idx;

        /* Determine if loop induction variable can be lowered as int64_t. */
        if (preheader_start_is_int(p, bi, prep->a, int_regs, &nonneg)) {
            lp.is_int_ind = 1;
            int_regs[prep->a] = nonneg ? 2 : 1;
        }
        if (lp.boxed_idx && !lp.is_int_ind)
            continue;

        /* Tag exact sequential packed append pattern `arr[#arr + 1] = v` inside this loop. */
        for (lb = 0; lb < p->nblocks; lb++) {
            const tkt_TirBlock *b = &p->blocks[lb];
            if (!in_loop[lb])
                continue;
            for (ii = 2; ii < b->ninsts; ii++) {
                uint32_t gidx = b->first_inst + ii;
                tkt_TirInst *in = &p->insts[gidx];
                const tkt_TirInst *p1 = NULL, *p2 = NULL;
                int64_t cv = 0;
                if (in->op == TKT_TIROP_TSET && (in->flags & TKT_TIR_F_GROW_SET) &&
                    ((tkt_packed_is_scalar(in->struct_id) && !tkt_packed_is_zero_based(in->struct_id)) ||
                     tkt_packed_is_strarr(in->struct_id)) &&
                    p->reg_pa_struct[in->b] == in->struct_id && in->a != in->c) {
                    /* Walk back past value-building ops to find LEN + ADDK defining in->c. */
                    uint32_t bk;
                    for (bk = gidx; bk > b->first_inst; bk--) {
                        const tkt_TirInst *pr = &p->insts[bk - 1u];
                        if (pr->op == TKT_TIROP_CALL && pr->math_op == TKT_MATH_NONE && !(pr->flags & TKT_TIR_F_FMT_LIT))
                            break; /* may append before this does */
                        if (pr->a == in->c) {
                            if (!p1 && pr->op == TKT_TIROP_ADDK && pr->b == in->c &&
                                is_int_const_val(&p->consts[pr->c], &cv) && cv == 1) {
                                p1 = pr;
                            } else if (p1 && pr->op == TKT_TIROP_LEN && pr->b == in->b) {
                                p2 = pr;
                                break;
                            } else {
                                break;
                            }
                        }
                    }
                    if (p1 && p2)
                        in->flags |= TKT_TIR_F_APPEND_SET;
                }
            }
        }

        /* Scan loop body for loop-invariant packed arrays and eligible MODK integer narrowing. */
        for (lb = 0; lb < p->nblocks; lb++) {
            const tkt_TirBlock *b = &p->blocks[lb];
            if (!in_loop[lb])
                continue;
            for (ii = 0; ii < b->ninsts; ii++) {
                uint32_t gidx = b->first_inst + ii;
                tkt_TirInst *in = &p->insts[gidx];

                /* Narrow `idx % const_int` on proven non-negative int64_t loop counter (`loops.tork`). */
                if (lp.is_int_ind && nonneg && in->op == TKT_TIROP_MODK &&
                    in->ty == TKT_TIR_DOUBLE && in->b == lp.idx_reg) {
                    int64_t dv = 0;
                    if (is_int_const_val(&p->consts[in->c], &dv) && dv > 0)
                        in->flags |= TKT_TIR_F_INT_NARROW;
                }

                if ((in->op == TKT_TIROP_TGET || in->op == TKT_TIROP_TSET) &&
                    tkt_packed_is_valid(in->struct_id) &&
                    p->reg_pa_struct[in->b] == in->struct_id) {
                    uint8_t arr_r = in->b;
                    int16_t arr_sid = in->struct_id;
                    int found = -1;
                    uint8_t k;

                    if (loop_contains_arr_resize(m, p, in_loop, arr_r, arr_sid))
                        continue;

                    for (k = 0; k < lp.ninv; k++) {
                        if (lp.inv_regs[k] == arr_r) { found = (int)k; break; }
                    }
                    if (found < 0 && lp.ninv < 8) {
                        found = (int)lp.ninv;
                        lp.inv_regs[lp.ninv] = arr_r;
                        lp.inv_sids[lp.ninv] = arr_sid;
                        lp.inv_written[lp.ninv] = 0;
                        lp.ninv++;
                    }
                    if (found >= 0) {
                        if (in->op == TKT_TIROP_TSET)
                            lp.inv_written[found] = 1;
                        p->inst_bce[gidx].hoist = 1;

                        /* Try preheader Bounds-Check Elimination (BCE) on unconditionally-executed
                           header accesses in int64_t loops without early exits. */
                        if (lp.is_int_ind && lb == hdr_bb && !has_early_exit && in->nil_read == TKT_TIR_NIL_NONE &&
                            p->insts[p->blocks[latch_bb].first_inst + p->blocks[latch_bb].ninsts - 1u].yield_id == 0) {
                            int effect = effect_before(p, b->first_inst, gidx);
                            uint8_t row_reg = 0;
                            if (in->c == lp.idx_reg) {
                                uint8_t bkind = tkt_packed_is_zero_based(arr_sid) ? 3u : 1u;
                                if (add_loop_bce(&lp, arr_r, arr_sid, bkind, 0, in->line, effect)) {
                                    in->flags |= TKT_TIR_F_NO_BOUNDS;
                                    p->inst_bce[gidx].kind = bkind;
                                    p->inst_bce[gidx].idx_reg = lp.idx_reg;
                                }
                            } else if (!tkt_packed_is_zero_based(arr_sid) &&
                                       match_affine_row_idx_plus1(p, in_loop, b->first_inst, gidx,
                                                                  in->c, lp.idx_reg, &row_reg)) {
                                if (add_loop_bce(&lp, arr_r, arr_sid, 2u, row_reg, in->line, effect)) {
                                    in->flags |= TKT_TIR_F_NO_BOUNDS;
                                    p->inst_bce[gidx].kind = 2u;
                                    p->inst_bce[gidx].idx_reg = lp.idx_reg;
                                    p->inst_bce[gidx].row_reg = row_reg;
                                }
                            }
                        }
                    }
                }
            }
        }

        if (lp.is_int_ind && !has_early_exit) {
            if (!has_body_yield)
                analyze_int_accumulators(p, &lp);
            analyze_str_accumulator(p, in_loop, &lp);
        }
        if (lp.boxed_idx && lp.is_int_ind)
            lp.sync_boxed_idx = (uint8_t)loop_needs_boxed_idx_sync(p, in_loop, &lp);

        if (lp.is_int_ind || lp.ninv > 0) {
            if (p->nloops == cap) {
                uint32_t nc = cap ? cap * 2 : 4;
                tkt_TirLoop *nl = (tkt_TirLoop *)realloc(p->loops, (size_t)nc * sizeof *nl);
                if (!nl)
                    break;
                p->loops = nl;
                cap = nc;
            }
            p->loops[p->nloops++] = lp;
        }
    }

    free(in_loop);
    free(stack);
}

void aot_analyze_loops(tkt_TirModule *m)
{
    uint32_t pi;
    if (!m)
        return;
    for (pi = 0; pi < m->nprotos; pi++)
        analyze_proto_loops(m, &m->protos[pi]);
}
