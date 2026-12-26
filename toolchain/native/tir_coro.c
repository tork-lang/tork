/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Coroutine & interrupt suspend-site analysis on TIR.
** Assigns sequential yield state IDs (1..K) to every yieldable instruction
** inside a prototype; prototypes with 0 yield sites compile as flat C99
** functions with no continuation or switch dispatch.
*/
#include "aot.h"

void aot_analyze_coro(tkt_TirModule *m)
{
    uint32_t pi, ii;
    for (pi = 0; pi < m->nprotos; pi++) {
        tkt_TirProto *p = &m->protos[pi];
        uint32_t yid = 0;
        p->may_yield = 0;
        p->nyield_sites = 0;
        for (ii = 0; ii < p->ninsts; ii++) {
            tkt_TirInst *in = &p->insts[ii];
            in->yield_id = 0;
            if (in->flags & TKT_TIR_F_MAY_YIELD) {
                in->yield_id = ++yid;
                p->may_yield = 1;
            }
        }
        p->nyield_sites = yid;
    }
}
