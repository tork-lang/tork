/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Canonical bytecode -> TIR decoder and dumper (tkt_tir.h).
** Built into the tork command only, never into libtork.
*/
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../bytecode/tk_opcodes.h"
#include "tkt_tir.h"

/* ---- Static tables ---- */

static const char *const op_names[TKT_TIROP_COUNT] = {
#define TKT_TIROP_STR(name) #name,
    TKT_TIR_OPS(TKT_TIROP_STR)
#undef TKT_TIROP_STR
};

static const uint8_t bc_words[TK_NOPCODES] = {
#define TK_OPW(name, words) words,
    TK_OPCODES(TK_OPW)
#undef TK_OPW
};

const char *tkt_tir_opname(uint16_t op)
{
    return op < TKT_TIROP_COUNT ? op_names[op] : "?";
}

/* ---- Bounded bytecode reader ---- */

typedef struct TirRd {
    const uint8_t *p, *end;
    int err;
} TirRd;

static uint8_t rd_u8(TirRd *r)
{
    if (r->p >= r->end) {
        r->err = 1;
        return 0;
    }
    return *r->p++;
}

static uint32_t rd_u32(TirRd *r)
{
    uint32_t v;
    if ((size_t)(r->end - r->p) < 4) {
        r->err = 1;
        return 0;
    }
    v = (uint32_t)r->p[0] | ((uint32_t)r->p[1] << 8) |
        ((uint32_t)r->p[2] << 16) | ((uint32_t)r->p[3] << 24);
    r->p += 4;
    return v;
}

static uint64_t rd_u64(TirRd *r)
{
    uint64_t v = 0;
    int i;
    if ((size_t)(r->end - r->p) < 8) {
        r->err = 1;
        return 0;
    }
    for (i = 0; i < 8; i++)
        v |= (uint64_t)r->p[i] << (8 * i);
    r->p += 8;
    return v;
}

static uint32_t rd_varint(TirRd *r)
{
    uint32_t v = 0;
    int sh = 0;
    for (;;) {
        uint8_t b = rd_u8(r);
        if (r->err || sh > 28) {
            r->err = 1;
            return 0;
        }
        v |= (uint32_t)(b & 0x7Fu) << sh;
        if (!(b & 0x80u))
            return v;
        sh += 7;
    }
}

static void seterr(char *err, size_t cap, const char *fmt, ...)
{
    va_list ap;
    if (!err || cap == 0)
        return;
    va_start(ap, fmt);
    vsnprintf(err, cap, fmt, ap);
    va_end(ap);
}

static int read_simple_const(TirRd *r, uint32_t nstrings, tkt_TirSimpleConst *out)
{
    uint8_t k = rd_u8(r);
    memset(out, 0, sizeof *out);
    switch (k) {
    case TK_KNIL:
        out->kind = TKT_TIR_KNIL;
        return !r->err;
    case TK_KFALSE:
        out->kind = TKT_TIR_KFALSE;
        return !r->err;
    case TK_KTRUE:
        out->kind = TKT_TIR_KTRUE;
        return !r->err;
    case TK_KNUMBER: {
        uint64_t b = rd_u64(r);
        out->kind = TKT_TIR_KNUMBER;
        memcpy(&out->u.num, &b, 8);
        return !r->err;
    }
    case TK_KINTEGER:
        out->kind = TKT_TIR_KINTEGER;
        out->u.i64 = (int64_t)rd_u64(r);
        return !r->err;
    case TK_KVECTOR: {
        int i;
        out->kind = TKT_TIR_KVECTOR;
        for (i = 0; i < 3; i++) {
            uint32_t w = rd_u32(r);
            memcpy(&out->u.vec[i], &w, 4);
        }
        return !r->err;
    }
    case TK_KSTRING: {
        uint32_t idx = rd_varint(r);
        if (r->err || idx >= nstrings) {
            r->err = 1;
            return 0;
        }
        out->kind = TKT_TIR_KSTRING;
        out->u.str_idx = idx;
        return 1;
    }
    default:
        r->err = 1;
        return 0;
    }
}

static int read_const(TirRd *r, uint32_t nstrings, tkt_TirConst *out)
{
    uint8_t k;
    memset(out, 0, sizeof *out);
    if (r->p >= r->end) {
        r->err = 1;
        return 0;
    }
    k = *r->p;
    if (k == TK_KIMPORT) {
        uint32_t n, i;
        r->p++;
        n = rd_varint(r);
        if (r->err || n == 0 || n > TK_MAXIMPORT) {
            r->err = 1;
            return 0;
        }
        out->kind = TKT_TIR_KIMPORT;
        out->u.imp.n = (uint8_t)n;
        for (i = 0; i < n; i++) {
            uint32_t s = rd_varint(r);
            if (r->err || s >= nstrings) {
                r->err = 1;
                return 0;
            }
            out->u.imp.names[i] = s;
        }
        return 1;
    }
    if (k == TK_KTEMPLATE) {
        uint32_t n, i;
        r->p++;
        n = rd_varint(r);
        if (r->err || n > (uint32_t)(r->end - r->p)) {
            r->err = 1;
            return 0;
        }
        out->kind = TKT_TIR_KTEMPLATE;
        out->u.tmpl.nfields = n;
        if (n > 0) {
            out->u.tmpl.fields = (tkt_TirTemplateField *)calloc(n, sizeof(tkt_TirTemplateField));
            if (out->u.tmpl.fields == NULL) {
                r->err = 1;
                return 0;
            }
        }
        for (i = 0; i < n; i++) {
            uint32_t ks = rd_varint(r);
            if (r->err || ks >= nstrings) {
                r->err = 1;
                return 0;
            }
            out->u.tmpl.fields[i].key_str = ks;
            if (!read_simple_const(r, nstrings, &out->u.tmpl.fields[i].val))
                return 0;
        }
        return 1;
    }
    if (k == TK_KJUMPS) {
        uint32_t n, i;
        r->p++;
        n = rd_varint(r);
        if (r->err || n > (uint32_t)(r->end - r->p)) {
            r->err = 1;
            return 0;
        }
        out->kind = TKT_TIR_KJUMPS;
        out->u.jumps.nentries = n;
        if (n > 0) {
            out->u.jumps.entries = (tkt_TirJumpEntry *)calloc(n, sizeof(tkt_TirJumpEntry));
            if (out->u.jumps.entries == NULL) {
                r->err = 1;
                return 0;
            }
        }
        for (i = 0; i < n; i++) {
            uint32_t z;
            if (!read_simple_const(r, nstrings, &out->u.jumps.entries[i].key))
                return 0;
            z = rd_varint(r);
            if (r->err)
                return 0;
            out->u.jumps.entries[i].raw_off = (int32_t)((z >> 1) ^ (0u - (z & 1u)));
            out->u.jumps.entries[i].target_bb = TKT_TIR_NONE;
        }
        return 1;
    }
    {
        tkt_TirSimpleConst sc;
        if (!read_simple_const(r, nstrings, &sc))
            return 0;
        out->kind = sc.kind;
        switch (sc.kind) {
        case TKT_TIR_KNUMBER: out->u.num = sc.u.num; break;
        case TKT_TIR_KINTEGER: out->u.i64 = sc.u.i64; break;
        case TKT_TIR_KVECTOR: memcpy(out->u.vec, sc.u.vec, sizeof sc.u.vec); break;
        case TKT_TIR_KSTRING: out->u.str_idx = sc.u.str_idx; break;
        default: break;
        }
        return 1;
    }
}

/* ---- Opcode mapping & effect classification ---- */

static int map_bc_op(int bcop, uint16_t *tirop, uint8_t *flags)
{
    uint8_t f = 0;
    switch (bcop) {
    case TK_OP_NOP: *tirop = TKT_TIROP_NOP; break;
    case TK_OP_COPY: *tirop = TKT_TIROP_MOV; f = TKT_TIR_F_MAY_GC; break;
    case TK_OP_MOV: *tirop = TKT_TIROP_MOV; break;
    case TK_OP_KNIL: *tirop = TKT_TIROP_KNIL; break;
    case TK_OP_KBOOL: *tirop = TKT_TIROP_KBOOL; break;
    case TK_OP_KNUM: *tirop = TKT_TIROP_KNUM; break;
    case TK_OP_KCONST:
    case TK_OP_KCONSTX: *tirop = TKT_TIROP_KCONST; break;
    case TK_OP_UGET: *tirop = TKT_TIROP_UGET; break;
    case TK_OP_USET: *tirop = TKT_TIROP_USET; break;
    case TK_OP_UCLOSE: *tirop = TKT_TIROP_UCLOSE; break;
    case TK_OP_GGET: *tirop = TKT_TIROP_GGET; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_GSET: *tirop = TKT_TIROP_GSET; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_GPATH: *tirop = TKT_TIROP_GPATH; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_TNEW: *tirop = TKT_TIROP_TNEW; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_TCLONE: *tirop = TKT_TIROP_TCLONE; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_TCLONER: *tirop = TKT_TIROP_TCLONER; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_TOBJ: *tirop = TKT_TIROP_TOBJ; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_TGET: case TK_OP_TGETC: *tirop = TKT_TIROP_TGET; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_TSET: *tirop = TKT_TIROP_TSET; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_TGETN: case TK_OP_TGETNC: *tirop = TKT_TIROP_TGETN; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_TSETN: *tirop = TKT_TIROP_TSETN; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_TGETF: case TK_OP_TGETFC: *tirop = TKT_TIROP_TGETF; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_TSETF: *tirop = TKT_TIROP_TSETF; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_TFILL: *tirop = TKT_TIROP_TFILL; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_TSEAL: *tirop = TKT_TIROP_TSEAL; break;
    case TK_OP_SELF: *tirop = TKT_TIROP_SELF; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_BUILTIN: *tirop = TKT_TIROP_BUILTIN; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_CALL: *tirop = TKT_TIROP_CALL; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW | TKT_TIR_F_MAY_YIELD; break;
    case TK_OP_RET: *tirop = TKT_TIROP_RET; break;
    case TK_OP_VARARG: *tirop = TKT_TIROP_VARARG; f = TKT_TIR_F_MAY_THROW; break;
    case TK_OP_ADD: *tirop = TKT_TIROP_ADD; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_SUB: *tirop = TKT_TIROP_SUB; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_MUL: *tirop = TKT_TIROP_MUL; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_DIV: *tirop = TKT_TIROP_DIV; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_MOD: *tirop = TKT_TIROP_MOD; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_POW: *tirop = TKT_TIROP_POW; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_IDIV: *tirop = TKT_TIROP_IDIV; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_ADDK: *tirop = TKT_TIROP_ADDK; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_SUBK: *tirop = TKT_TIROP_SUBK; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_MULK: *tirop = TKT_TIROP_MULK; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_DIVK: *tirop = TKT_TIROP_DIVK; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_MODK: *tirop = TKT_TIROP_MODK; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_POWK: *tirop = TKT_TIROP_POWK; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_IDIVK: *tirop = TKT_TIROP_IDIVK; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_RSUBK: *tirop = TKT_TIROP_RSUBK; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_RDIVK: *tirop = TKT_TIROP_RDIVK; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_NEG: *tirop = TKT_TIROP_NEG; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_NOT: *tirop = TKT_TIROP_NOT; break;
    case TK_OP_LEN: *tirop = TKT_TIROP_LEN; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_CAT: *tirop = TKT_TIROP_CAT; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_ICAT: *tirop = TKT_TIROP_ICAT; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_ISTYPE: *tirop = TKT_TIROP_ISTYPE; break;
    case TK_OP_ISA: *tirop = TKT_TIROP_ISA; break;
    case TK_OP_UNWRAP: *tirop = TKT_TIROP_UNWRAP; f = TKT_TIR_F_MAY_THROW; break;
    case TK_OP_JMP: *tirop = TKT_TIROP_JMP; break;
    case TK_OP_LOOP: *tirop = TKT_TIROP_LOOP; f = TKT_TIR_F_MAY_THROW | TKT_TIR_F_MAY_YIELD; break;
    case TK_OP_JT: *tirop = TKT_TIROP_JT; break;
    case TK_OP_JF: *tirop = TKT_TIROP_JF; break;
    case TK_OP_JNIL: *tirop = TKT_TIROP_JNIL; break;
    case TK_OP_JNNIL: *tirop = TKT_TIROP_JNNIL; break;
    case TK_OP_JEQ: *tirop = TKT_TIROP_JEQ; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_JNE: *tirop = TKT_TIROP_JNE; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_JLT: *tirop = TKT_TIROP_JLT; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_JLE: *tirop = TKT_TIROP_JLE; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_JNLT: *tirop = TKT_TIROP_JNLT; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_JNLE: *tirop = TKT_TIROP_JNLE; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_JEQK: *tirop = TKT_TIROP_JEQK; break;
    case TK_OP_JNEK: *tirop = TKT_TIROP_JNEK; break;
    case TK_OP_JTABLE: *tirop = TKT_TIROP_JTABLE; break;
    case TK_OP_NFORPREP: *tirop = TKT_TIROP_NFORPREP; f = TKT_TIR_F_MAY_THROW; break;
    case TK_OP_NFORLOOP: *tirop = TKT_TIROP_NFORLOOP; f = TKT_TIR_F_MAY_THROW | TKT_TIR_F_MAY_YIELD; break;
    case TK_OP_RFORPREP: *tirop = TKT_TIROP_RFORPREP; f = TKT_TIR_F_MAY_THROW; break;
    case TK_OP_RFORLOOP: *tirop = TKT_TIROP_RFORLOOP; f = TKT_TIR_F_MAY_THROW | TKT_TIR_F_MAY_YIELD; break;
    case TK_OP_RFORLOOPX: *tirop = TKT_TIROP_RFORLOOPX; f = TKT_TIR_F_MAY_THROW | TKT_TIR_F_MAY_YIELD; break;
    case TK_OP_AFORPREP: *tirop = TKT_TIROP_AFORPREP; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_AFORLOOP: *tirop = TKT_TIROP_AFORLOOP; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW | TKT_TIR_F_MAY_YIELD; break;
    case TK_OP_GFORPREP: *tirop = TKT_TIROP_GFORPREP; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_GFORLOOP: *tirop = TKT_TIROP_GFORLOOP; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW | TKT_TIR_F_MAY_YIELD; break;
    case TK_OP_CLOSURE: *tirop = TKT_TIROP_CLOSURE; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_TRY: *tirop = TKT_TIROP_TRY; break;
    case TK_OP_ENDTRY: *tirop = TKT_TIROP_ENDTRY; break;
    case TK_OP_THROW: *tirop = TKT_TIROP_THROW; f = TKT_TIR_F_MAY_THROW; break;
    case TK_OP_VARPACK: *tirop = TKT_TIROP_VARPACK; f = TKT_TIR_F_MAY_GC | TKT_TIR_F_MAY_THROW; break;
    case TK_OP_COVERAGE: *tirop = TKT_TIROP_NOP; break;
    default:
        return 0;
    }
    *flags = f;
    return 1;
}

static int32_t for_off(int d)
{
    return (int32_t)((d - (d & 1)) / 2);
}

static int is_block_terminator(uint16_t op, uint8_t c)
{
    switch (op) {
    case TKT_TIROP_KBOOL:
        return c != 0;
    case TKT_TIROP_BUILTIN:
    case TKT_TIROP_RET:
    case TKT_TIROP_THROW:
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
    case TKT_TIROP_JTABLE:
    case TKT_TIROP_NFORPREP:
    case TKT_TIROP_NFORLOOP:
    case TKT_TIROP_RFORPREP:
    case TKT_TIROP_RFORLOOP:
    case TKT_TIROP_RFORLOOPX:
    case TKT_TIROP_AFORPREP:
    case TKT_TIROP_AFORLOOP:
    case TKT_TIROP_GFORPREP:
    case TKT_TIROP_GFORLOOP:
        return 1;
    default:
        return 0;
    }
}

static uint32_t find_call_label(const tkt_TirProto *p, uint32_t pc_after)
{
    uint32_t lo = 0, hi = p->ncall_labels;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (p->call_labels[mid].pc < pc_after)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo < p->ncall_labels && p->call_labels[lo].pc == pc_after)
        return lo;
    return TKT_TIR_NONE;
}

static int build_proto_cfg(tkt_TirProto *p, const uint32_t *code, uint32_t ncode,
                           const uint32_t *line_by_pc, char *err, size_t errcap)
{
    uint8_t *is_leader = (uint8_t *)calloc(ncode, 1);
    int32_t *pc_to_bb = (int32_t *)malloc((size_t)ncode * sizeof(int32_t));
    uint32_t *inst_pcs = (uint32_t *)malloc((size_t)ncode * sizeof(uint32_t));
    uint32_t pc = 0, ninst = 0, nbb = 0, i;
    if (!is_leader || !pc_to_bb || !inst_pcs) {
        free(is_leader);
        free(pc_to_bb);
        free(inst_pcs);
        seterr(err, errcap, "out of memory building TIR CFG");
        return 0;
    }
    for (i = 0; i < ncode; i++)
        pc_to_bb[i] = -1;

    /* Pass 1: find instruction starts and basic block leaders. */
    is_leader[0] = 1;
    while (pc < ncode) {
        uint32_t w0 = code[pc];
        int bcop = TK_OP(w0);
        uint32_t nw, next_pc;
        if (bcop < 0 || bcop >= TK_NOPCODES || bcop == TK_OP_BREAK) {
            seterr(err, errcap, "invalid bytecode opcode %d at pc %u", bcop, (unsigned)pc);
            goto fail;
        }
        nw = bc_words[bcop];
        if (pc + nw > ncode) {
            seterr(err, errcap, "truncated 2-word instruction at pc %u", (unsigned)pc);
            goto fail;
        }
        inst_pcs[ninst++] = pc;
        next_pc = pc + nw;

        switch (bcop) {
        case TK_OP_KBOOL:
            if (TK_C(w0) != 0) {
                uint32_t t = next_pc + (uint32_t)TK_C(w0);
                if (t >= ncode) { seterr(err, errcap, "KBOOL skip out of range"); goto fail; }
                is_leader[t] = 1;
                if (next_pc < ncode) is_leader[next_pc] = 1;
            }
            break;
        case TK_OP_BUILTIN: {
            uint32_t skip = next_pc + 1;
            if (skip >= ncode) { seterr(err, errcap, "BUILTIN skip out of range"); goto fail; }
            is_leader[next_pc] = 1;
            is_leader[skip] = 1;
            break;
        }
        case TK_OP_JMP:
        case TK_OP_LOOP: {
            int64_t t = (int64_t)next_pc + (int64_t)TK_E(w0);
            if (t < 0 || t >= (int64_t)ncode) { seterr(err, errcap, "JMP/LOOP target out of range"); goto fail; }
            is_leader[(uint32_t)t] = 1;
            if (next_pc < ncode) is_leader[next_pc] = 1;
            break;
        }
        case TK_OP_JT:
        case TK_OP_JF:
        case TK_OP_JNIL:
        case TK_OP_JNNIL:
        case TK_OP_RFORLOOP:
        case TK_OP_RFORLOOPX:
        case TK_OP_GFORPREP:
        case TK_OP_GFORLOOP: {
            int64_t t = (int64_t)next_pc + (int64_t)TK_SD(w0);
            if (t < 0 || t >= (int64_t)ncode) { seterr(err, errcap, "branch target out of range"); goto fail; }
            is_leader[(uint32_t)t] = 1;
            if (next_pc < ncode) is_leader[next_pc] = 1;
            break;
        }
        case TK_OP_TRY: {
            int64_t t = (int64_t)next_pc + (int64_t)TK_SD(w0);
            if (t < 0 || t >= (int64_t)ncode) { seterr(err, errcap, "TRY handler out of range"); goto fail; }
            is_leader[(uint32_t)t] = 1;
            /* Start a new block right after TRY so handler_bb is uniform per block. */
            if (next_pc < ncode) is_leader[next_pc] = 1;
            break;
        }
        case TK_OP_ENDTRY:
            if (next_pc < ncode) is_leader[next_pc] = 1;
            break;
        case TK_OP_JEQ:
        case TK_OP_JNE:
        case TK_OP_JLT:
        case TK_OP_JLE:
        case TK_OP_JNLT:
        case TK_OP_JNLE: {
            int64_t t = (int64_t)next_pc + (int64_t)(int32_t)code[pc + 1];
            if (t < 0 || t >= (int64_t)ncode) { seterr(err, errcap, "compare-branch target out of range"); goto fail; }
            is_leader[(uint32_t)t] = 1;
            if (next_pc < ncode) is_leader[next_pc] = 1;
            break;
        }
        case TK_OP_JEQK:
        case TK_OP_JNEK: {
            int64_t t = (int64_t)next_pc + (int64_t)TK_KOFF(code[pc + 1]);
            if (t < 0 || t >= (int64_t)ncode) { seterr(err, errcap, "JEQK/JNEK target out of range"); goto fail; }
            is_leader[(uint32_t)t] = 1;
            if (next_pc < ncode) is_leader[next_pc] = 1;
            break;
        }
        case TK_OP_NFORPREP:
        case TK_OP_NFORLOOP:
        case TK_OP_RFORPREP:
        case TK_OP_AFORPREP:
        case TK_OP_AFORLOOP: {
            int64_t t = (int64_t)next_pc + (int64_t)for_off(TK_SD(w0));
            if (t < 0 || t >= (int64_t)ncode) { seterr(err, errcap, "FOR target out of range"); goto fail; }
            is_leader[(uint32_t)t] = 1;
            if (next_pc < ncode) is_leader[next_pc] = 1;
            break;
        }
        case TK_OP_JTABLE: {
            uint32_t kd = (uint32_t)TK_D(w0), j;
            if (kd >= p->nconsts || p->consts[kd].kind != TKT_TIR_KJUMPS) {
                seterr(err, errcap, "JTABLE constant %u invalid", (unsigned)kd);
                goto fail;
            }
            for (j = 0; j < p->consts[kd].u.jumps.nentries; j++) {
                int64_t t = (int64_t)next_pc + (int64_t)p->consts[kd].u.jumps.entries[j].raw_off;
                if (t < 0 || t >= (int64_t)ncode) { seterr(err, errcap, "JTABLE entry target out of range"); goto fail; }
                is_leader[(uint32_t)t] = 1;
            }
            if (next_pc < ncode) is_leader[next_pc] = 1;
            break;
        }
        case TK_OP_RET:
        case TK_OP_THROW:
            if (next_pc < ncode) is_leader[next_pc] = 1;
            break;
        default:
            break;
        }
        pc = next_pc;
    }

    /* Assign basic block IDs to leaders. */
    for (i = 0; i < ninst; i++) {
        uint32_t ipc = inst_pcs[i];
        if (is_leader[ipc])
            pc_to_bb[ipc] = (int32_t)(nbb++);
    }
    if (nbb == 0) {
        seterr(err, errcap, "empty prototype");
        goto fail;
    }

    p->insts = (tkt_TirInst *)calloc(ninst, sizeof(tkt_TirInst));
    p->blocks = (tkt_TirBlock *)calloc(nbb, sizeof(tkt_TirBlock));
    if (!p->insts || !p->blocks) {
        seterr(err, errcap, "out of memory allocating TIR instructions/blocks");
        goto fail;
    }
    p->ninsts = ninst;
    p->nblocks = nbb;

    /* Pass 2: materialize TIR instructions and basic block boundaries. */
    {
        uint32_t cur_bb = 0;
        for (i = 0; i < ninst; i++) {
            uint32_t ipc = inst_pcs[i];
            uint32_t w0 = code[ipc];
            int bcop = TK_OP(w0);
            uint32_t nw = bc_words[bcop];
            uint32_t next_pc = ipc + nw;
            uint32_t w1 = nw == 2 ? code[ipc + 1] : 0;
            tkt_TirInst *ti = &p->insts[i];

            if (is_leader[ipc]) {
                cur_bb = (uint32_t)pc_to_bb[ipc];
                p->blocks[cur_bb].id = cur_bb;
                p->blocks[cur_bb].start_pc = ipc;
                p->blocks[cur_bb].first_inst = i;
                p->blocks[cur_bb].ninsts = 0;
                p->blocks[cur_bb].succ0 = -1;
                p->blocks[cur_bb].succ1 = -1;
                p->blocks[cur_bb].handler_bb = -1;
            }
            p->blocks[cur_bb].ninsts++;

            if (!map_bc_op(bcop, &ti->op, &ti->flags)) {
                seterr(err, errcap, "unhandled opcode %d", bcop);
                goto fail;
            }
            ti->ty = TKT_TIR_ANY;
            ti->a = (uint8_t)TK_A(w0);
            ti->b = (uint8_t)TK_B(w0);
            ti->c = (uint8_t)TK_C(w0);
            ti->math_op = TKT_MATH_NONE;
            ti->pc = ipc;
            ti->line = line_by_pc ? line_by_pc[ipc] : 0;
            ti->extra = TKT_TIR_NONE;
            ti->direct_proto = -1;
            ti->extern_id = -1;
            ti->struct_id = -1;
            ti->field_idx = -1;
            ti->packed_op = TKT_PACKED_NONE;
            ti->struct_is_ptr = 0;
            ti->copy = bcop == TK_OP_COPY || bcop == TK_OP_TGETC || bcop == TK_OP_TGETNC || bcop == TK_OP_TGETFC;
            ti->copy_kind = TKT_TIR_COPY_DYN;
            ti->copy_sid = -1;

            switch (bcop) {
            case TK_OP_KNUM:
                ti->imm = TK_SD(w0);
                break;
            case TK_OP_KCONST:
            case TK_OP_GPATH:
            case TK_OP_TCLONE:
            case TK_OP_TCLONER:
            case TK_OP_CLOSURE:
                ti->imm = TK_D(w0);
                break;
            case TK_OP_KCONSTX:
                ti->imm = (int32_t)w1;
                break;
            case TK_OP_TNEW:
            case TK_OP_TOBJ:
            case TK_OP_TFILL:
                ti->imm = (int32_t)w1;
                break;
            case TK_OP_GGET:
            case TK_OP_GSET:
            case TK_OP_TGETF:
            case TK_OP_TGETFC:
            case TK_OP_TSETF:
            case TK_OP_SELF:
                ti->imm = TK_KEY(w1);
                ti->extra = p->ncaches++;
                break;
            case TK_OP_BUILTIN:
                ti->extra = w1;
                ti->imm = pc_to_bb[next_pc + 1];
                break;
            case TK_OP_CALL:
                ti->extra = find_call_label(p, next_pc);
                break;
            case TK_OP_KBOOL:
                ti->imm = (ti->c != 0) ? pc_to_bb[next_pc + (uint32_t)ti->c] : -1;
                break;
            case TK_OP_JMP:
            case TK_OP_LOOP:
                ti->imm = pc_to_bb[(uint32_t)((int64_t)next_pc + (int64_t)TK_E(w0))];
                break;
            case TK_OP_JT:
            case TK_OP_JF:
            case TK_OP_JNIL:
            case TK_OP_JNNIL:
            case TK_OP_RFORLOOP:
            case TK_OP_RFORLOOPX:
            case TK_OP_GFORPREP:
            case TK_OP_GFORLOOP:
                ti->imm = pc_to_bb[(uint32_t)((int64_t)next_pc + (int64_t)TK_SD(w0))];
                break;
            case TK_OP_TRY:
                ti->imm = pc_to_bb[(uint32_t)((int64_t)next_pc + (int64_t)TK_SD(w0))];
                p->has_try = 1;
                break;
            case TK_OP_JEQ:
            case TK_OP_JNE:
            case TK_OP_JLT:
            case TK_OP_JLE:
            case TK_OP_JNLT:
            case TK_OP_JNLE:
                ti->imm = pc_to_bb[(uint32_t)((int64_t)next_pc + (int64_t)(int32_t)w1)];
                break;
            case TK_OP_JEQK:
            case TK_OP_JNEK:
                ti->extra = (uint32_t)TK_KEY(w1);
                ti->imm = pc_to_bb[(uint32_t)((int64_t)next_pc + (int64_t)TK_KOFF(w1))];
                break;
            case TK_OP_NFORPREP:
            case TK_OP_NFORLOOP:
            case TK_OP_RFORPREP:
            case TK_OP_AFORPREP:
            case TK_OP_AFORLOOP: {
                int d = TK_SD(w0);
                ti->extra = (uint32_t)(d & 1); /* exclusive / enumerated flag */
                ti->imm = pc_to_bb[(uint32_t)((int64_t)next_pc + (int64_t)for_off(d))];
                break;
            }
            case TK_OP_JTABLE: {
                uint32_t kd = (uint32_t)TK_D(w0), j;
                ti->imm = (int32_t)kd;
                for (j = 0; j < p->consts[kd].u.jumps.nentries; j++) {
                    uint32_t tpc = (uint32_t)((int64_t)next_pc + (int64_t)p->consts[kd].u.jumps.entries[j].raw_off);
                    p->consts[kd].u.jumps.entries[j].target_bb = (uint32_t)pc_to_bb[tpc];
                }
                break;
            }
            default:
                break;
            }
            if (ti->op != TKT_TIROP_TRY && ti->op != TKT_TIROP_ENDTRY &&
                is_block_terminator(ti->op, ti->c) && ti->imm < 0 &&
                ti->op != TKT_TIROP_RET && ti->op != TKT_TIROP_THROW && ti->op != TKT_TIROP_JTABLE) {
                seterr(err, errcap, "unresolved target block for %s at pc %u", tkt_tir_opname(ti->op), (unsigned)ipc);
                goto fail;
            }
        }
    }

    /* Pass 3: wire block successors. */
    for (i = 0; i < nbb; i++) {
        tkt_TirBlock *b = &p->blocks[i];
        const tkt_TirInst *last = &p->insts[b->first_inst + b->ninsts - 1];
        int32_t fall = (i + 1 < nbb) ? (int32_t)(i + 1) : -1;
        switch (last->op) {
        case TKT_TIROP_RET:
        case TKT_TIROP_THROW:
            b->succ0 = -1;
            b->succ1 = -1;
            break;
        case TKT_TIROP_JMP:
        case TKT_TIROP_LOOP:
        case TKT_TIROP_AFORPREP:
        case TKT_TIROP_GFORPREP:
            b->succ0 = last->imm;
            b->succ1 = -1;
            break;
        case TKT_TIROP_KBOOL:
            if (last->c != 0) {
                b->succ0 = last->imm;
                b->succ1 = -1;
            } else {
                b->succ0 = fall;
                b->succ1 = -1;
            }
            break;
        case TKT_TIROP_BUILTIN:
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
        case TKT_TIROP_NFORPREP:
        case TKT_TIROP_NFORLOOP:
        case TKT_TIROP_RFORPREP:
        case TKT_TIROP_RFORLOOP:
        case TKT_TIROP_RFORLOOPX:
        case TKT_TIROP_AFORLOOP:
        case TKT_TIROP_GFORLOOP:
            b->succ0 = fall;
            b->succ1 = last->imm;
            break;
        case TKT_TIROP_JTABLE:
            b->succ0 = fall;
            b->succ1 = -1;
            break;
        default:
            b->succ0 = fall;
            b->succ1 = -1;
            break;
        }
    }

    free(is_leader);
    free(pc_to_bb);
    free(inst_pcs);
    return 1;

fail:
    free(is_leader);
    free(pc_to_bb);
    free(inst_pcs);
    return 0;
}

/* ---- Top-level chunk decoder ---- */

void tkt_tir_freefield(char *name, tkt_TirDefault *defs, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        free(defs[i].path);
    free(defs);
    free(name);
}

void tkt_tir_free(tkt_TirModule *m)
{
    uint32_t i, j;
    if (!m)
        return;
    free(m->chunkname);
    for (i = 0; i < m->nstrings; i++)
        free(m->strings[i].data);
    free(m->strings);
    for (i = 0; i < m->nprotos; i++) {
        tkt_TirProto *p = &m->protos[i];
        free(p->upvals);
        for (j = 0; j < p->nconsts; j++) {
            if (p->consts[j].kind == TKT_TIR_KTEMPLATE)
                free(p->consts[j].u.tmpl.fields);
            else if (p->consts[j].kind == TKT_TIR_KJUMPS)
                free(p->consts[j].u.jumps.entries);
        }
        free(p->consts);
        free(p->children);
        for (j = 0; j < p->ncall_labels; j++)
            free(p->call_labels[j].labels);
        free(p->call_labels);
        free(p->insts);
        free(p->blocks);
        free(p->loops);
        free(p->inst_bce);
    }
    free(m->protos);
    for (i = 0; i < m->nexterns; i++) {
        free(m->externs[i].module_name);
        free(m->externs[i].member_name);
        free(m->externs[i].c_symbol);
    }
    free(m->externs);
    for (i = 0; i < m->nstructs; i++) {
        free(m->structs[i].name);
        for (j = 0; j < m->structs[i].nfields; j++)
            tkt_tir_freefield(m->structs[i].fields[j].name, m->structs[i].fields[j].defs,
                              m->structs[i].fields[j].ndefs);
        free(m->structs[i].fields);
        for (j = 0; j < m->structs[i].nmethods; j++)
            free(m->structs[i].method_names[j]);
        free(m->structs[i].method_names);
        free(m->structs[i].method_protos);
    }
    free(m->structs);
    free(m->arr_hints);
    free(m);
}

int tkt_tir_decode(const char *chunkname, const char *bc, size_t size,
                   tkt_TirModule **out, char *err, size_t errcap)
{
    TirRd r;
    tkt_TirModule *m = NULL;
    uint32_t i, j;
    uint8_t ver, flags;

    *out = NULL;
    if (!bc || size < 6) {
        seterr(err, errcap, "bytecode chunk too short");
        return 0;
    }
    if (bc[0] != TORK_BC_MAGIC0 || bc[1] != TORK_BC_MAGIC1 ||
        bc[2] != TORK_BC_MAGIC2 || bc[3] != TORK_BC_MAGIC3) {
        seterr(err, errcap, "invalid bytecode magic");
        return 0;
    }
    r.p = (const uint8_t *)bc + 4;
    r.end = (const uint8_t *)bc + size;
    r.err = 0;
    ver = rd_u8(&r);
    flags = rd_u8(&r);
    if (r.err || ver != TK_BCVERSION) {
        seterr(err, errcap, "unsupported bytecode version %u", (unsigned)ver);
        return 0;
    }
    if (flags & (TK_BF_ENCRYPTED | TK_BF_PROFILED)) {
        seterr(err, errcap, "TIR decode requires unencrypted canonical bytecode");
        return 0;
    }

    m = (tkt_TirModule *)calloc(1, sizeof(tkt_TirModule));
    if (!m) {
        seterr(err, errcap, "out of memory");
        return 0;
    }
    m->bc_flags = flags;
    if (chunkname) {
        size_t clen = strlen(chunkname);
        m->chunkname = (char *)malloc(clen + 1);
        if (!m->chunkname) { seterr(err, errcap, "out of memory"); goto fail; }
        memcpy(m->chunkname, chunkname, clen + 1);
    }

    /* String pool */
    m->nstrings = rd_varint(&r);
    if (r.err || m->nstrings > size) {
        seterr(err, errcap, "invalid string count");
        goto fail;
    }
    if (m->nstrings > 0) {
        m->strings = (tkt_TirString *)calloc(m->nstrings, sizeof(tkt_TirString));
        if (!m->strings) { seterr(err, errcap, "out of memory"); goto fail; }
    }
    for (i = 0; i < m->nstrings; i++) {
        uint32_t slen = rd_varint(&r);
        if (r.err || (size_t)(r.end - r.p) < slen) {
            seterr(err, errcap, "truncated string %u", (unsigned)i);
            goto fail;
        }
        m->strings[i].data = (char *)malloc((size_t)slen + 1);
        if (!m->strings[i].data) { seterr(err, errcap, "out of memory"); goto fail; }
        if (slen)
            memcpy(m->strings[i].data, r.p, slen);
        m->strings[i].data[slen] = '\0';
        m->strings[i].len = slen;
        r.p += slen;
    }

    /* Prototypes */
    m->nprotos = rd_varint(&r);
    if (r.err || m->nprotos == 0 || m->nprotos > size) {
        seterr(err, errcap, "invalid prototype count");
        goto fail;
    }
    m->protos = (tkt_TirProto *)calloc(m->nprotos, sizeof(tkt_TirProto));
    if (!m->protos) { seterr(err, errcap, "out of memory"); goto fail; }

    for (i = 0; i < m->nprotos; i++) {
        tkt_TirProto *p = &m->protos[i];
        uint32_t ncode, nlineinfo;
        uint32_t *code = NULL;
        uint32_t *line_by_pc = NULL;
        const uint8_t *lp, *lend;

        p->id = i;
        p->maxregs = rd_u8(&r);
        p->nparams = rd_u8(&r);
        p->flags = rd_u8(&r);
        p->nupvals = rd_u8(&r);
        if (r.err || p->nparams > p->maxregs) {
            seterr(err, errcap, "invalid prototype header");
            goto fail;
        }
        if (p->nupvals > 0) {
            p->upvals = (tkt_TirUpval *)calloc(p->nupvals, sizeof(tkt_TirUpval));
            if (!p->upvals) { seterr(err, errcap, "out of memory"); goto fail; }
            for (j = 0; j < p->nupvals; j++) {
                p->upvals[j].kind = rd_u8(&r);
                p->upvals[j].idx = rd_u8(&r);
            }
            if (r.err) { seterr(err, errcap, "truncated upvalues"); goto fail; }
        }

        ncode = rd_varint(&r);
        if (r.err || ncode == 0 || ncode > (uint32_t)(r.end - r.p) / 4u) {
            seterr(err, errcap, "invalid code length");
            goto fail;
        }
        code = (uint32_t *)malloc((size_t)ncode * sizeof(uint32_t));
        if (!code) { seterr(err, errcap, "out of memory"); goto fail; }
        for (j = 0; j < ncode; j++)
            code[j] = rd_u32(&r);

        p->nconsts = rd_varint(&r);
        if (r.err || p->nconsts > (uint32_t)(r.end - r.p)) {
            free(code);
            seterr(err, errcap, "invalid constant count");
            goto fail;
        }
        if (p->nconsts > 0) {
            p->consts = (tkt_TirConst *)calloc(p->nconsts, sizeof(tkt_TirConst));
            if (!p->consts) { free(code); seterr(err, errcap, "out of memory"); goto fail; }
        }
        for (j = 0; j < p->nconsts; j++) {
            if (!read_const(&r, m->nstrings, &p->consts[j])) {
                free(code);
                seterr(err, errcap, "malformed constant %u", (unsigned)j);
                goto fail;
            }
        }

        p->nchildren = rd_varint(&r);
        if (r.err || p->nchildren > i) {
            free(code);
            seterr(err, errcap, "invalid child count");
            goto fail;
        }
        if (p->nchildren > 0) {
            p->children = (uint32_t *)calloc(p->nchildren, sizeof(uint32_t));
            if (!p->children) { free(code); seterr(err, errcap, "out of memory"); goto fail; }
        }
        for (j = 0; j < p->nchildren; j++) {
            uint32_t cid = rd_varint(&r);
            if (r.err || cid >= i) {
                free(code);
                seterr(err, errcap, "invalid child prototype index");
                goto fail;
            }
            p->children[j] = cid;
        }

        if (p->flags & TKT_TIR_PF_LABELS) {
            uint32_t nsites = rd_varint(&r), s, acc_pc = 0;
            if (r.err || nsites > ncode) {
                free(code);
                seterr(err, errcap, "invalid call-label table");
                goto fail;
            }
            p->ncall_labels = nsites;
            if (nsites > 0) {
                p->call_labels = (tkt_TirCallLabel *)calloc(nsites, sizeof(tkt_TirCallLabel));
                if (!p->call_labels) { free(code); seterr(err, errcap, "out of memory"); goto fail; }
            }
            for (s = 0; s < nsites; s++) {
                uint32_t d = rd_varint(&r), v = rd_varint(&r), mcnt = v >> 1;
                if (r.err || d == 0 || d > ncode - acc_pc || mcnt > 255) {
                    free(code);
                    seterr(err, errcap, "malformed call-label site");
                    goto fail;
                }
                acc_pc += d;
                p->call_labels[s].pc = acc_pc;
                p->call_labels[s].has_recv = (uint8_t)(v & 1u);
                p->call_labels[s].nlabels = (uint8_t)mcnt;
                if (mcnt > 0) {
                    p->call_labels[s].labels = (uint32_t *)calloc(mcnt, sizeof(uint32_t));
                    if (!p->call_labels[s].labels) { free(code); seterr(err, errcap, "out of memory"); goto fail; }
                    for (j = 0; j < mcnt; j++) {
                        uint32_t lidx = rd_varint(&r);
                        if (r.err || lidx > m->nstrings) {
                            free(code);
                            seterr(err, errcap, "call-label string out of range");
                            goto fail;
                        }
                        p->call_labels[s].labels[j] = lidx;
                    }
                }
            }
        }

        p->name_str = rd_varint(&r);
        p->linedefined = rd_varint(&r);
        nlineinfo = rd_varint(&r);
        if (r.err || p->name_str > m->nstrings || (size_t)(r.end - r.p) < nlineinfo) {
            free(code);
            seterr(err, errcap, "truncated debug header");
            goto fail;
        }
        lp = r.p;
        lend = r.p + nlineinfo;
        r.p += nlineinfo;
        if (p->flags & TKT_TIR_PF_DEBUG) {
            uint32_t nloc = rd_varint(&r), nup;
            for (j = 0; j < 4u * nloc && !r.err; j++)
                (void)rd_varint(&r);
            nup = rd_varint(&r);
            for (j = 0; j < nup && !r.err; j++)
                (void)rd_varint(&r);
            if (r.err) {
                free(code);
                seterr(err, errcap, "truncated local debug block");
                goto fail;
            }
        }

        /* Decode line table per bytecode pc. */
        if (nlineinfo > 0) {
            uint32_t pc = 0, cur = p->linedefined;
            line_by_pc = (uint32_t *)calloc(ncode, sizeof(uint32_t));
            if (!line_by_pc) { free(code); seterr(err, errcap, "out of memory"); goto fail; }
            while (pc < ncode && lp < lend) {
                uint32_t z = *lp++;
                int bcop = TK_OP(code[pc]);
                if (z == 0xFFu) {
                    uint32_t v = 0;
                    int sh = 0;
                    for (;;) {
                        uint8_t b;
                        if (lp >= lend || sh > 28) {
                            free(code);
                            free(line_by_pc);
                            seterr(err, errcap, "malformed line delta");
                            goto fail;
                        }
                        b = *lp++;
                        v |= (uint32_t)(b & 0x7Fu) << sh;
                        if (!(b & 0x80u))
                            break;
                        sh += 7;
                    }
                    z = v;
                }
                cur = (uint32_t)((int32_t)cur + (int32_t)((z >> 1) ^ (0u - (z & 1u))));
                line_by_pc[pc] = cur;
                pc += (bcop >= 0 && bcop < TK_NOPCODES) ? bc_words[bcop] : 1u;
            }
        }

        if (!build_proto_cfg(p, code, ncode, line_by_pc, err, errcap)) {
            free(code);
            free(line_by_pc);
            goto fail;
        }
        free(code);
        free(line_by_pc);

        /* Record whether this proto is a canonical class constructor (starts with TOBJ b==0). */
        p->ctor_tmpl_k = -1;
        p->owner_struct = -1;
        p->ret_struct = -1;
        for (j = 0; j < 16; j++) p->param_struct[j] = -1;
        for (j = 0; j < 256; j++) {
            p->reg_struct[j] = -1;
            p->reg_ptr_struct[j] = -1;
            p->reg_val_struct[j] = -1;
            p->reg_pa_struct[j] = -1;
        }
        if (p->ninsts > 0 && p->insts[0].op == TKT_TIROP_TOBJ && p->insts[0].b == 0)
            p->ctor_tmpl_k = p->insts[0].imm;

        /* Record whether any child prototype captures a local slot by reference. */
        for (j = 0; j < p->nchildren; j++) {
            const tkt_TirProto *ch = &m->protos[p->children[j]];
            uint32_t u;
            for (u = 0; u < ch->nupvals; u++) {
                if (ch->upvals[u].kind == TKT_TIR_UPREF) {
                    p->uses_open_uv = 1;
                    break;
                }
            }
        }
    }

    m->main_proto = rd_varint(&r);
    if (r.err || m->main_proto >= m->nprotos) {
        seterr(err, errcap, "invalid main prototype index");
        goto fail;
    }

    *out = m;
    return 1;

fail:
    tkt_tir_free(m);
    return 0;
}

/* ---- Human-readable TIR dumper (`tork disasm --tir`) ---- */

static void wrf(tkt_Write out, void *ud, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > 0)
        out(ud, buf, (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1);
}

static const char *tir_tyname(uint8_t ty)
{
    switch (ty) {
    case TKT_TIR_NIL:    return "Nil";
    case TKT_TIR_BOOL:   return "Bool";
    case TKT_TIR_DOUBLE: return "Double";
    case TKT_TIR_INT:    return "Int";
    case TKT_TIR_VECTOR: return "Vector";
    case TKT_TIR_STRING: return "String";
    case TKT_TIR_TABLE:        return "Table";
    case TKT_TIR_STRUCT:       return "Struct";
    case TKT_TIR_PACKED_ARRAY: return "PackedArray";
    default:                   return "Any";
    }
}

void tkt_tir_dump(const tkt_TirModule *m, tkt_Write out, void *ud)
{
    uint32_t pi, bi, ii;
    wrf(out, ud, "; TIR module %s (protos=%u main=%u strings=%u externs=%u structs=%u)\n",
        m->chunkname ? m->chunkname : "<anon>",
        (unsigned)m->nprotos, (unsigned)m->main_proto, (unsigned)m->nstrings,
        (unsigned)m->nexterns, (unsigned)m->nstructs);
    for (pi = 0; pi < m->nstructs; pi++) {
        const tkt_TirStruct *st = &m->structs[pi];
        wrf(out, ud, "; struct #%u %s (%s%s size=%u align=%u fields=%u)\n",
            (unsigned)pi, st->name ? st->name : "?",
            st->is_value ? "value-struct" : "class",
            st->is_leaf ? " leaf" : "",
            (unsigned)st->c_size, (unsigned)st->c_align, (unsigned)st->nfields);
    }
    for (pi = 0; pi < m->nprotos; pi++) {
        const tkt_TirProto *p = &m->protos[pi];
        const char *nm = p->name_str ? m->strings[p->name_str - 1].data : "<chunk>";
        wrf(out, ud, "\nproto #%u %s (params=%u regs=%u upvals=%u blocks=%u caches=%u%s%s%s%s%s%s%s%s)\n",
            (unsigned)p->id, nm, (unsigned)p->nparams, (unsigned)p->maxregs,
            (unsigned)p->nupvals, (unsigned)p->nblocks, (unsigned)p->ncaches,
            (p->flags & TKT_TIR_PF_VARARG) ? " vararg" : "",
            p->may_yield ? " yieldable" : "",
            p->has_try ? " has-try" : "",
            p->is_pure ? " pure" : "",
            p->is_bounded ? " bounded" : "",
            p->forbid_alloc ? " forbid-alloc" : "",
            p->has_fast_abi ? " fast-abi" : "",
            p->is_inline_leaf ? " inline-leaf" : "");
        for (bi = 0; bi < p->nblocks; bi++) {
            const tkt_TirBlock *b = &p->blocks[bi];
            wrf(out, ud, "  bb%u: ; pc=%u succ=(%d,%d)",
                (unsigned)b->id, (unsigned)b->start_pc, (int)b->succ0, (int)b->succ1);
            if (b->handler_bb >= 0)
                wrf(out, ud, " try=bb%d(r%u)", (int)b->handler_bb, (unsigned)b->try_reg);
            wrf(out, ud, "\n");
            for (ii = 0; ii < b->ninsts; ii++) {
                const tkt_TirInst *in = &p->insts[b->first_inst + ii];
                wrf(out, ud, "    %4u: %-10s a=%-3u b=%-3u c=%-3u imm=%-5d",
                    (unsigned)in->pc, tkt_tir_opname(in->op),
                    (unsigned)in->a, (unsigned)in->b, (unsigned)in->c, (int)in->imm);
                if (in->ty != TKT_TIR_ANY)
                    wrf(out, ud, " :%s", tir_tyname(in->ty));
                if (in->extra != TKT_TIR_NONE)
                    wrf(out, ud, " extra=%u", (unsigned)in->extra);
                if (in->direct_proto >= 0)
                    wrf(out, ud, " direct=p%d", (int)in->direct_proto);
                if (in->extern_id >= 0 && (uint32_t)in->extern_id < m->nexterns)
                    wrf(out, ud, " extern=%s", m->externs[in->extern_id].c_symbol);
                if (in->math_op != TKT_MATH_NONE)
                    wrf(out, ud, " math#%u", (unsigned)in->math_op);
                if (in->struct_id >= 0 && (uint32_t)in->struct_id < m->nstructs) {
                    const tkt_TirStruct *st = &m->structs[in->struct_id];
                    if (in->field_idx >= 0 && (uint32_t)in->field_idx < st->nfields)
                        wrf(out, ud, " struct=%s.%s", st->name, st->fields[in->field_idx].name);
                    else
                        wrf(out, ud, " struct=%s", st->name);
                }
                if (in->flags) {
                    wrf(out, ud, " [%s%s%s]",
                        (in->flags & TKT_TIR_F_MAY_GC) ? "G" : "",
                        (in->flags & TKT_TIR_F_MAY_THROW) ? "T" : "",
                        (in->flags & TKT_TIR_F_MAY_YIELD) ? "Y" : "");
                }
                if (in->yield_id)
                    wrf(out, ud, " yield#%u", (unsigned)in->yield_id);
                if (in->line)
                    wrf(out, ud, " ; L%u", (unsigned)in->line);
                wrf(out, ud, "\n");
            }
        }
    }
}
