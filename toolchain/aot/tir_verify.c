/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** TIR structural verifier & static TRY handler propagation.
*/
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aot.h"

#define MAX_TRY_DEPTH 32

typedef struct TryEntry {
    int32_t handler_bb;
    uint8_t try_reg;
} TryEntry;

typedef struct TryState {
    uint8_t visited;
    uint8_t depth;
    TryEntry stack[MAX_TRY_DEPTH];
} TryState;

static void verr(char *err, size_t cap, const char *fmt, ...)
{
    va_list ap;
    if (!err || cap == 0)
        return;
    va_start(ap, fmt);
    vsnprintf(err, cap, fmt, ap);
    va_end(ap);
}

static int check_reg(uint8_t r, uint8_t maxregs, const char *op, char *err, size_t cap)
{
    if (r >= maxregs) {
        verr(err, cap, "TIR verify: register %u out of range (maxregs=%u) in %s",
             (unsigned)r, (unsigned)maxregs, op);
        return 0;
    }
    return 1;
}

static int propagate_edge(TryState *states, uint32_t *queue, uint32_t *qtail,
                          uint32_t nbb, int32_t dst, const TryEntry *stk, uint8_t depth,
                          char *err, size_t cap)
{
    TryState *st;
    if (dst < 0)
        return 1;
    if ((uint32_t)dst >= nbb) {
        verr(err, cap, "TIR verify: block successor %d out of range", (int)dst);
        return 0;
    }
    st = &states[dst];
    if (!st->visited) {
        st->visited = 1;
        st->depth = depth;
        if (depth > 0)
            memcpy(st->stack, stk, (size_t)depth * sizeof(TryEntry));
        queue[(*qtail)++] = (uint32_t)dst;
        return 1;
    }
    if (st->depth != depth) {
        /* Unreachable/merged mismatch: conservatively keep the shallower handler if compatible. */
        if (depth < st->depth) {
            st->depth = depth;
            if (depth > 0)
                memcpy(st->stack, stk, (size_t)depth * sizeof(TryEntry));
        }
    }
    return 1;
}

static int verify_proto(const tkt_TirModule *m, tkt_TirProto *p, char *err, size_t cap)
{
    uint32_t bi, ii;
    TryState *states = NULL;
    uint32_t *queue = NULL;
    uint32_t qhead = 0, qtail = 0;

    if (p->nblocks == 0 || p->ninsts == 0) {
        verr(err, cap, "TIR verify: proto #%u has no blocks", (unsigned)p->id);
        return 0;
    }
    if (p->nparams > p->maxregs) {
        verr(err, cap, "TIR verify: proto #%u nparams > maxregs", (unsigned)p->id);
        return 0;
    }

    for (bi = 0; bi < p->nblocks; bi++) {
        tkt_TirBlock *b = &p->blocks[bi];
        if (b->ninsts == 0 || b->first_inst + b->ninsts > p->ninsts) {
            verr(err, cap, "TIR verify: proto #%u bb%u invalid instruction range",
                 (unsigned)p->id, (unsigned)bi);
            return 0;
        }
        if (b->succ0 >= (int32_t)p->nblocks || b->succ1 >= (int32_t)p->nblocks) {
            verr(err, cap, "TIR verify: proto #%u bb%u successor out of range",
                 (unsigned)p->id, (unsigned)bi);
            return 0;
        }
        for (ii = 0; ii < b->ninsts; ii++) {
            const tkt_TirInst *in = &p->insts[b->first_inst + ii];
            const char *nm = tkt_tir_opname(in->op);
            switch (in->op) {
            case TKT_TIROP_MOV:
            case TKT_TIROP_NEG:
            case TKT_TIROP_NOT:
            case TKT_TIROP_LEN:
                if (!check_reg(in->a, p->maxregs, nm, err, cap) ||
                    !check_reg(in->b, p->maxregs, nm, err, cap))
                    return 0;
                break;
            case TKT_TIROP_KCONST:
            case TKT_TIROP_GPATH:
            case TKT_TIROP_TCLONE:
            case TKT_TIROP_TCLONER:
                if (!check_reg(in->a, p->maxregs, nm, err, cap))
                    return 0;
                if (in->imm < 0 || (uint32_t)in->imm >= p->nconsts) {
                    verr(err, cap, "TIR verify: %s constant %d out of range", nm, (int)in->imm);
                    return 0;
                }
                break;
            case TKT_TIROP_TOBJ:
                if (!check_reg(in->a, p->maxregs, nm, err, cap) ||
                    !check_reg(in->b, p->maxregs, nm, err, cap))
                    return 0;
                if (in->imm < 0 || (uint32_t)in->imm >= p->nconsts ||
                    p->consts[in->imm].kind != TKT_TIR_KTEMPLATE) {
                    verr(err, cap, "TIR verify: TOBJ template %d invalid", (int)in->imm);
                    return 0;
                }
                break;
            case TKT_TIROP_CLOSURE:
                if (!check_reg(in->a, p->maxregs, nm, err, cap))
                    return 0;
                if (in->imm < 0 || (uint32_t)in->imm >= p->nchildren ||
                    p->children[in->imm] >= m->nprotos) {
                    verr(err, cap, "TIR verify: CLOSURE child %d out of range", (int)in->imm);
                    return 0;
                }
                break;
            case TKT_TIROP_UGET:
            case TKT_TIROP_USET:
                if (!check_reg(in->a, p->maxregs, nm, err, cap))
                    return 0;
                if (in->b >= p->nupvals) {
                    verr(err, cap, "TIR verify: %s upvalue %u out of range", nm, (unsigned)in->b);
                    return 0;
                }
                break;
            case TKT_TIROP_GGET:
            case TKT_TIROP_GSET:
            case TKT_TIROP_TGETF:
            case TKT_TIROP_TSETF:
            case TKT_TIROP_SELF:
                if (!check_reg(in->a, p->maxregs, nm, err, cap))
                    return 0;
                if (in->imm < 0 || (uint32_t)in->imm >= p->nconsts ||
                    in->extra >= p->ncaches) {
                    verr(err, cap, "TIR verify: %s key/cache invalid", nm);
                    return 0;
                }
                break;
            case TKT_TIROP_TRY:
                if (!check_reg(in->a, p->maxregs, nm, err, cap))
                    return 0;
                if (in->imm < 0 || (uint32_t)in->imm >= p->nblocks) {
                    verr(err, cap, "TIR verify: TRY target block %d out of range", (int)in->imm);
                    return 0;
                }
                break;
            case TKT_TIROP_JTABLE:
                if (!check_reg(in->a, p->maxregs, nm, err, cap))
                    return 0;
                if (in->imm < 0 || (uint32_t)in->imm >= p->nconsts ||
                    p->consts[in->imm].kind != TKT_TIR_KJUMPS) {
                    verr(err, cap, "TIR verify: JTABLE map %d invalid", (int)in->imm);
                    return 0;
                }
                break;
            default:
                break;
            }
        }
    }

    /* Static TRY handler propagation (BFS from bb0). */
    states = (TryState *)calloc(p->nblocks, sizeof(TryState));
    queue = (uint32_t *)malloc((size_t)p->nblocks * sizeof(uint32_t));
    if (!states || !queue) {
        free(states);
        free(queue);
        verr(err, cap, "out of memory verifying TIR");
        return 0;
    }

    states[0].visited = 1;
    states[0].depth = 0;
    queue[qtail++] = 0;

    while (qhead < qtail) {
        uint32_t cur = queue[qhead++];
        tkt_TirBlock *b = &p->blocks[cur];
        TryEntry stk[MAX_TRY_DEPTH];
        uint8_t depth = states[cur].depth;
        if (depth > 0)
            memcpy(stk, states[cur].stack, (size_t)depth * sizeof(TryEntry));

        b->try_depth = depth;
        if (depth > 0) {
            b->handler_bb = stk[depth - 1].handler_bb;
            b->try_reg = stk[depth - 1].try_reg;
        } else {
            b->handler_bb = -1;
            b->try_reg = 0;
        }

        for (ii = 0; ii < b->ninsts; ii++) {
            const tkt_TirInst *in = &p->insts[b->first_inst + ii];
            if (in->op == TKT_TIROP_TRY) {
                /* Catch block runs at the enclosing depth (before this TRY). */
                if (!propagate_edge(states, queue, &qtail, p->nblocks, in->imm, stk, depth, err, cap)) {
                    free(states);
                    free(queue);
                    return 0;
                }
                if (depth >= MAX_TRY_DEPTH) {
                    free(states);
                    free(queue);
                    verr(err, cap, "TIR verify: TRY nesting exceeds %d", MAX_TRY_DEPTH);
                    return 0;
                }
                stk[depth].handler_bb = in->imm;
                stk[depth].try_reg = in->a;
                depth++;
            } else if (in->op == TKT_TIROP_ENDTRY) {
                if (depth > 0)
                    depth--;
            } else if (in->op == TKT_TIROP_JTABLE) {
                const tkt_TirConst *kc = &p->consts[in->imm];
                uint32_t j;
                for (j = 0; j < kc->u.jumps.nentries; j++) {
                    if (!propagate_edge(states, queue, &qtail, p->nblocks,
                                        (int32_t)kc->u.jumps.entries[j].target_bb, stk, depth, err, cap)) {
                        free(states);
                        free(queue);
                        return 0;
                    }
                }
            }
        }

        if (!propagate_edge(states, queue, &qtail, p->nblocks, b->succ0, stk, depth, err, cap) ||
            !propagate_edge(states, queue, &qtail, p->nblocks, b->succ1, stk, depth, err, cap)) {
            free(states);
            free(queue);
            return 0;
        }
    }

    free(states);
    free(queue);
    return 1;
}

int aot_verify_module(tkt_TirModule *m, char *err, size_t errcap)
{
    uint32_t i;
    if (!m || m->nprotos == 0 || m->main_proto >= m->nprotos) {
        verr(err, errcap, "TIR verify: invalid module header");
        return 0;
    }
    for (i = 0; i < m->nprotos; i++) {
        if (!verify_proto(m, &m->protos[i], err, errcap))
            return 0;
    }
    return 1;
}

/* The first instruction of p that may allocate, or ninsts. allocs: the
   functions known to allocate, for calls. */
static uint32_t first_alloc(const tkt_TirModule *m, const tkt_TirProto *p, const uint8_t *allocs)
{
    uint32_t bi, ii;
    for (bi = 0; bi < p->nblocks; bi++) {
        const tkt_TirBlock *blk = &p->blocks[bi];
        for (ii = blk->first_inst; ii < blk->first_inst + blk->ninsts; ii++) {
            const tkt_TirInst *in = &p->insts[ii];
            int allocates = 0;
            switch (in->op) {
            case TKT_TIROP_TNEW:
            case TKT_TIROP_TCLONE:
            case TKT_TIROP_TCLONER:
            case TKT_TIROP_CAT:
            case TKT_TIROP_ICAT:
            case TKT_TIROP_CLOSURE:
            case TKT_TIROP_VARPACK:
                allocates = 1;
                break;
            case TKT_TIROP_TOBJ:
                /* Stack-lowered struct construction allocates 0 bytes. */
                allocates = !(in->ty == TKT_TIR_STRUCT && in->struct_id >= 0 &&
                              (uint32_t)in->struct_id < m->nstructs && m->structs[in->struct_id].is_value);
                break;
            case TKT_TIROP_TSET:
                allocates = aot_key_is_append(p, blk->first_inst, ii);
                break;
            case TKT_TIROP_CALL:
                if (in->packed_op != TKT_PACKED_NONE)
                    allocates = in->packed_op == TKT_PACKED_NEW || in->packed_op == TKT_PACKED_APPEND ||
                                in->packed_op == TKT_PACKED_FILLED || in->packed_op == TKT_PACKED_STR_JOINED;
                else if (in->math_op != TKT_MATH_NONE)
                    allocates = 0;
                else if (in->direct_proto >= 0 && (uint32_t)in->direct_proto < m->nprotos)
                    allocates = allocs[in->direct_proto];
                else if (in->extern_id >= 0 && (uint32_t)in->extern_id < m->nexterns)
                    allocates = 0;
                else
                    allocates = !(ii > 0 && in[-1].op == TKT_TIROP_BUILTIN && in[-1].ty == TKT_TIR_VECTOR &&
                                  in[-1].a == in->a);
                break;
            default:
                break;
            }
            /* Copying a struct that this function boxes makes a new object. */
            if (in->copy && in->copy_kind == TKT_TIR_COPY_FLAT && in->copy_sid < 64 &&
                (p->boxed_struct_sids & (1ULL << in->copy_sid)))
                allocates = 1;
            if (allocates)
                return ii;
        }
    }
    return p->ninsts;
}

/* Hard AOT zero-GC invariant verification for @forbid(Alloc) prototypes.
   Runs AFTER specialization so stack-allocated structs and packed-array ops
   have already been lowered; fails compilation if any GC heap allocation
   survives, in the function or in one it calls. */
int aot_verify_noalloc(const tkt_TirModule *m, char *err, size_t errcap)
{
    uint32_t pi, ii;
    int changed = 1, ok = 1;
    uint8_t *allocs;
    if (!m)
        return 1;
    allocs = (uint8_t *)calloc(m->nprotos ? m->nprotos : 1u, 1);
    if (!allocs) {
        verr(err, errcap, "not enough memory");
        return 0;
    }
    /* A function without a direct form is called with boxed values; one with
       its own @forbid(Alloc) is checked for itself. */
    for (pi = 0; pi < m->nprotos; pi++)
        allocs[pi] = (uint8_t)(!m->protos[pi].has_fast_abi && !m->protos[pi].forbid_alloc);
    while (changed) {
        changed = 0;
        for (pi = 0; pi < m->nprotos; pi++) {
            const tkt_TirProto *p = &m->protos[pi];
            if (!allocs[pi] && !p->forbid_alloc && first_alloc(m, p, allocs) < p->ninsts) {
                allocs[pi] = 1;
                changed = 1;
            }
        }
    }
    for (pi = 0; pi < m->nprotos && ok; pi++) {
        const tkt_TirProto *p = &m->protos[pi];
        const tkt_TirInst *in;
        if (!p->forbid_alloc || (ii = first_alloc(m, p, allocs)) == p->ninsts)
            continue;
        in = &p->insts[ii];
        ok = 0;
        if (in->op == TKT_TIROP_CALL && in->direct_proto >= 0 && m->protos[in->direct_proto].name_str) {
            verr(err, errcap,
                 "@forbid(Alloc) violated in '%s' at line %u: '%s', which it calls, requires GC/heap allocation",
                 p->name_str ? m->strings[p->name_str - 1].data : "<anon>", (unsigned)in->line,
                 m->strings[m->protos[in->direct_proto].name_str - 1].data);
        } else {
            verr(err, errcap,
                 "@forbid(Alloc) violated in '%s' at line %u: '%s' requires GC/heap allocation",
                 p->name_str ? m->strings[p->name_str - 1].data : "<anon>", (unsigned)in->line, tkt_tir_opname(in->op));
        }
    }
    free(allocs);
    return ok;
}

static int16_t match_class_tmpl(const tkt_TirModule *m, const tkt_TirConst *kc)
{
    uint32_t si, fi, ti;
    if (!m || !kc || kc->kind != TKT_TIR_KTEMPLATE)
        return -1;
    for (si = 0; si < m->nstructs; si++) {
        const tkt_TirStruct *st = &m->structs[si];
        int all_ok = 1;
        if (st->nfields != kc->u.tmpl.nfields)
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

static const char *escape_op_reason(uint16_t op)
{
    switch (op) {
    case TKT_TIROP_CALL:
        return "passed to dynamic or non-specialized call";
    case TKT_TIROP_RET:
        return "returned across dynamic boundary";
    case TKT_TIROP_TSET:
    case TKT_TIROP_TSETN:
    case TKT_TIROP_TFILL:
        return "stored in untyped table or array";
    case TKT_TIROP_TSETF:
        return "stored in non-struct field";
    case TKT_TIROP_USET:
    case TKT_TIROP_GSET:
        return "stored in upvalue or global";
    case TKT_TIROP_THROW:
        return "thrown as error value";
    case TKT_TIROP_SELF:
    case TKT_TIROP_TGETF:
        return "dynamic member access";
    case TKT_TIROP_JEQ:
    case TKT_TIROP_JNE:
    case TKT_TIROP_JEQK:
    case TKT_TIROP_JNEK:
        return "dynamic equality comparison";
    default:
        return "escaped to boxed operation";
    }
}

static void mark_loop_blocks(const tkt_TirProto *p, uint8_t *in_loop)
{
    uint32_t bi, k;
    for (bi = 0; bi < p->nblocks; bi++) {
        const tkt_TirBlock *b = &p->blocks[bi];
        int32_t targets[3];
        int nt = 0, ti;
        if (b->succ0 >= 0 && (uint32_t)b->succ0 <= bi)
            targets[nt++] = b->succ0;
        if (b->succ1 >= 0 && (uint32_t)b->succ1 <= bi)
            targets[nt++] = b->succ1;
        if (b->ninsts > 0) {
            const tkt_TirInst *last = &p->insts[b->first_inst + b->ninsts - 1];
            switch (last->op) {
            case TKT_TIROP_LOOP:
            case TKT_TIROP_NFORLOOP:
            case TKT_TIROP_RFORLOOP:
            case TKT_TIROP_RFORLOOPX:
            case TKT_TIROP_AFORLOOP:
            case TKT_TIROP_GFORLOOP:
                if (last->imm >= 0 && (uint32_t)last->imm <= bi)
                    targets[nt++] = last->imm;
                break;
            default:
                break;
            }
        }
        for (ti = 0; ti < nt; ti++) {
            for (k = (uint32_t)targets[ti]; k <= bi; k++)
                in_loop[k] = 1;
        }
    }
}

void aot_emit_alloc_report(const tkt_TirModule *m, FILE *out)
{
    uint32_t pi, bi, ii;
    uint32_t n_loop_allocs = 0, n_boxed_structs = 0, n_large_copies = 0;
    const char *fname;

    if (!m || !out)
        return;
    fname = m->chunkname ? m->chunkname : "<module>";
    if (fname[0] == '@')
        fname++;

    for (pi = 0; pi < m->nprotos; pi++) {
        const tkt_TirProto *p = &m->protos[pi];
        const char *pnm = p->name_str ? m->strings[p->name_str - 1].data
                                      : (pi == m->main_proto ? "<main>" : "<anon>");
        uint8_t *in_loop = NULL;
        uint32_t sid;

        /* Skip compiler-synthesized VM fallback helpers (__fill, default ctor). */
        if (p->ctor_tmpl_k >= 0 || strcmp(pnm, "__fill") == 0)
            continue;

        if (p->nblocks > 0) {
            in_loop = (uint8_t *)calloc(p->nblocks, 1);
            if (in_loop)
                mark_loop_blocks(p, in_loop);
        }

        for (bi = 0; bi < p->nblocks; bi++) {
            const tkt_TirBlock *b = &p->blocks[bi];
            if (!in_loop || !in_loop[bi])
                continue;
            for (ii = 0; ii < b->ninsts; ii++) {
                const tkt_TirInst *in = &p->insts[b->first_inst + ii];
                switch (in->op) {
                case TKT_TIROP_TNEW:
                    if (in->packed_op != TKT_PACKED_NEW) {
                        fprintf(out, "%s:%u: note[aot]: heap table/array allocation inside loop in '%s'\n",
                                fname, (unsigned)in->line, pnm);
                        n_loop_allocs++;
                    }
                    break;
                case TKT_TIROP_TCLONE:
                case TKT_TIROP_TCLONER:
                    fprintf(out, "%s:%u: note[aot]: heap table/array allocation inside loop in '%s'\n",
                            fname, (unsigned)in->line, pnm);
                    n_loop_allocs++;
                    break;
                case TKT_TIROP_CAT:
                case TKT_TIROP_ICAT:
                    fprintf(out, "%s:%u: note[aot]: string allocation inside loop in '%s'\n",
                            fname, (unsigned)in->line, pnm);
                    n_loop_allocs++;
                    break;
                case TKT_TIROP_CLOSURE:
                    fprintf(out, "%s:%u: note[aot]: closure allocation inside loop in '%s'\n",
                            fname, (unsigned)in->line, pnm);
                    n_loop_allocs++;
                    break;
                case TKT_TIROP_VARPACK:
                    fprintf(out, "%s:%u: note[aot]: vararg table allocation inside loop in '%s'\n",
                            fname, (unsigned)in->line, pnm);
                    n_loop_allocs++;
                    break;
                case TKT_TIROP_TOBJ:
                    if (!(in->ty == TKT_TIR_STRUCT && in->struct_id >= 0 &&
                          (uint32_t)in->struct_id < m->nstructs && m->structs[in->struct_id].is_value)) {
                        int16_t ci = (in->imm >= 0 && (uint32_t)in->imm < p->nconsts)
                                         ? match_class_tmpl(m, &p->consts[in->imm])
                                         : -1;
                        if (ci >= 0 && (uint32_t)ci < m->nstructs) {
                            const tkt_TirStruct *st = &m->structs[ci];
                            if (st->is_value) {
                                fprintf(out, "%s:%u: note[aot]: heap allocation of boxed struct '%s' inside loop in '%s'\n",
                                        fname, (unsigned)in->line, st->name, pnm);
                            } else if (st->is_struct_eligible) {
                                fprintf(out, "%s:%u: note[aot]: heap allocation of class '%s' inside loop in '%s' (all fields are scalar; consider 'struct')\n",
                                        fname, (unsigned)in->line, st->name, pnm);
                            } else {
                                fprintf(out, "%s:%u: note[aot]: heap allocation of class '%s' inside loop in '%s'\n",
                                        fname, (unsigned)in->line, st->name, pnm);
                            }
                        } else {
                            fprintf(out, "%s:%u: note[aot]: heap object allocation inside loop in '%s'\n",
                                    fname, (unsigned)in->line, pnm);
                        }
                        n_loop_allocs++;
                    }
                    break;
                case TKT_TIROP_MOV:
                case TKT_TIROP_TGET:
                case TKT_TIROP_TGETN:
                case TKT_TIROP_TGETF:
                    if (in->copy && in->copy_kind == TKT_TIR_COPY_FLAT && m->structs[in->copy_sid].c_size > 64) {
                        const tkt_TirStruct *st = &m->structs[in->copy_sid];
                        fprintf(out, "%s:%u: note[aot]: large struct '%s' (%u B) copied by value inside loop in '%s'\n",
                                fname, (unsigned)in->line, st->name, (unsigned)st->c_size, pnm);
                        n_large_copies++;
                    }
                    break;
                case TKT_TIROP_TSET:
                case TKT_TIROP_TSETN:
                    if (in->ty == TKT_TIR_STRUCT && in->struct_id >= 0 &&
                        (uint32_t)in->struct_id < m->nstructs && m->structs[in->struct_id].c_size > 64) {
                        const tkt_TirStruct *st = &m->structs[in->struct_id];
                        fprintf(out, "%s:%u: note[aot]: large struct '%s' (%u B) copied by value into array inside loop in '%s'\n",
                                fname, (unsigned)in->line, st->name, (unsigned)st->c_size, pnm);
                        n_large_copies++;
                    }
                    break;
                case TKT_TIROP_CALL:
                    if (in->packed_op == TKT_PACKED_APPEND) {
                        fprintf(out, "%s:%u: note[aot]: packed array append may allocate inside loop in '%s'\n",
                                fname, (unsigned)in->line, pnm);
                        n_loop_allocs++;
                    } else if (in->direct_proto >= 0 && (uint32_t)in->direct_proto < m->nprotos) {
                        const tkt_TirProto *tp = &m->protos[in->direct_proto];
                        if (tp->has_fast_abi) {
                            uint8_t k;
                            for (k = 0; k < tp->nparams && k < 16; k++) {
                                int16_t psid = tp->param_struct[k];
                                if (tp->param_ty[k] == TKT_TIR_STRUCT && psid >= 0 &&
                                    (uint32_t)psid < m->nstructs && m->structs[psid].c_size > 64) {
                                    const tkt_TirStruct *st = &m->structs[psid];
                                    fprintf(out, "%s:%u: note[aot]: large struct '%s' (%u B) passed by value inside loop in '%s'\n",
                                            fname, (unsigned)in->line, st->name, (unsigned)st->c_size, pnm);
                                    n_large_copies++;
                                }
                            }
                        }
                    }
                    break;
                default:
                    break;
                }
            }
        }
        free(in_loop);

        if (p->boxed_struct_sids != 0) {
            for (sid = 0; sid < 64 && sid < m->nstructs; sid++) {
                if ((p->boxed_struct_sids & (1ULL << sid)) != 0 && m->structs[sid].is_value) {
                    uint32_t eline = p->boxed_struct_line[sid] ? p->boxed_struct_line[sid] : p->linedefined;
                    fprintf(out, "%s:%u: note[aot]: struct '%s' boxed on heap in '%s' (%s)\n",
                            fname, (unsigned)eline, m->structs[sid].name, pnm,
                            escape_op_reason(p->boxed_struct_op[sid]));
                    n_boxed_structs++;
                }
            }
        }
    }

    fprintf(out, "%s: note[aot]: alloc summary: %u loop heap allocation(s), %u boxed struct(s), %u large struct copy(s) in loops\n",
            fname, (unsigned)n_loop_allocs, (unsigned)n_boxed_structs, (unsigned)n_large_copies);
}
