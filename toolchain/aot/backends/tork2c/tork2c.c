/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** tork2c backend driver (`tork build --aot --backend=c`).
**
** Consumes a backend-agnostic AotBuildUnit of converged TIR modules and emits
** portable ISO C99, optional C99/C11 host headers, and native/Wasm/packaged
** artifacts via cc, ftlc, or the multi-target packager.
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tork2c.h"
#include "../../../target/target.h"

static int copy_aot_header(const char *root, const char *dir)
{
    char srcpath[CLI_MAXPATH], dstpath[CLI_MAXPATH];
    size_t len = 0;
    char *hdr;
    snprintf(srcpath, sizeof srcpath, "%s/toolchain/aot/runtime/tork_aot.h", root);
    hdr = cli_readfile(srcpath, &len);
    if (!hdr)
        return 0;
    cli_path(dstpath, sizeof dstpath, "%s/tork_aot.h", dir);
    if (!cli_writefile(dstpath, hdr, len)) {
        free(hdr);
        return 0;
    }
    free(hdr);
    return 1;
}

static int is_ftlc_opt(const AotBuildOpt *opt)
{
    const char *cc = (opt && opt->cc && opt->cc[0]) ? opt->cc : getenv("TORK_AOT_CC");
    const char *base;
    if (!cc || !*cc)
        cc = getenv("CC");
    if (!cc || !*cc)
        return 0;
    base = strrchr(cc, '/');
    base = base ? base + 1 : cc;
    return strncmp(base, "ftlc", 4) == 0 &&
           (base[4] == '\0' || base[4] == '.' || base[4] == '-' || base[4] == ' ');
}

static TorkBuildKind effective_kind(const AotBuildOpt *opt)
{
    if (opt->kind != TORK_KIND_AUTO)
        return (TorkBuildKind)opt->kind;
    if (opt->kind_lib)
        return TORK_KIND_LIB;
    if (opt->target && opt->target[0]) {
        const TorkTargetProfile *p = tork_target_find(opt->target);
        if (p)
            return p->default_kind;
    }
    return TORK_KIND_EXE;
}

static int kind_omits_main(TorkBuildKind k)
{
    return k == TORK_KIND_LIB || k == TORK_KIND_SHARED || k == TORK_KIND_XCFRAMEWORK;
}

static int needs_packager(const AotBuildOpt *opt)
{
    return (opt->target && opt->target[0]) ||
           opt->release || opt->modding ||
           (opt->kind != TORK_KIND_AUTO && opt->kind != TORK_KIND_EXE && opt->kind != TORK_KIND_LIB) ||
           opt->nhybrid_targets > 0;
}

static void default_output_path(const char *base_dir, const char *product,
                                const AotBuildOpt *opt, char *out, size_t cap)
{
    const char *tid = (opt->target && opt->target[0]) ? opt->target : tork_target_host_id();
    const TorkTargetProfile *p = tork_target_find(tid);
    TorkBuildKind k = effective_kind(opt);
    char prefix[CLI_MAXPATH];
    if (base_dir && base_dir[0])
        snprintf(prefix, sizeof prefix, "%s/", base_dir);
    else
        prefix[0] = '\0';

    if (k == TORK_KIND_XCFRAMEWORK)
        snprintf(out, cap, "%s%s.xcframework", prefix, product);
    else if (k == TORK_KIND_CPROJECT)
        snprintf(out, cap, "%s%s-c99", prefix, product);
    else if (k == TORK_KIND_WEB)
        snprintf(out, cap, "%s%s.js", prefix, product);
    else if (k == TORK_KIND_SHARED)
        snprintf(out, cap, "%s%s%s%s", prefix, p ? p->shared_prefix : "lib", product,
                 p ? p->shared_ext : ".so");
    else if (k == TORK_KIND_LIB)
        snprintf(out, cap, "%s%s%s%s", prefix, p ? p->lib_prefix : "lib", product,
                 p ? p->lib_ext : ".a");
    else
        snprintf(out, cap, "%s%s%s", prefix, product, p ? p->exe_ext : "");
}

/* The <mod> in the C names of each module: its file name, or its whole path
   when another module has the same file name. */
static char **export_names(const AotBuildUnit *unit)
{
    char **names = (char **)calloc(unit->nmods + 1, sizeof(char *));
    uint32_t i, j;
    for (i = 0; names && i < unit->nmods; i++) {
        const char *full = unit->is_single_file ? unit->product : unit->mod_meta[i].name;
        const char *base = strrchr(full, '/');
        base = base ? base + 1 : full;
        for (j = 0; j < unit->nmods; j++) {
            const char *o = unit->mod_meta[j].name, *ob = strrchr(o, '/');
            if (j != i && strcmp(ob ? ob + 1 : o, base) == 0)
                base = full;
        }
        names[i] = (char *)malloc(strlen(base) + 1);
        if (!names[i]) {
            while (i > 0)
                free(names[--i]);
            free(names);
            return NULL;
        }
        strcpy(names[i], base);
    }
    return names;
}

static int tork2c_validate_opt(const AotBuildOpt *opt, char *err, size_t errcap)
{
    TorkBuildKind ekind = effective_kind(opt);
    const TorkTargetProfile *p = tork_target_find(opt->target && opt->target[0] ? opt->target : tork_target_host_id());
    if (!opt->emit_c && p && !tork_target_supported(p)) {
        snprintf(err, errcap, "target '%s' is not supported yet; --emit-c writes the C sources", p->id);
        return 0;
    }
    if (!opt->emit_c && is_ftlc_opt(opt) &&
        (ekind != TORK_KIND_EXE || (opt->target && opt->target[0]) || (opt->nhybrid_targets > 0 && !opt->release))) {
        snprintf(err, errcap,
                 "ftlc only supports standalone host executables (--kind exe); use --cc=cc for libraries, hybrid targets, or cross-targets");
        return 0;
    }
    return 1;
}

/* Writes one generated file and sets *path to its path. */
static int add_cfile(int (*emit)(const AotPkgSpec *, Buf *), const AotPkgSpec *spec, const char *dir, const char *name,
                     char **path)
{
    Buf c = {0};
    size_t n = strlen(dir) + strlen(name) + 2;
    int ok;
    *path = (char *)malloc(n);
    if (!*path)
        return 0;
    snprintf(*path, n, "%s/%s", dir, name);
    ok = emit(spec, &c) && cli_writefile(*path, c.p, c.n);
    buf_free(&c);
    if (!ok)
        fprintf(stderr, "tork build --aot: cannot write %s\n", *path);
    return ok;
}

static int tork2c_build(const AotBuildUnit *unit, const AotBuildOpt *opt)
{
    TorkBuildKind ekind = effective_kind(opt);
    int omit_main = kind_omits_main(ekind);
    /* A host opens a package with .hybrid targets through its product, also in
       a release, where no module is hybrid any more. */
    int has_product = unit->nhybrid_mods > 0 ||
                      (opt->nhybrid_targets > 0 && !unit->is_single_file &&
                       (omit_main || ekind == TORK_KIND_CPROJECT));
    char cdir[CLI_MAXPATH], outpath[CLI_MAXPATH];
    char **cfiles = NULL;
    const char **mod_syms = NULL;
    uint32_t ncfiles = 0, i;
    char **aliases = NULL;
    const char *include = opt->extern_header;
    int rc = 1;

    if (unit->is_single_file) {
        if (opt->emit_c)
            snprintf(cdir, sizeof cdir, "%s", opt->emit_c);
        else if (unit->out_path)
            snprintf(cdir, sizeof cdir, "%s.aot.d", unit->out_path);
        else
            snprintf(cdir, sizeof cdir, ".build/aot/%s", unit->product);
    } else {
        if (opt->emit_c)
            snprintf(cdir, sizeof cdir, "%s/%s", opt->emit_c, unit->product);
        else if (unit->out_path)
            snprintf(cdir, sizeof cdir, "%s/%s.aot.d", unit->out_path, unit->product);
        else
            snprintf(cdir, sizeof cdir, ".build/aot/%s", unit->product);
    }
    if (!cli_mkdirs(cdir)) {
        fprintf(stderr, "tork build --aot: cannot create %s\n", cdir);
        return 1;
    }

    cfiles = (char **)calloc(unit->nmods + 3, sizeof(char *));
    mod_syms = (const char **)calloc(unit->nmods + 1, sizeof(const char *));
    aliases = export_names(unit);
    if (!cfiles || !mod_syms || !aliases)
        goto cleanup;

    /* C that leaves this folder takes the header along. */
    if (include && (opt->emit_c || ekind == TORK_KIND_CPROJECT)) {
        const char *slash = strrchr(include, '/');
        if (slash)
            include = slash + 1;
        if (opt->emit_c && !aot_copy_extern_header(unit->root, opt->extern_header, opt, cdir))
            goto cleanup;
    }

    for (i = 0; i < unit->nmods; i++)
        mod_syms[i] = unit->mod_meta[i].sym;

    if (!unit->is_single_file && unit->nmods > 0) {
        Buf inl = {0};
        char inlpath[CLI_MAXPATH];
        cli_path(inlpath, sizeof inlpath, "%s/tork_inlines.h", cdir);
        if (!aot_emit_inlines_h(unit->mods, mod_syms, unit->nmods, &inl) ||
            !cli_writefile(inlpath, inl.p, inl.n)) {
            buf_free(&inl);
            fprintf(stderr, "tork build --aot: cannot write %s\n", inlpath);
            goto cleanup;
        }
        buf_free(&inl);
    }

    for (i = 0; i < unit->nmods; i++) {
        Buf modc = {0};
        char cpath[CLI_MAXPATH];
        const char *export_alias = NULL;
        if (omit_main || opt->emit_header)
            export_alias = aliases[i];
        cli_path(cpath, sizeof cpath, "%s/mod_%03u.c", cdir, (unsigned)i);
        if (!aot_emit_module_c99(unit->mods[i], mod_syms[i], opt->strip, include, 0, export_alias, &modc) ||
            !cli_writefile(cpath, modc.p, modc.n)) {
            buf_free(&modc);
            fprintf(stderr, "tork build --aot: cannot write %s\n", cpath);
            goto cleanup;
        }
        buf_free(&modc);
        cfiles[ncfiles] = (char *)malloc(strlen(cpath) + 1);
        if (!cfiles[ncfiles])
            goto cleanup;
        strcpy(cfiles[ncfiles], cpath);
        ncfiles++;
    }

    if (opt->emit_header) {
        Buf hdr = {0};
        if (!aot_emit_header_h(unit->mods, mod_syms, (const char *const *)aliases, unit->nmods,
                               has_product, opt->emit_header, &hdr) ||
            !cli_writefile(opt->emit_header, hdr.p, hdr.n)) {
            buf_free(&hdr);
            fprintf(stderr, "tork build --aot: cannot write header %s\n", opt->emit_header);
            goto cleanup;
        }
        buf_free(&hdr);
    }

    {
        AotPkgSpec spec;
        memset(&spec, 0, sizeof spec);
        spec.mods = unit->mod_meta;
        spec.nmods = unit->nmods;
        spec.hybrid_mods = unit->hybrid_mods;
        spec.nhybrid_mods = unit->nhybrid_mods;
        spec.libs = unit->libs;
        spec.nlibs = unit->nlibs;
        spec.aliases = unit->aliases;
        spec.naliases = unit->naliases;
        spec.entry_kind = unit->entry_kind;
        spec.entry_name = unit->entry_name;
        spec.is_single_file = unit->is_single_file;
        spec.is_portable_c99 = (ekind == TORK_KIND_CPROJECT);
        spec.is_release = opt->release;
        spec.allow_modding = opt->modding;

        if (has_product &&
            !add_cfile(aot_emit_product_c99, &spec, cdir, "tork_aot_product.c", &cfiles[ncfiles++]))
            goto cleanup;
        if (!omit_main && !add_cfile(aot_emit_main_c99, &spec, cdir, "tork_aot_main.c", &cfiles[ncfiles++]))
            goto cleanup;
    }

    if (unit->root && unit->root[0])
        (void)copy_aot_header(unit->root, cdir);

    if (opt->emit_c) {
        if (!unit->is_single_file)
            printf("%s\n", cdir);
        rc = 0;
        goto cleanup;
    }

    if (!unit->root || !unit->root[0]) {
        fprintf(stderr, "tork build --aot: cannot locate Tork source tree (set TORK_REPO_ROOT)\n");
        rc = 2;
        goto cleanup;
    }

    if (unit->is_single_file) {
        if (unit->out_path)
            snprintf(outpath, sizeof outpath, "%s", unit->out_path);
        else
            default_output_path(NULL, unit->product, opt, outpath, sizeof outpath);
    } else {
        default_output_path(unit->out_path ? unit->out_path : ".build", unit->product, opt, outpath, sizeof outpath);
    }

    if (needs_packager(opt) && !is_ftlc_opt(opt)) {
        TorkPackagerInput pin;
        memset(&pin, 0, sizeof pin);
        pin.root = unit->root;
        pin.product = unit->product;
        pin.cdir = cdir;
        pin.cfiles = (const char *const *)cfiles;
        pin.ncfiles = ncfiles;
        pin.header_path = opt->emit_header;
        pin.out_path = outpath;
        pin.opt = opt;
        rc = tork_packager_build(&pin);
        if (rc == 0 && include && ekind == TORK_KIND_CPROJECT) {
            char incdir[CLI_MAXPATH];
            cli_path(incdir, sizeof incdir, "%s/include", outpath);
            if (!aot_copy_extern_header(unit->root, opt->extern_header, opt, incdir))
                rc = 2;
        }
    } else {
        rc = aot_compile_and_link_cached(unit->root, cdir, (const char *const *)cfiles, ncfiles, outpath, opt);
    }

    if (rc == 0) {
        if (!unit->is_single_file)
            printf("%s\n", outpath);
        if (!opt->keep_c) {
            for (i = 0; i < ncfiles; i++)
                (void)remove(cfiles[i]);
            {
                char hpath[CLI_MAXPATH];
                cli_path(hpath, sizeof hpath, "%s/tork_aot.h", cdir);
                (void)remove(hpath);
                if (!unit->is_single_file) {
                    cli_path(hpath, sizeof hpath, "%s/tork_inlines.h", cdir);
                    (void)remove(hpath);
                }
            }
        }
    }

cleanup:
    if (cfiles) {
        for (i = 0; i < ncfiles; i++)
            free(cfiles[i]);
        free(cfiles);
    }
    for (i = 0; aliases && i < unit->nmods; i++)
        free(aliases[i]);
    free(aliases);
    free((void *)mod_syms);
    return rc;
}

const AotBackend aot_backend_tork2c = {
    "c",
    "tork2c",
    "tork2c portable ISO C99 backend (cc, ftlc, Wasm, consoles)",
    tork2c_validate_opt,
    tork2c_build
};
