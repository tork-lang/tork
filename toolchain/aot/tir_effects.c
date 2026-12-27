/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Effect-driven optimization pass on TIR.
** Prunes yield sites on statically non-yielding direct calls, direct C host calls,
** pure <math.h> calls, and statically bounded loops so pure/leaf/bounded functions
** compile as flat C99 functions with no continuation or switch dispatch.
*/
#include <stdlib.h>

#include "aot.h"

static int is_finite_for_op(uint16_t op)
{
    return op == TKT_TIROP_NFORLOOP || op == TKT_TIROP_RFORLOOP || op == TKT_TIROP_RFORLOOPX;
}

static int is_loop_backedge_op(uint16_t op)
{
    switch (op) {
    case TKT_TIROP_LOOP:
    case TKT_TIROP_NFORLOOP:
    case TKT_TIROP_RFORLOOP:
    case TKT_TIROP_RFORLOOPX:
    case TKT_TIROP_AFORLOOP:
    case TKT_TIROP_GFORLOOP:
        return 1;
    default:
        return 0;
    }
}

void aot_refine_effects(tkt_TirModule *m, int interrupts_on)
{
    uint32_t pi, ii;
    uint8_t *may;
    int changed = 1;
    int iter = 0;

    if (!m || m->nprotos == 0)
        return;

    /* Optimistic fixed point: start with may[p] = 0 and propagate yieldability
       only from instructions that can actually yield (dynamic CALLs, active loop
       interrupts, or calls to yielding direct_protos). Handles self/mutual recursion. */
    may = (uint8_t *)calloc(m->nprotos, 1);
    if (!may)
        return;

    while (changed && iter++ < 16) {
        changed = 0;
        for (pi = 0; pi < m->nprotos; pi++) {
            const tkt_TirProto *p = &m->protos[pi];
            int elide_loop_irq = (!interrupts_on) || p->is_bounded;
            uint8_t cur = 0;
            for (ii = 0; ii < p->ninsts; ii++) {
                const tkt_TirInst *in = &p->insts[ii];
                if (in->op == TKT_TIROP_CALL) {
                    if (in->direct_proto >= 0 && (uint32_t)in->direct_proto < m->nprotos) {
                        if (may[in->direct_proto])
                            cur = 1;
                    } else if (in->extern_id >= 0 || in->math_op != TKT_MATH_NONE ||
                               in->packed_op != TKT_PACKED_NONE) {
                        /* Non-yielding direct C / math / packed-array call. */
                    } else {
                        cur = 1;
                    }
                } else if (is_loop_backedge_op(in->op)) {
                    if (!elide_loop_irq && !(is_finite_for_op(in->op) && !p->is_recursive))
                        cur = 1;
                }
            }
            if (cur && !may[pi]) {
                may[pi] = 1;
                changed = 1;
            }
        }
    }

    for (pi = 0; pi < m->nprotos; pi++) {
        tkt_TirProto *p = &m->protos[pi];
        int elide_loop_irq = (!interrupts_on) || p->is_bounded;
        uint32_t yid = 0;
        for (ii = 0; ii < p->ninsts; ii++) {
            tkt_TirInst *in = &p->insts[ii];
            int yields = 0;
            if (in->op == TKT_TIROP_CALL) {
                if (in->direct_proto >= 0 && (uint32_t)in->direct_proto < m->nprotos)
                    yields = may[in->direct_proto];
                else if (in->extern_id >= 0 || in->math_op != TKT_MATH_NONE ||
                         in->packed_op != TKT_PACKED_NONE)
                    yields = 0;
                else
                    yields = 1;
            } else if (is_loop_backedge_op(in->op)) {
                yields = !elide_loop_irq && !(is_finite_for_op(in->op) && !p->is_recursive);
            }
            if (yields) {
                in->flags |= TKT_TIR_F_MAY_YIELD;
                in->yield_id = ++yid;
            } else {
                in->flags &= (uint8_t)~TKT_TIR_F_MAY_YIELD;
                in->yield_id = 0;
            }
        }
        p->nyield_sites = yid;
        p->may_yield = (yid > 0) ? 1 : 0;
    }

    free(may);
}
