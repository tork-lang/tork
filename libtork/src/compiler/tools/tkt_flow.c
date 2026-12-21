/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
#include "tkt_flow.h"

int tkt_exitcall(const tkc_Node *e)
{
    const tkc_ECall *c;
    if (e == NULL || e->kind != TKC_ECALL)
        return 0;
    c = (const tkc_ECall *)(const void *)e;
    return c->fn->kind == TKC_ENAME && c->fn->res == TKC_RGLOBAL &&
           strcmp(((const tkc_EName *)(const void *)c->fn)->name->data, "error") == 0;
}

int tkt_flowbranches(int a, int b)
{
    return a != 0 && b != 0;
}

/* Breaks of nested loops/switches do not exit this loop. */
int tkt_breaks(const tkc_Node *s)
{
    uint32_t i;
    if (s == NULL)
        return 0;
    switch (s->kind) {
    case TKC_SBREAK: return 1;
    case TKC_SBLOCK: {
        const tkc_EList *l = (const tkc_EList *)(const void *)s;
        for (i = 0; i < l->n; i++)
            if (tkt_breaks(l->items[i])) return 1;
        return 0;
    }
    case TKC_SIF: case TKC_SGUARD: {
        const tkc_SIf *x = (const tkc_SIf *)(const void *)s;
        return tkt_breaks(x->body) || tkt_breaks(x->orelse);
    }
    case TKC_SDO: {
        const tkc_SDo *x = (const tkc_SDo *)(const void *)s;
        if (tkt_breaks(x->body)) return 1;
        for (i = 0; i < x->ncatch; i++)
            if (tkt_breaks(x->catches[i].body)) return 1;
        return 0;
    }
    default: return 0;
    }
}
