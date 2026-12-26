/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Standard hybrid Tork host library (hosts/torkhost/).
**
** Pure ISO C99 (zero POSIX headers): hosts AOT-compiled C modules and
** hot-reloadable VM/bytecode modules inside one tk_State so AOT core state
** survives live gameplay reloads.
*/
#ifndef TORK_HOST_H
#define TORK_HOST_H

#include <stddef.h>
#include "tork.h"

#ifdef __cplusplus
extern "C" {
#endif

/* An AOT-compiled C module registered into _LOADERS. */
typedef struct tkh_AotModule {
    const char *name;           /* module name (without .tork) */
    tk_CFunction loader;        /* pushes the chunk function onto L (takes 0 args, returns 1) */
    int uses_exports;           /* 1 if module uses `public` exports (cyclic placeholder protocol) */
} tkh_AotModule;

/* A hybrid (interpreted/bytecode) module registered into _LOADERS.
** When allow_hot_reload is enabled and TORK_NO_COMPILER is not defined,
** disk_path is compiled live from disk; otherwise bytecode is loaded. */
typedef struct tkh_HybridModule {
    const char *name;           /* module name (without .tork) */
    const char *disk_path;      /* optional source file path for live reload */
    const unsigned char *bytecode;
    size_t bytecode_len;
} tkh_HybridModule;

/* A library target that merges multiple file modules' public tables. */
typedef struct tkh_Library {
    const char *name;
    const char *const *files;
    size_t nfiles;
} tkh_Library;

/* A .torkrc alias mapping @name -> path. */
typedef struct tkh_Alias {
    const char *name;
    const char *path;
} tkh_Alias;

/* Complete product descriptor passed to tkh_open_product / tkh_run_entry. */
typedef struct tkh_Product {
    const char *name;
    const tkh_AotModule *aot_mods;
    size_t naot_mods;
    const tkh_HybridModule *hybrid_mods;
    size_t nhybrid_mods;
    const tkh_Library *libs;
    size_t nlibs;
    const tkh_Alias *aliases;
    size_t naliases;
    int entry_kind;             /* 'f' / 'F' (file module) or 'l' (library) */
    const char *entry_name;
    int allow_hot_reload;       /* 1 in dev/hybrid builds, 0 in locked release */
    int allow_modding;          /* 1 to expose loadString when compiler is linked */
    double (*clock_fn)(tk_State *L);
    void (*sleep_fn)(double seconds);
} tkh_Product;

/* Opens tkL_openrequire and registers all AOT modules, hybrid modules,
** library targets, and aliases on L. Returns TK_OK on success. */
int tkh_open_product(tk_State *L, const tkh_Product *prod);

/* Hot-reloads a hybrid module from updated in-memory Tork source (transactional:
** if compilation or execution fails, the previous cached module table in _MODULES
** is restored and an error string is left on top of L).
** Requires compilation without TORK_NO_COMPILER. */
int tkh_reload_source(tk_State *L, const char *mod_name,
                      const char *chunkname, const char *src, size_t len);

/* Hot-reloads a hybrid module by reading its disk_path from prod (transactional).
** AOT modules and their heap/GC state remain completely untouched. */
int tkh_reload_module(tk_State *L, const tkh_Product *prod, const char *mod_name);

/* Runs the product's entry module (passing argc/argv as script arguments for
** file entries) and drives the task scheduler to completion.
** Returns TK_OK on success, or an error status with the message on top of L. */
int tkh_run_entry(tk_State *L, const tkh_Product *prod, int argc, char **argv);

/* ---- Dev-mode per-frame GC allocation profiler ---- */

/* Allocation totals measured between tkh_frame_begin and tkh_frame_end. */
typedef struct tkh_FrameAllocStats {
    unsigned long frame_index;
    size_t allocs;
    size_t bytes;
    size_t table_allocs;
    size_t table_bytes;
    size_t string_allocs;
    size_t string_bytes;
    size_t closure_allocs;
    size_t closure_bytes;
    size_t userdata_allocs;
    size_t userdata_bytes;
    size_t other_allocs;
    size_t other_bytes;
    const char *hot_type;       /* "table", "string", "closure", "userdata", "other", or "none" */
} tkh_FrameAllocStats;

typedef void (*tkh_FrameAllocWarnFn)(tk_State *L, const tkh_FrameAllocStats *stats, void *ud);

/* Caller-owned profiler state. Attach with tkh_frame_profiler_attach, bracket
** each game tick with tkh_frame_begin / tkh_frame_end, and detach before closing L. */
typedef struct tkh_FrameProfiler {
    tk_State *state;
    size_t budget_bytes;
    tkh_FrameAllocWarnFn warn_fn;
    void *ud;
    void (*prev_onallocate)(tk_State *L, void *block, size_t osize, size_t nsize,
                            uint8_t memcat, int type, int tag);
    tkh_FrameAllocStats stats;
    unsigned long frame_counter;
    int active;
    int attached;
} tkh_FrameProfiler;

/* Attaches prof to L's onallocate callback (chaining any previous callback).
** Whenever a frame allocates more than budget_bytes (0 warns on any allocation),
** tkh_frame_end invokes warn_fn (or prints a summary line to stderr if NULL).
** Returns 1 on success, 0 on invalid arguments or full slot table. */
int tkh_frame_profiler_attach(tk_State *L, tkh_FrameProfiler *prof, size_t budget_bytes,
                              tkh_FrameAllocWarnFn warn_fn, void *ud);

/* Restores any previous onallocate callback and detaches prof from L. */
void tkh_frame_profiler_detach(tk_State *L, tkh_FrameProfiler *prof);

/* Starts counting allocations for a new frame (zeroes prof->stats). */
void tkh_frame_begin(tkh_FrameProfiler *prof);

/* Ends the current frame, populates prof->stats.hot_type, and warns if
** prof->stats.bytes > prof->budget_bytes. Returns 1 if over budget, 0 otherwise. */
int tkh_frame_end(tk_State *L, tkh_FrameProfiler *prof);

#ifdef __cplusplus
}
#endif

#endif
