/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Which recursive functions of numbers can first be tried with 64-bit
** integers: those that only compute, compare and call themselves. A Double
** holds every whole number up to 2^53, so while the arguments and all results
** stay within that the answers are the same; a backend checks each one, and
** starts over with Doubles when one leaves it, which nothing can observe.
*/
#include <math.h>

#include "aot.h"

static int whole(const tkt_TirConst *kc)
{
    double d = kc->u.num;
    return kc->kind == TKT_TIR_KNUMBER && d >= -9007199254740992.0 && d <= 9007199254740992.0 &&
           (double)(int64_t)d == d && !(d == 0.0 && signbit(d));
}

int aot_int_recursion(const tkt_TirProto *p)
{
    uint32_t bi, ii, i;
    int calls = 0;
    if (!p->has_fast_abi || !p->is_recursive || p->nfast_uvs || p->nloops || p->nrets != 1 ||
        p->ret_ty != TKT_TIR_DOUBLE || p->nparams < 1 || p->nparams > 4)
        return 0;
    for (i = 0; i < p->nparams; i++)
        if (p->param_ty[i] != TKT_TIR_DOUBLE)
            return 0;
    for (i = 0; i < p->maxregs; i++)
        if ((p->reg_scalar_mask[i] & ~1u) || p->reg_val_mask[i] || p->reg_ptr_mask[i])
            return 0;
    for (bi = 0; bi < p->nblocks; bi++) {
        for (ii = 0; ii < p->blocks[bi].ninsts; ii++) {
            const tkt_TirInst *in = &p->insts[p->blocks[bi].first_inst + ii];
            switch (in->op) {
            case TKT_TIROP_NOP: case TKT_TIROP_UGET: case TKT_TIROP_GGET: case TKT_TIROP_GPATH:
            case TKT_TIROP_KNUM: /* the loads are of the function itself */
                break;
            case TKT_TIROP_RET:
                if (in->b > 2)
                    return 0;
                break;
            case TKT_TIROP_KCONST:
                if (!whole(&p->consts[in->imm]))
                    return 0;
                break;
            case TKT_TIROP_MOV: case TKT_TIROP_ADD: case TKT_TIROP_SUB: case TKT_TIROP_MUL:
                if (in->ty != TKT_TIR_DOUBLE)
                    return 0;
                break;
            case TKT_TIROP_ADDK: case TKT_TIROP_SUBK: case TKT_TIROP_MULK:
                if (in->ty != TKT_TIR_DOUBLE || !whole(&p->consts[in->c]))
                    return 0;
                break;
            case TKT_TIROP_JEQK: case TKT_TIROP_JNEK:
                if (!whole(&p->consts[in->extra]) || in->imm <= (int32_t)bi)
                    return 0;
                break;
            case TKT_TIROP_JMP:
            case TKT_TIROP_JEQ: case TKT_TIROP_JNE: case TKT_TIROP_JLT:
            case TKT_TIROP_JLE: case TKT_TIROP_JNLT: case TKT_TIROP_JNLE:
                if (in->imm <= (int32_t)bi) /* a loop */
                    return 0;
                break;
            case TKT_TIROP_CALL:
                if (in->direct_proto != (int32_t)p->id || in->packed_op != TKT_PACKED_NONE ||
                    in->math_op != TKT_MATH_NONE || in->b != p->nparams + 1u || in->c == 1 || in->c > 2)
                    return 0;
                calls = 1;
                break;
            default:
                return 0;
            }
        }
    }
    return calls;
}
