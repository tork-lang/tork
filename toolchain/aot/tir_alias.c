/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** What may resize a packed array, and which registers may hold the same one.
** Growing an array moves its elements, so a pointer to one, or a cached data
** pointer, is only good until the next instruction that may resize it.
*/
#include "aot.h"

int aot_struct_contains(const tkt_TirModule *m, int16_t outer, int16_t inner)
{
    uint32_t i;
    const tkt_TirStruct *st;
    if (outer < 0 || (uint32_t)outer >= m->nstructs)
        return 0;
    if (outer == inner)
        return 1;
    st = &m->structs[outer];
    if (!st->is_value && !st->is_synth_record)
        return 0;
    for (i = 0; i < st->nfields; i++) {
        if (st->fields[i].ty == TKT_TIR_STRUCT && aot_struct_contains(m, st->fields[i].nested_sid, inner))
            return 1;
    }
    return 0;
}

/* The arrays `in` itself may resize: 0 none, 1 those of *sid, 2 any. */
static int resized_by(const tkt_TirInst *in, int16_t *sid)
{
    *sid = in->struct_id;
    switch (in->op) {
    case TKT_TIROP_TSET:
    case TKT_TIROP_TSETN:
        return (in->flags & TKT_TIR_F_GROW_SET) != 0;
    case TKT_TIROP_CALL:
        switch (in->packed_op) {
        case TKT_PACKED_APPEND: case TKT_PACKED_CLEAR: case TKT_PACKED_POPLAST:
            return 1;
        case TKT_PACKED_NONE:
            break;
        default:
            return 0;
        }
        if (in->math_op != TKT_MATH_NONE || in->direct_proto >= 0 || in->extern_id >= 0 ||
            (in->flags & TKT_TIR_F_FMT_LIT))
            return 0;
        return 2;
    case TKT_TIROP_ADD: case TKT_TIROP_SUB: case TKT_TIROP_MUL: case TKT_TIROP_DIV:
    case TKT_TIROP_MOD: case TKT_TIROP_POW: case TKT_TIROP_IDIV:
    case TKT_TIROP_ADDK: case TKT_TIROP_SUBK: case TKT_TIROP_MULK: case TKT_TIROP_DIVK:
    case TKT_TIROP_MODK: case TKT_TIROP_POWK: case TKT_TIROP_IDIVK:
    case TKT_TIROP_RSUBK: case TKT_TIROP_RDIVK: case TKT_TIROP_NEG:
        return in->ty == TKT_TIR_ANY ? 2 : 0; /* a metamethod */
    default:
        return 0;
    }
}

int aot_inst_resizes_sid(const tkt_TirModule *m, const tkt_TirInst *in, int16_t inner)
{
    int16_t sid;
    int how = resized_by(in, &sid);
    if (how == 2)
        return 1;
    if (how == 1)
        return aot_struct_contains(m, sid, inner);
    if (in->op == TKT_TIROP_CALL && in->direct_proto >= 0 && (uint32_t)in->direct_proto < m->nprotos &&
        in->packed_op == TKT_PACKED_NONE) {
        const tkt_TirProto *tp = &m->protos[in->direct_proto];
        uint32_t i;
        if (tp->resizes_any)
            return 1;
        for (i = 0; i < 64 && i < m->nstructs; i++)
            if (((tp->resizes >> i) & 1u) && aot_struct_contains(m, (int16_t)i, inner))
                return 1;
    }
    return 0;
}

int aot_summarize_resizes(tkt_TirModule *m, int fresh)
{
    int changed = 0, again = 1;
    uint32_t pi, i;
    uint64_t was = 0, now = 0;
    for (pi = 0; pi < m->nprotos; pi++) {
        tkt_TirProto *p = &m->protos[pi];
        was = was * 1000003u + p->resizes * 2u + p->resizes_any;
        if (fresh) {
            p->resizes = 0;
            p->resizes_any = 0;
        }
    }
    while (again) {
        again = 0;
        for (pi = 0; pi < m->nprotos; pi++) {
            tkt_TirProto *p = &m->protos[pi];
            uint64_t sids = p->resizes;
            uint8_t any = p->resizes_any;
            for (i = 0; i < p->ninsts; i++) {
                const tkt_TirInst *in = &p->insts[i];
                int16_t sid;
                int how = resized_by(in, &sid);
                if (how == 2 || (how == 1 && sid >= 64))
                    any = 1;
                else if (how == 1 && sid >= 0)
                    sids |= 1ULL << (unsigned)sid;
                if (in->op == TKT_TIROP_CALL && in->direct_proto >= 0 && (uint32_t)in->direct_proto < m->nprotos) {
                    sids |= m->protos[in->direct_proto].resizes;
                    any |= m->protos[in->direct_proto].resizes_any;
                }
            }
            if (sids != p->resizes || any != p->resizes_any) {
                p->resizes = sids;
                p->resizes_any = any;
                again = 1;
            }
        }
    }
    for (pi = 0; pi < m->nprotos; pi++)
        now = now * 1000003u + m->protos[pi].resizes * 2u + m->protos[pi].resizes_any;
    changed = now != was;
    return changed;
}

static uint32_t block_start(const tkt_TirProto *p, uint32_t gidx)
{
    uint32_t bi;
    for (bi = 0; bi < p->nblocks; bi++) {
        const tkt_TirBlock *blk = &p->blocks[bi];
        if (gidx >= blk->first_inst && gidx < blk->first_inst + blk->ninsts)
            return blk->first_inst;
    }
    return gidx;
}

static int written_between(const tkt_TirProto *p, uint32_t from, uint32_t to, uint8_t r)
{
    for (; from < to; from++)
        if (aot_inst_writes_reg(&p->insts[from], r))
            return 1;
    return 0;
}

/* How the pointer in R(r) before instruction gidx was made, in the same block:
   the index of the instruction, or TKT_TIR_NONE when it is not known. */
static uint32_t ptr_def(const tkt_TirProto *p, uint32_t first, uint32_t gidx, uint8_t r)
{
    uint32_t k;
    for (k = gidx; k > first; k--) {
        const tkt_TirInst *in = &p->insts[k - 1u];
        if (!aot_inst_writes_reg(in, r))
            continue;
        if (in->copy_kind == TKT_TIR_COPY_FLAT && in->copy)
            return TKT_TIR_NONE;
        switch (in->op) {
        case TKT_TIROP_TGET: case TKT_TIROP_TGETN:
            return in->ty == TKT_TIR_STRUCT && in->struct_is_ptr ? k - 1u : TKT_TIR_NONE;
        case TKT_TIROP_TGETF:
            return in->ty == TKT_TIR_STRUCT && in->struct_id >= 0 && in->struct_is_ptr ? k - 1u : TKT_TIR_NONE;
        case TKT_TIROP_SELF:
            return r == in->a + 1u && in->direct_proto >= 0 && in->struct_id >= 0 && in->struct_is_ptr
                       ? k - 1u : TKT_TIR_NONE;
        case TKT_TIROP_MOV:
            return in->ty == TKT_TIR_STRUCT && in->struct_is_ptr == 1 ? k - 1u : TKT_TIR_NONE;
        default:
            return TKT_TIR_NONE;
        }
    }
    return TKT_TIR_NONE;
}

int aot_ptr_chain(const tkt_TirModule *m, const tkt_TirProto *p, uint32_t gidx, uint8_t r,
                  uint32_t chain[AOT_MAXCHAIN], int *resized)
{
    uint32_t first = block_start(p, gidx), at = gidx, k;
    int n = 0;
    *resized = 0;
    for (;;) {
        const tkt_TirInst *in;
        uint32_t d = ptr_def(p, first, at, r);
        if (d == TKT_TIR_NONE || n == AOT_MAXCHAIN)
            return 0;
        in = &p->insts[d];
        chain[n++] = d;
        if (in->op == TKT_TIROP_TGET || in->op == TKT_TIROP_TGETN) {
            for (k = d + 1u; k < gidx && !*resized; k++)
                *resized = aot_inst_resizes_sid(m, &p->insts[k], in->struct_id);
            /* The array and index must still be in their registers; the
               pointer itself has a C variable of its own. */
            if (written_between(p, d + 1u, gidx, in->b) ||
                (in->op == TKT_TIROP_TGET && written_between(p, d + 1u, gidx, in->c)))
                return 0;
            return n;
        }
        r = in->b;
        at = d;
    }
}

int aot_ptr_operands(const tkt_TirInst *in, uint8_t regs[AOT_MAXPTRS])
{
    int n = 0;
    uint32_t k;
    switch (in->op) {
    case TKT_TIROP_MOV:
        if (in->ty == TKT_TIR_STRUCT && in->struct_is_ptr == 1)
            regs[n++] = in->b;
        break;
    case TKT_TIROP_TGETF:
        if (in->struct_id >= 0 && in->field_idx >= 0 && in->struct_is_ptr)
            regs[n++] = in->b;
        break;
    case TKT_TIROP_SELF:
        if (in->struct_id >= 0 && in->direct_proto >= 0 && in->packed_op == TKT_PACKED_NONE && in->struct_is_ptr)
            regs[n++] = in->b;
        break;
    case TKT_TIROP_TSETF:
        if (in->struct_id >= 0 && in->field_idx >= 0) {
            if (in->struct_is_ptr & 1u)
                regs[n++] = in->b;
            if (in->struct_is_ptr & 2u)
                regs[n++] = in->a;
        }
        break;
    case TKT_TIROP_TSET:
    case TKT_TIROP_TSETN:
        if (in->ty == TKT_TIR_STRUCT && in->struct_id >= 0 && in->struct_is_ptr)
            regs[n++] = in->a;
        break;
    case TKT_TIROP_CALL:
        if (in->packed_op == TKT_PACKED_APPEND && in->struct_id >= 0 && in->struct_is_ptr)
            regs[n++] = (uint8_t)(in->a + 2u);
        else if (in->direct_proto >= 0 && in->packed_op == TKT_PACKED_NONE)
            for (k = 0; k < 8; k++)
                if (in->struct_is_ptr & (1u << k))
                    regs[n++] = (uint8_t)(in->a + 1u + k);
        break;
    default:
        break;
    }
    return n;
}

/* ---- Which registers may hold the same array. ---- */

/* The register R(r) was copied from before instruction gidx: SELF's receiver. */
static uint8_t array_source(const tkt_TirProto *p, uint32_t gidx, uint8_t r)
{
    uint32_t first = block_start(p, gidx), k;
    for (k = gidx; k > first; k--) {
        const tkt_TirInst *in = &p->insts[k - 1u];
        if (!aot_inst_writes_reg(in, r))
            continue;
        if ((in->op == TKT_TIROP_SELF && r == in->a + 1u) || (in->op == TKT_TIROP_MOV && in->a == r)) {
            r = in->b;
            continue;
        }
        break;
    }
    return r;
}

enum { FROM_ELSEWHERE, FROM_PARAM, FROM_NEW };

/* Where every array ever in R(r) comes from. */
static int array_origin(const tkt_TirProto *p, uint8_t r)
{
    uint32_t i;
    int fresh = 0;
    for (i = 0; i < p->ninsts; i++) {
        const tkt_TirInst *in = &p->insts[i];
        if (!aot_inst_writes_reg(in, r))
            continue;
        if (in->a == r && ((in->op == TKT_TIROP_TNEW && in->ty == TKT_TIR_PACKED_ARRAY) ||
                           (in->op == TKT_TIROP_CALL && in->packed_op == TKT_PACKED_FILLED))) {
            fresh = 1;
            continue;
        }
        if (in->op == TKT_TIROP_KNIL || in->op == TKT_TIROP_KNUM || in->op == TKT_TIROP_KBOOL ||
            in->op == TKT_TIROP_GGET || in->op == TKT_TIROP_GPATH ||
            (in->a == r && (in->ty == TKT_TIR_DOUBLE || in->ty == TKT_TIR_INT || in->ty == TKT_TIR_BOOL ||
                            in->ty == TKT_TIR_VECTOR || in->ty == TKT_TIR_STRUCT || in->ty == TKT_TIR_STRING)))
            continue; /* not an array */
        return FROM_ELSEWHERE;
    }
    if (r < p->nparams)
        return fresh ? FROM_ELSEWHERE : FROM_PARAM;
    return fresh ? FROM_NEW : FROM_ELSEWHERE;
}

int aot_inst_resizes_array(const tkt_TirProto *p, uint32_t gidx, uint8_t arr_r, int16_t arr_sid)
{
    const tkt_TirInst *in = &p->insts[gidx];
    int16_t sid;
    uint8_t r, s;
    int a, b;
    if (resized_by(in, &sid) != 1 || sid != arr_sid)
        return 0;
    r = array_source(p, gidx, in->op == TKT_TIROP_CALL ? (uint8_t)(in->a + 1u) : in->b);
    s = arr_r;
    if (r == s)
        return 1;
    a = array_origin(p, r);
    b = array_origin(p, s);
    /* Two registers that only ever hold arrays made here hold different ones,
       and a new array is not one that was passed in. */
    return !(a != FROM_ELSEWHERE && b != FROM_ELSEWHERE && (a == FROM_NEW || b == FROM_NEW));
}
