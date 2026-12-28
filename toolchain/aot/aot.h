/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Tork AOT compiler internal interface (toolchain/aot/).
*/
#ifndef TORK_AOT_COMPILER_H
#define TORK_AOT_COMPILER_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "tkt_tir.h"
#include "../cli/cli.h"

typedef struct AotBuildOpt {
    int optimize;             /* 0, 1, or 2 */
    int strip;                /* omit debug line updates */
    int keep_c;               /* keep generated C directory after linking */
    int interrupts;           /* 1 = poll L->g->interruptreq on unbounded loops (default), 0 = off */
    int no_specialize;        /* 1 = disable type/effect specialization (emit uniform boxed code) */
    int kind_lib;             /* 0 = exe (default), 1 = static library archive (.a) without main() */
    int kind;                 /* TorkBuildKind (0 = auto) */
    int release;              /* 1 = locked --release (TORK_NO_COMPILER kit, zero .tkb) */
    int modding;              /* 1 = keep compiler + loadString in --release builds */
    int shards;               /* 0 = auto, >0 = explicit max parallel compile shards/jobs */
    int no_cache;             /* 1 = bypass content-addressed SHA-256 shard object cache */
    int report_alloc;         /* 1 = print AOT loop allocation, struct escape & large-copy remarks */
    const char *target;       /* canonical target ID (NULL = host default) */
    const char *backend;      /* AOT backend name (--backend=c|tork2c; NULL = default "c") */
    const char *cc;           /* C compiler override (--cc=cc|ftlc|/path; NULL = TORK_AOT_CC/CC/cc) */
    const char *emit_c;       /* non-NULL: emit C only into this directory */
    const char *emit_header;  /* non-NULL: emit self-contained C99/C11 host header to this path */
    const char *extern_header;/* non-NULL: #include and auto-bind C host functions from this header */
    const char *hybrid_targets[64]; /* target names marked `mode: .hybrid` in Package.tork, compiled to C in a release */
    int nhybrid_targets;
} AotBuildOpt;

/* Pure ISO C99 SHA-256 (aot_sha256.c). */
typedef struct AotSha256 {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t  buf[64];
    size_t   buflen;
} AotSha256;

void aot_sha256_init(AotSha256 *ctx);
void aot_sha256_update(AotSha256 *ctx, const void *data, size_t len);
void aot_sha256_final(AotSha256 *ctx, uint8_t out[32]);
void aot_sha256_hex(const uint8_t digest[32], char hex[65]);

/* Verifies a decoded TIR module and computes per-block static TRY handlers.
   Returns 1 on success, 0 on error with err filled. */
int aot_verify_module(tkt_TirModule *m, char *err, size_t errcap);

/* Verifies that no @forbid(Alloc) prototype retains any GC heap allocation.
   Returns 1 on success, 0 on error with err filled. */
int aot_verify_noalloc(const tkt_TirModule *m, char *err, size_t errcap);

/* Emits AOT allocation, struct escape, and large-struct loop copy remarks (--report=alloc). */
void aot_emit_alloc_report(const tkt_TirModule *m, FILE *out);

/* Analyzes suspend/yield sites on a verified TIR module and populates
   proto->may_yield, proto->nyield_sites, and inst->yield_id. */
void aot_analyze_coro(tkt_TirModule *m);

#define AOT_C_INT 90          /* C `int`: a number, unless types.tork says Bool */

/* Parsed C function prototype from `--extern-header` (extern_header.c). */
typedef struct AotExternDecl {
    char *c_symbol;
    char *module_name;        /* non-NULL when has_explicit_map != 0 */
    char *member_name;        /* non-NULL when has_explicit_map != 0 */
    uint8_t has_explicit_map; /* 1 if tagged with TORK_HOST / TORK_HOST_GLOBAL */
    uint8_t pass_state;       /* 1 if first C param is `tk_State *` */
    uint8_t nparams;          /* Tork-visible parameter count (excluding tk_State *) */
    uint8_t param_types[16];  /* tkt_TirTypeKind, or AOT_C_INT */
    uint8_t ret_type;         /* tkt_TirTypeKind, or AOT_C_INT */
    uint8_t nrets;            /* 0 = void, 1 = single */
} AotExternDecl;

/* The full path of a header, given as it is or relative to the folder of a
   source file. Returns 0 when there is no such file. */
int aot_find_extern_header(const char *path, const char *source, char *out, size_t cap);
int aot_scan_extern_header(const char *header_path, AotExternDecl **out, uint32_t *nout);
void aot_free_extern_decls(AotExternDecl *decls, uint32_t n);

/* Attaches read-only tkt_Checker type, effect, struct, and C-header host facts to m. */
void aot_attach_checker_facts(tkt_TirModule *m, const char *src, size_t len,
                              const char *chunkname, const char *extern_header);

/* CFG dataflow type inference, scalar unboxing, direct-call & host C-call resolution. */
void aot_specialize_module(tkt_TirModule *m, int interrupts_on);

/* Effect-driven yield/interrupt site pruning (optimistic fixed point). */
void aot_refine_effects(tkt_TirModule *m, int interrupts_on);

/* Natural loop analysis, invariant packed-array pointer hoisting & preheader BCE. */
void aot_analyze_loops(tkt_TirModule *m);

/* Whether in writes R(r). */
int aot_inst_writes_reg(const tkt_TirInst *in, uint8_t r);

/* Whether the key of the TSET at gidx, in the block that starts at first, is
   #array + 1. */
int aot_key_is_append(const tkt_TirProto *p, uint32_t first, uint32_t gidx);

/* Whether p can be tried with integers first (tir_intrec.c). */
int aot_int_recursion(const tkt_TirProto *p);

/* Packed arrays that may be resized, which moves their elements (tir_alias.c). */
#define AOT_MAXCHAIN 8
#define AOT_MAXPTRS 8

/* Whether struct `inner` is `outer` or stored inside it. */
int aot_struct_contains(const tkt_TirModule *m, int16_t outer, int16_t inner);
/* Whether `in` may move a struct `inner` that is stored in a packed array. */
int aot_inst_resizes_sid(const tkt_TirModule *m, const tkt_TirInst *in, int16_t inner);
/* Whether instruction gidx itself may resize the array in R(arr_r). */
int aot_inst_resizes_array(const tkt_TirProto *p, uint32_t gidx, uint8_t arr_r, int16_t arr_sid);
/* Updates what a call of each function may resize; returns whether that changed.
   `fresh` forgets the earlier answer. */
int aot_summarize_resizes(tkt_TirModule *m, int fresh);
/* The registers instruction `in` uses as struct pointers. */
int aot_ptr_operands(const tkt_TirInst *in, uint8_t regs[AOT_MAXPTRS]);
/* The instructions that made the element pointer R(r) used by instruction
   gidx, last first, when they can be repeated there; else 0. *resized: the
   array may have been resized since. */
int aot_ptr_chain(const tkt_TirModule *m, const tkt_TirProto *p, uint32_t gidx, uint8_t r,
                  uint32_t chain[AOT_MAXCHAIN], int *resized);

/* Package module metadata passed from shared AOT frontend to backends. */
typedef struct AotPkgMod {
    const char *name;      /* registered module name (without .tork) */
    const char *sym;       /* C symbol name of opener (tork_aot_mod_N) */
    int uses_exports;      /* 1 if TK_PF_EXPORTS is set */
} AotPkgMod;

typedef struct AotPkgLib {
    const char *name;
    const char **files;
    uint32_t nfiles;
} AotPkgLib;

typedef struct AotPkgAlias {
    const char *name;
    const char *path;
} AotPkgAlias;

typedef struct AotPkgHybridMod {
    const char *name;      /* registered module name (without .tork) */
    const char *disk_path; /* original relative source path for hot reload */
    const uint8_t *bc;     /* compiled bytecode fallback */
    size_t bc_len;
} AotPkgHybridMod;

int aot_cache_clean(const char *cache_dir);

/* Driver entrypoints invoked by `tork build --aot`, `tork disasm --tir`, and `tork cache clean`. */
int aot_build_file(const char *file, const char *out, const AotBuildOpt *opt);
int aot_build_bundle(const char *product, const char *bundle, size_t bundle_len,
                     const char *out, const AotBuildOpt *opt);
int aot_disasm_tir_file(const char *file, int level, int no_specialize, const char *extern_header);
int cmd_cache(int argc, char **argv);

#endif
