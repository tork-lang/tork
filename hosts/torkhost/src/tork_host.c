/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Standard hybrid Tork host library implementation (hosts/torkhost/).
**
** Pure ISO C99: uses only standard C headers and public libtork APIs
** (tork.h, tork_lib.h). Zero edits to libtork VM internals.
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "tork.h"
#include "tork_lib.h"
#include "tork_host.h"

/* ---- Portable C99 fallback clock ---- */

static double tkh_default_clock(tk_State *L)
{
    (void)L;
    return (double)clock() / (double)CLOCKS_PER_SEC;
}

static char *tkh_read_disk(const char *path, size_t *out_len)
{
    FILE *fp;
    long sz;
    char *buf;
    size_t got;
    if (!path || !*path)
        return NULL;
    fp = fopen(path, "rb");
    if (!fp)
        return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    sz = ftell(fp);
    if (sz < 0) {
        fclose(fp);
        return NULL;
    }
    rewind(fp);
    buf = (char *)malloc((size_t)sz + 1);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    got = sz > 0 ? fread(buf, 1, (size_t)sz, fp) : 0;
    fclose(fp);
    if (got != (size_t)sz) {
        free(buf);
        return NULL;
    }
    buf[got] = '\0';
    *out_len = got;
    return buf;
}

/* ---- Cyclic dependency placeholder metamethods ---- */

static int tkh_cyclicget(tk_State *L)
{
    const char *k = tk_type(L, 2) == TK_TSTRING ? tk_tostring(L, 2) : "unknown";
    tkL_error(L, "Cannot access the exported field '%s' because it has a cyclic dependency on its requiring module", k);
    return 0;
}

static int tkh_cyclicset(tk_State *L)
{
    const char *k = tk_type(L, 2) == TK_TSTRING ? tk_tostring(L, 2) : "unknown";
    tkL_error(L, "Cannot set the exported field '%s' because it has a cyclic dependency on its requiring module", k);
    return 0;
}

/* Runs a loaded module chunk on top of stack, applying cyclic placeholder +
** export freezing when exports != 0. Replaces the chunk on top with the module value. */
static void tkh_exec_module_chunk(tk_State *L, const char *name, int exports)
{
    int base;
    if (exports) {
        tk_createtable(L, 0, 0);
        tk_createtable(L, 0, 2);
        tk_pushcfunction(L, tkh_cyclicget, "CyclicDependencyIndexError");
        tk_setfield(L, -2, "__index");
        tk_pushcfunction(L, tkh_cyclicset, "CyclicDependencyNewIndexError");
        tk_setfield(L, -2, "__newindex");
        tk_setmetatable(L, -2);
        tkL_findtable(L, TK_REGISTRYINDEX, "_MODULES", 4);
        tk_pushvalue(L, -2);
        tk_setfield(L, -2, name);
        tk_pop(L, 1);
        tk_insert(L, -2); /* placeholder, chunk */
    }
    base = tk_gettop(L) - 1;
    tk_call(L, 0, TK_MULTRET);
    if (tk_gettop(L) - base != 1)
        tkL_error(L, "module must return a single value");
    if (exports && tk_type(L, -1) == TK_TTABLE) {
        int ph = tk_gettop(L) - 1, res = tk_gettop(L);
        tk_pushnil(L);
        tk_setmetatable(L, ph);
        tk_pushnil(L);
        while (tk_next(L, res)) {
            tk_pushvalue(L, -2);
            tk_insert(L, -2);
            tk_rawset(L, ph);
        }
        if (!tk_getmetatable(L, res))
            tk_pushnil(L);
        tk_setmetatable(L, ph);
        tk_freeze(L, ph);
        tkL_sealtypes(L, ph);
        tk_settop(L, ph);
    }
}

/* ---- Module loaders ---- */

/* Upvalue 1: C loader function (pushed as light cfunction); upvalue 2: uses_exports bool. */
static int tkh_aot_loader(tk_State *L)
{
    const char *name = tk_tostring(L, 1);
    int exports = tk_toboolean(L, tk_upvalueindex(2));
    tk_pushvalue(L, tk_upvalueindex(1));
    tk_call(L, 0, 1);
    tkh_exec_module_chunk(L, name, exports);
    return 1;
}

/* Pushes the main function of a hybrid module, from its source when reloading is
** allowed and the file is there, else from its bytecode. Returns a status, with
** the message on top when it is not TK_OK. */
static int tkh_load_hybrid(tk_State *L, const tkh_HybridModule *hm, int allow_reload)
{
    char chunk[512];
#ifndef TORK_NO_COMPILER
    if (allow_reload && hm->disk_path && hm->disk_path[0]) {
        size_t len = 0;
        char *src = tkh_read_disk(hm->disk_path, &len);
        if (src) {
            int st;
            snprintf(chunk, sizeof chunk, "@%s", hm->disk_path);
            st = tk_loadstring(L, chunk, src, len, TK_GLOBALSINDEX);
            free(src);
            return st;
        }
    }
#else
    (void)allow_reload;
#endif
    if (hm->bytecode && hm->bytecode_len > 0) {
        snprintf(chunk, sizeof chunk, "@%s.tork", hm->name ? hm->name : "hybrid");
        return tk_load(L, chunk, (const char *)hm->bytecode, hm->bytecode_len, TK_GLOBALSINDEX);
    }
    tk_pushfstring(L, "hybrid module '%s' has neither readable source nor embedded bytecode",
                   hm->name ? hm->name : "?");
    return TK_ERRRUN;
}

/* Upvalue 1: lightuserdata pointing to const tkh_HybridModule;
** Upvalue 2: allow_hot_reload bool. */
static int tkh_hybrid_loader(tk_State *L)
{
    const tkh_HybridModule *hm = (const tkh_HybridModule *)tk_tolightuserdata(L, tk_upvalueindex(1), NULL);
    const char *name = tk_tostring(L, 1);
    if (!hm)
        tkL_error(L, "invalid hybrid module descriptor for %s", name ? name : "?");
    if (tkh_load_hybrid(L, hm, tk_toboolean(L, tk_upvalueindex(2))) != TK_OK)
        tk_error(L);
    tkh_exec_module_chunk(L, name, tk_usesexport(L, -1));
    return 1;
}

/* Upvalue 1: table of module names in this library target. */
static int tkh_lib_loader(tk_State *L)
{
    int i, n, files = tk_upvalueindex(1), res, from;
    n = (int)tk_objlen(L, files);
    tk_createtable(L, 0, 0);
    res = tk_gettop(L);
    tk_createtable(L, 0, 0);
    from = tk_gettop(L);
    for (i = 1; i <= n; i++) {
        const char *file;
        tk_rawgeti(L, files, i);
        file = tk_tostring(L, -1);
        if (!tkL_findmodule(L, file))
            tkL_error(L, "no module for %s", file);
        if (tk_type(L, -1) != TK_TTABLE)
            tkL_error(L, "%s.tork returns a %s; a library file must return its public names",
                      file, tkL_typename(L, -1));
        tk_pushnil(L);
        while (tk_next(L, -2)) {
            tk_pushvalue(L, -2);
            if (tk_rawget(L, from) != TK_TNIL) {
                const char *k = tk_type(L, -3) == TK_TSTRING ? tk_tostring(L, -3) : "?";
                tkL_error(L, "'%s' is public in both %s.tork and %s.tork",
                          k, tk_tostring(L, -1), file);
            }
            tk_pop(L, 1);
            tk_pushvalue(L, -2);
            tk_pushvalue(L, -5);
            tk_rawset(L, from);
            tk_pushvalue(L, -2);
            tk_insert(L, -2);
            tk_rawset(L, res);
        }
        tk_pop(L, 2);
    }
    tk_settop(L, res);
    tk_freeze(L, res);
    tkL_sealtypes(L, res);
    return 1;
}

#ifndef TORK_NO_COMPILER
static int tkh_loadstring(tk_State *L)
{
    size_t len;
    const char *src = tkL_checklstring(L, 1, &len);
    const char *name = tkL_optstring(L, 2, "=(load)");
    if (tk_loadstring(L, name, src, len, TK_GLOBALSINDEX) == TK_OK)
        return 1;
    tk_pushnil(L);
    tk_insert(L, -2);
    return 2;
}
#endif

/* ---- Public API ---- */

int tkh_open_product(tk_State *L, const tkh_Product *prod)
{
    size_t i, j;
    if (!L || !prod)
        return TK_ERRRUN;

    if (prod->clock_fn)
        tk_callbacks(L)->clock = prod->clock_fn;
    else if (!tk_callbacks(L)->clock)
        tk_callbacks(L)->clock = tkh_default_clock;

#ifndef TORK_NO_COMPILER
    if (prod->allow_modding || prod->allow_hot_reload) {
        tk_pushcfunction(L, tkh_loadstring, "loadString");
        tk_setglobal(L, "loadString");
    }
#endif

    tkL_openrequire(L);

    tkL_findtable(L, TK_REGISTRYINDEX, "_LOADERS",
                  (int)(prod->naot_mods + prod->nhybrid_mods + prod->nlibs + 4));
    for (i = 0; i < prod->naot_mods; i++) {
        tk_pushcfunction(L, prod->aot_mods[i].loader, prod->aot_mods[i].name);
        tk_pushboolean(L, prod->aot_mods[i].uses_exports);
        tk_pushcclosure(L, tkh_aot_loader, "tkh_aot_loader", 2);
        tk_setfield(L, -2, prod->aot_mods[i].name);
    }
    for (i = 0; i < prod->nhybrid_mods; i++) {
        tk_pushlightuserdata(L, (void *)&prod->hybrid_mods[i], 0);
        tk_pushboolean(L, prod->allow_hot_reload);
        tk_pushcclosure(L, tkh_hybrid_loader, "tkh_hybrid_loader", 2);
        tk_setfield(L, -2, prod->hybrid_mods[i].name);
    }
    for (i = 0; i < prod->nlibs; i++) {
        tk_createtable(L, (int)prod->libs[i].nfiles, 0);
        for (j = 0; j < prod->libs[i].nfiles; j++) {
            tk_pushstring(L, prod->libs[i].files[j]);
            tk_rawseti(L, -2, (int)(j + 1));
        }
        tk_pushcclosure(L, tkh_lib_loader, "tkh_lib_loader", 1);
        tk_setfield(L, -2, prod->libs[i].name);
    }
    tk_pop(L, 1);

    if (prod->naliases > 0) {
        tkL_findtable(L, TK_REGISTRYINDEX, "_ALIASES", (int)prod->naliases);
        for (i = 0; i < prod->naliases; i++) {
            tk_pushstring(L, prod->aliases[i].path);
            tk_setfield(L, -2, prod->aliases[i].name);
        }
        tk_pop(L, 1);
    }

    return TK_OK;
}

typedef struct ReloadCtx {
    const char *mod_name;
    const char *chunkname;
    const char *src;
    size_t len;
} ReloadCtx;

#ifndef TORK_NO_COMPILER
static int tkh_reload_pcall(tk_State *L)
{
    const ReloadCtx *ctx = (const ReloadCtx *)tk_tolightuserdata(L, 1, NULL);
    int exports;
    if (tk_loadstring(L, ctx->chunkname, ctx->src, ctx->len, TK_GLOBALSINDEX) != TK_OK)
        tk_error(L);
    exports = tk_usesexport(L, -1);
    tkh_exec_module_chunk(L, ctx->mod_name, exports);
    return 1;
}
#endif

int tkh_reload_source(tk_State *L, const char *mod_name,
                      const char *chunkname, const char *src, size_t len)
{
#ifndef TORK_NO_COMPILER
    ReloadCtx ctx;
    int modules_idx, saved_idx, status;
    if (!L || !mod_name || !src)
        return TK_ERRRUN;

    /* Save previous module value so a compile/runtime error rolls back cleanly. */
    tkL_findtable(L, TK_REGISTRYINDEX, "_MODULES", 4);
    modules_idx = tk_gettop(L);
    tk_getfield(L, modules_idx, mod_name);
    saved_idx = tk_gettop(L);

    /* Clear cached entry before evaluating the updated module. */
    tk_pushnil(L);
    tk_setfield(L, modules_idx, mod_name);

    ctx.mod_name = mod_name;
    ctx.chunkname = chunkname ? chunkname : "@(reload)";
    ctx.src = src;
    ctx.len = len;
    tk_pushcfunction(L, tkh_reload_pcall, "tkh_reload_pcall");
    tk_pushlightuserdata(L, (void *)&ctx, 0);
    status = tk_pcall(L, 1, 1, TK_NOHANDLER);
    if (status != TK_OK) {
        /* Rollback: restore previous cached module table, leave error on top. */
        tk_pushvalue(L, saved_idx);
        tk_setfield(L, modules_idx, mod_name);
        tk_remove(L, saved_idx);
        tk_remove(L, modules_idx);
        return status;
    }

    /* Commit: store new module value in _MODULES[mod_name]. */
    tk_setfield(L, modules_idx, mod_name);
    tk_pop(L, 2); /* saved_idx, modules_idx */
    return TK_OK;
#else
    (void)mod_name;
    (void)chunkname;
    (void)src;
    (void)len;
    if (L)
        tk_pushstring(L, "hot reload unavailable: built with TORK_NO_COMPILER");
    return TK_ERRRUN;
#endif
}

int tkh_reload_module(tk_State *L, const tkh_Product *prod, const char *mod_name)
{
    size_t i;
    if (!L || !prod || !mod_name)
        return TK_ERRRUN;
    if (!prod->allow_hot_reload) {
        tk_pushstring(L, "hot reload disabled in this build");
        return TK_ERRRUN;
    }
    for (i = 0; i < prod->nhybrid_mods; i++) {
        if (strcmp(prod->hybrid_mods[i].name, mod_name) == 0) {
            size_t len = 0;
            char *src = tkh_read_disk(prod->hybrid_mods[i].disk_path, &len);
            char chunk[512];
            int st;
            if (!src) {
                tk_pushfstring(L, "cannot read hybrid module source '%s'",
                               prod->hybrid_mods[i].disk_path ? prod->hybrid_mods[i].disk_path : mod_name);
                return TK_ERRRUN;
            }
            snprintf(chunk, sizeof chunk, "@%s", prod->hybrid_mods[i].disk_path);
            st = tkh_reload_source(L, mod_name, chunk, src, len);
            free(src);
            if (st == TK_OK) {
                /* Also evict any library target that merges this reloaded file so
                   subsequent `require("Lib")` picks up the updated exports. */
                size_t li, fi;
                tkL_findtable(L, TK_REGISTRYINDEX, "_MODULES", 4);
                for (li = 0; li < prod->nlibs; li++) {
                    for (fi = 0; fi < prod->libs[li].nfiles; fi++) {
                        if (strcmp(prod->libs[li].files[fi], mod_name) == 0) {
                            tk_pushnil(L);
                            tk_setfield(L, -2, prod->libs[li].name);
                            break;
                        }
                    }
                }
                tk_pop(L, 1);
            }
            return st;
        }
    }
    tk_pushfstring(L, "module '%s' is not a hybrid module", mod_name);
    return TK_ERRRUN;
}

static void tkh_drive_tasks(tk_State *L, const tkh_Product *prod, double t0)
{
    double (*clk)(tk_State *) = prod->clock_fn ? prod->clock_fn : tkh_default_clock;
    /* As long as there are tasks; the wait is counted from now, and negative
       when none of them waits for time. */
    while (tk_taskstep(L, clk(L) - t0, 0) > 0) {
        double wait = tk_tasknext(L);
        if (wait < 0.0)
            break;
        if (wait > 0.0 && prod->sleep_fn)
            prod->sleep_fn(wait);
    }
}

int tkh_run_entry(tk_State *L, const tkh_Product *prod, int argc, char **argv)
{
    double t0;
    int status = TK_OK, loaded = 0, ai;
    size_t i;

    if (!L || !prod || !prod->entry_name)
        return TK_ERRRUN;
    t0 = prod->clock_fn ? prod->clock_fn(L) : tkh_default_clock(L);

    if (prod->entry_kind != 'l') {
        for (i = 0; i < prod->naot_mods && !loaded; i++) {
            if (strcmp(prod->aot_mods[i].name, prod->entry_name) == 0) {
                tk_pushcfunction(L, prod->aot_mods[i].loader, prod->entry_name);
                status = tk_pcall(L, 0, 1, TK_NOHANDLER);
                loaded = 1;
            }
        }
        for (i = 0; i < prod->nhybrid_mods && !loaded; i++) {
            if (strcmp(prod->hybrid_mods[i].name, prod->entry_name) == 0) {
                status = tkh_load_hybrid(L, &prod->hybrid_mods[i], prod->allow_hot_reload);
                loaded = 1;
            }
        }
    }
    if (status != TK_OK)
        return status;
    if (loaded) {
        for (ai = 1; ai < argc; ai++)
            tk_pushstring(L, argv[ai]);
        status = tk_pcall(L, argc > 1 ? argc - 1 : 0, 0, TK_NOHANDLER);
    } else {
        tk_getglobal(L, "require");
        tk_pushstring(L, prod->entry_name);
        status = tk_pcall(L, 1, 0, TK_NOHANDLER);
    }
    if (status == TK_OK)
        tkh_drive_tasks(L, prod, t0);
    return status;
}

/* ---- Dev-mode per-frame GC allocation profiler ---- */

#define TKH_MAX_PROFILERS 16

typedef struct ProfSlot {
    tk_State *state;
    tkh_FrameProfiler *prof;
} ProfSlot;

static ProfSlot tkh_prof_slots[TKH_MAX_PROFILERS];

static tkh_FrameProfiler *tkh_find_profiler(tk_State *L)
{
    int i;
    tkh_FrameProfiler *single = NULL;
    int nattached = 0;
    for (i = 0; i < TKH_MAX_PROFILERS; i++) {
        if (!tkh_prof_slots[i].prof)
            continue;
        if (tkh_prof_slots[i].state == L)
            return tkh_prof_slots[i].prof;
        single = tkh_prof_slots[i].prof;
        nattached++;
    }
    /* Coroutines created from a profiled main state have a distinct tk_State *;
       when only one profiler is attached, attribute their allocations to it
       without calling into the runtime from onallocate. */
    return (nattached == 1) ? single : NULL;
}

static void tkh_profiler_onallocate(tk_State *L, void *block, size_t osize, size_t nsize,
                                    uint8_t memcat, int type, int tag)
{
    tkh_FrameProfiler *prof = tkh_find_profiler(L);
    if (prof) {
        if (prof->active) {
            size_t delta = (nsize > osize) ? (nsize - osize) : 0;
            prof->stats.allocs++;
            prof->stats.bytes += delta;
            switch (type) {
            case TK_TTABLE:
                prof->stats.table_allocs++;
                prof->stats.table_bytes += delta;
                break;
            case TK_TSTRING:
                prof->stats.string_allocs++;
                prof->stats.string_bytes += delta;
                break;
            case TK_TFUNCTION:
                prof->stats.closure_allocs++;
                prof->stats.closure_bytes += delta;
                break;
            case TK_TUSERDATA:
                prof->stats.userdata_allocs++;
                prof->stats.userdata_bytes += delta;
                break;
            default:
                prof->stats.other_allocs++;
                prof->stats.other_bytes += delta;
                break;
            }
        }
        if (prof->prev_onallocate)
            prof->prev_onallocate(L, block, osize, nsize, memcat, type, tag);
    }
}

int tkh_frame_profiler_attach(tk_State *L, tkh_FrameProfiler *prof, size_t budget_bytes,
                              tkh_FrameAllocWarnFn warn_fn, void *ud)
{
    int i, free_idx = -1;
    tk_Callbacks *cb;
    void (*prev)(tk_State *L, void *block, size_t osize, size_t nsize, uint8_t memcat, int type, int tag);

    if (!L || !prof)
        return 0;
    for (i = 0; i < TKH_MAX_PROFILERS; i++) {
        if (tkh_prof_slots[i].prof == prof || tkh_prof_slots[i].state == L) {
            free_idx = i;
            break;
        }
        if (free_idx < 0 && tkh_prof_slots[i].prof == NULL)
            free_idx = i;
    }
    if (free_idx < 0)
        return 0;

    /* The host's own callback, which an attached profiler keeps for it. */
    cb = tk_callbacks(L);
    prev = cb->onallocate;
    if (prev == tkh_profiler_onallocate)
        prev = tkh_prof_slots[free_idx].prof ? tkh_prof_slots[free_idx].prof->prev_onallocate : NULL;
    if (tkh_prof_slots[free_idx].prof && tkh_prof_slots[free_idx].prof != prof)
        tkh_prof_slots[free_idx].prof->attached = 0;

    memset(prof, 0, sizeof *prof);
    prof->state = L;
    prof->budget_bytes = budget_bytes;
    prof->warn_fn = warn_fn;
    prof->ud = ud;
    prof->stats.hot_type = "none";

    prof->prev_onallocate = prev;
    tkh_prof_slots[free_idx].state = L;
    tkh_prof_slots[free_idx].prof = prof;
    prof->attached = 1;
    cb->onallocate = tkh_profiler_onallocate;
    return 1;
}

void tkh_frame_profiler_detach(tk_State *L, tkh_FrameProfiler *prof)
{
    int i;
    if (!prof || !prof->attached)
        return;
    prof->active = 0;
    for (i = 0; i < TKH_MAX_PROFILERS; i++) {
        if (tkh_prof_slots[i].prof == prof) {
            tkh_prof_slots[i].state = NULL;
            tkh_prof_slots[i].prof = NULL;
            break;
        }
    }
    if (L) {
        tk_Callbacks *cb = tk_callbacks(L);
        if (cb->onallocate == tkh_profiler_onallocate)
            cb->onallocate = prof->prev_onallocate;
    }
    prof->prev_onallocate = NULL;
    prof->attached = 0;
}

void tkh_frame_begin(tkh_FrameProfiler *prof)
{
    if (!prof || !prof->attached)
        return;
    memset(&prof->stats, 0, sizeof prof->stats);
    prof->frame_counter++;
    prof->stats.frame_index = prof->frame_counter;
    prof->stats.hot_type = "none";
    prof->active = 1;
}

int tkh_frame_end(tk_State *L, tkh_FrameProfiler *prof)
{
    size_t best_b = 0;
    const char *best_name = "none";
    int over = 0;

    if (!prof || !prof->attached)
        return 0;
    prof->active = 0;

    if (prof->stats.table_bytes > best_b) {
        best_b = prof->stats.table_bytes;
        best_name = "table";
    }
    if (prof->stats.string_bytes > best_b) {
        best_b = prof->stats.string_bytes;
        best_name = "string";
    }
    if (prof->stats.closure_bytes > best_b) {
        best_b = prof->stats.closure_bytes;
        best_name = "closure";
    }
    if (prof->stats.userdata_bytes > best_b) {
        best_b = prof->stats.userdata_bytes;
        best_name = "userdata";
    }
    if (prof->stats.other_bytes > best_b) {
        best_name = "other";
    }
    prof->stats.hot_type = best_name;

    if (prof->stats.bytes > prof->budget_bytes) {
        over = 1;
        if (prof->warn_fn) {
            prof->warn_fn(L, &prof->stats, prof->ud);
        } else {
            fprintf(stderr, "[tork] frame #%lu allocated %lu B (%lu allocs, top: %s; budget: %lu B)\n",
                    prof->stats.frame_index,
                    (unsigned long)prof->stats.bytes,
                    (unsigned long)prof->stats.allocs,
                    prof->stats.hot_type,
                    (unsigned long)prof->budget_bytes);
        }
    }
    return over;
}
