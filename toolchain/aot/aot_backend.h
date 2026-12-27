/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Pluggable AOT backend interface (toolchain/aot/).
**
** `--aot` runs the shared TIR frontend & specialization pipeline, then hands
** the converged AotBuildUnit to the selected AotBackend (default: "c" / tork2c).
*/
#ifndef TORK_AOT_BACKEND_H
#define TORK_AOT_BACKEND_H

#include "aot.h"

typedef struct AotBuildUnit {
    const char *root;                  /* Tork source tree root (NULL if unavailable) */
    const char *product;               /* single-file stem or package product name */
    const char *out_path;              /* requested output path/dir (NULL for default) */
    int is_single_file;                /* 1 = single .tork file, 0 = package bundle */
    int entry_kind;                    /* 'f'/'F' (file) or 'l' (library) */
    const char *entry_name;

    /* Converged, verified, specialized, loop-analyzed TIR modules. */
    const tkt_TirModule *const *mods;
    const AotPkgMod *mod_meta;
    uint32_t nmods;

    /* Package metadata (empty for single-file builds). */
    const AotPkgHybridMod *hybrid_mods;
    uint32_t nhybrid_mods;
    const AotPkgLib *libs;
    uint32_t nlibs;
    const AotPkgAlias *aliases;
    uint32_t naliases;
} AotBuildUnit;

typedef struct AotBackend {
    const char *name;                  /* canonical CLI name (e.g. "c") */
    const char *alias;                 /* optional CLI alias (e.g. "tork2c", or NULL) */
    const char *summary;               /* one-line description for help/doctor */
    int (*validate_opt)(const AotBuildOpt *opt, char *err, size_t errcap);
    int (*build)(const AotBuildUnit *unit, const AotBuildOpt *opt);
} AotBackend;

/* Lookup a registered backend by name or alias (NULL/"" returns default). */
const AotBackend *aot_backend_find(const char *name);
const AotBackend *aot_backend_default(void);
const AotBackend *const *aot_backends_all(uint32_t *nout);

#endif
