/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** tork2c — portable ISO C99 AOT backend (`--aot --backend=c` / `tork2c`).
*/
#ifndef TORK_AOT_TORK2C_H
#define TORK_AOT_TORK2C_H

#include "../../aot.h"
#include "../../aot_backend.h"

extern const AotBackend aot_backend_tork2c;

/* Emits one portable ISO C99 translation unit for m into out. */
int aot_emit_module_c99(const tkt_TirModule *m, const char *mod_sym,
                        int strip_lines, const char *extern_header,
                        int has_inlines_h, const char *export_mod_alias,
                        Buf *out);

/* Emits cross-module static inline leaf helpers (tork_inlines.h) for a set of modules. */
int aot_emit_inlines_h(const tkt_TirModule *const *mods, const char *const *syms,
                       uint32_t nmods, Buf *out);

/* Whether p gets a C function of its own (tork_<mod>_<func>), in the library
   and in its header. */
int aot_proto_is_c_exportable(const tkt_TirModule *m, const tkt_TirProto *p);

/* Emits self-contained C99/C11 host header with _Static_assert struct layouts (emit_header.c). */
int aot_emit_header_h(const tkt_TirModule *const *mods, const char *const *mod_syms,
                      const char *const *mod_aliases, uint32_t nmods,
                      int has_product, const char *header_path, Buf *out);

/* Emits a standalone CLI/package entry harness C99 file into out. */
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

/* Emits tork_product_desc(), the description of a package with .hybrid modules. */
int aot_emit_product_c99(const AotPkgSpec *spec, Buf *out);

/* Content-addressed SHA-256 shard object cache, parallel cc -c, and --cc=ftlc driver (aot_cache.c). */
int aot_compile_shards_for_target(const char *root, const char *cdir,
                                  const char *const *cfiles, uint32_t ncfiles,
                                  const char *target_id, const char *cc,
                                  const char *sysroot, const char *kit_incdir,
                                  const char *target_cflags, const AotBuildOpt *opt,
                                  char **out_objs);
/* Copies a header, and the files it includes from its own folder, to dir. */
int aot_copy_extern_header(const char *root, const char *header, const AotBuildOpt *opt, const char *dir);
int aot_compile_and_link_cached(const char *root, const char *cdir,
                                const char *const *cfiles, uint32_t ncfiles,
                                const char *out_path, const AotBuildOpt *opt);

#endif
