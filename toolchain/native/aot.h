/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Tork AOT compiler internal interface (toolchain/native/).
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
    const char *cc;           /* C compiler override (--cc=cc|ftlc|/path; NULL = TORK_AOT_CC/CC/cc) */
    const char *emit_c;       /* non-NULL: emit C only into this directory */
    const char *emit_header;  /* non-NULL: emit self-contained C99/C11 host header to this path */
    const char *extern_header;/* non-NULL: #include and auto-bind C host functions from this header */
    const char *hybrid_targets[64]; /* target names marked `mode: .hybrid` in Package.tork */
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

/* Parsed C function prototype from `--extern-header` (extern_header.c). */
typedef struct AotExternDecl {
    char *c_symbol;
    char *module_name;        /* non-NULL when has_explicit_map != 0 */
    char *member_name;        /* non-NULL when has_explicit_map != 0 */
    uint8_t has_explicit_map; /* 1 if tagged with TORK_HOST / TORK_HOST_GLOBAL */
    uint8_t pass_state;       /* 1 if first C param is `tk_State *` */
    uint8_t nparams;          /* Tork-visible parameter count (excluding tk_State *) */
    uint8_t param_types[16];  /* tkt_TirTypeKind */
    uint8_t ret_type;         /* tkt_TirTypeKind */
    uint8_t nrets;            /* 0 = void, 1 = single */
} AotExternDecl;

int aot_scan_extern_header(const char *header_path, const char *chunkname,
                           AotExternDecl **out, uint32_t *nout);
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

/* Emits one portable C99 translation unit for m into out.
   mod_sym is the C identifier prefix (e.g. "tork_aot_mod_0").
   export_mod_alias: if non-NULL, also emits public C99 wrappers and `tork_<alias>_load`. */
int aot_emit_module_c99(const tkt_TirModule *m, const char *mod_sym,
                        int strip_lines, const char *extern_header,
                        int has_inlines_h, const char *export_mod_alias,
                        Buf *out);

/* Emits cross-module static inline leaf helpers (tork_inlines.h) for a set of modules. */
int aot_emit_inlines_h(const tkt_TirModule *const *mods, const char *const *syms,
                       uint32_t nmods, Buf *out);

/* Emits self-contained C99/C11 host header with _Static_assert struct layouts
   and direct typed C entrypoints for public functions (emit_header.c). */
int aot_emit_header_h(const tkt_TirModule *const *mods, const char *const *mod_syms,
                      const char *const *mod_aliases, uint32_t nmods,
                      const char *header_path, Buf *out);

/* Emits a standalone CLI/package entry harness C99 file into out. */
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

typedef struct AotPkgSpec {
    const AotPkgMod *mods;
    uint32_t nmods;
    const AotPkgHybridMod *hybrid_mods;
    uint32_t nhybrid_mods;
    const AotPkgLib *libs;
    uint32_t nlibs;
    const AotPkgAlias *aliases;
    uint32_t naliases;
    int entry_kind;        /* 'f'/'F' (file) or 'l' (library) */
    const char *entry_name;
    int is_single_file;    /* 1: single script (file require + script varargs) */
    int is_portable_c99;   /* 1: zero-POSIX entry harness (for portable-c99 c-project) */
    int is_release;        /* 1: locked release (omit loadString unless allow_modding) */
    int allow_modding;     /* 1: keep loadString when compiler is linked */
} AotPkgSpec;

int aot_emit_main_c99(const AotPkgSpec *spec, Buf *out);

/* Content-addressed SHA-256 shard object cache & parallel compiler (aot_cache.c). */
int aot_compile_shards_for_target(const char *root, const char *cdir,
                                  const char *const *cfiles, uint32_t ncfiles,
                                  const char *target_id, const char *cc,
                                  const char *sysroot, const char *kit_incdir,
                                  const char *target_cflags, const AotBuildOpt *opt,
                                  char **out_objs);
int aot_compile_and_link_cached(const char *root, const char *cdir,
                                const char *const *cfiles, uint32_t ncfiles,
                                const char *out_path, const AotBuildOpt *opt);
int aot_cache_clean(const char *cache_dir);

/* Driver entrypoints invoked by `tork build --aot`, `tork disasm --tir`, and `tork cache clean`. */
int aot_build_file(const char *file, const char *out, const AotBuildOpt *opt);
int aot_build_bundle(const char *product, const char *bundle, size_t bundle_len,
                     const char *out, const AotBuildOpt *opt);
int aot_disasm_tir_file(const char *file, int level, int no_specialize, const char *extern_header);
int cmd_cache(int argc, char **argv);

#endif
