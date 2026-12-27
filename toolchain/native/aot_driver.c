/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Driver for `tork build --aot` and `tork disasm --tir`.
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tork.h"
#include "tork_compile.h"
#include "aot.h"
#include "../target/target.h"

/* ---- Disassemble TIR (`tork disasm --tir`) ---- */

static void write_stdout(void *ud, const char *s, size_t len)
{
    (void)ud;
    if (len > 0)
        (void)fwrite(s, 1, len, stdout);
}

int aot_disasm_tir_file(const char *file, int level, int no_specialize, const char *extern_header)
{
    size_t len = 0, bclen = 0;
    char *src, *bc, chunk[CLI_MAXPATH + 1], err[256];
    tkc_Options opt;
    tkt_TirModule *m = NULL;

    src = cli_readfile(file, &len);
    if (!src) {
        fprintf(stderr, "tork: cannot read %s\n", file);
        return 1;
    }
    snprintf(chunk, sizeof chunk, "@%s", file);
    memset(&opt, 0, sizeof opt);
    opt.optimize = level;
    opt.debuginfo = 1;
    bc = tkc_compile(src, len, chunk, &opt, &bclen);
    if (!bc || bclen == 0 || bc[0] == 0) {
        fprintf(stderr, "%.*s\n", bc && bclen > 1 ? (int)bclen - 1 : 19,
                bc && bclen > 1 ? bc + 1 : "not enough memory");
        free(src);
        tkc_free(bc);
        return 1;
    }
    if (!tkt_tir_decode(chunk, bc, bclen, &m, err, sizeof err) ||
        !aot_verify_module(m, err, sizeof err)) {
        fprintf(stderr, "tork disasm --tir: %s: %s\n", file, err);
        free(src);
        tkt_tir_free(m);
        tkc_free(bc);
        return 1;
    }
    aot_analyze_coro(m);
    if (!no_specialize) {
        aot_attach_checker_facts(m, src, len, chunk, extern_header);
        aot_specialize_module(m, 1);
        aot_analyze_loops(m);
    }
    free(src);
    tkt_tir_dump(m, write_stdout, NULL);
    tkt_tir_free(m);
    tkc_free(bc);
    return 0;
}

/* ---- Locate repo root & built archives for local C99 linking ---- */

static int find_repo_root(char *root, size_t cap)
{
    const char *env = getenv("TORK_REPO_ROOT");
    char real[CLI_MAXPATH], probe[CLI_MAXPATH], *sl;
    if (env && *env) {
        snprintf(root, cap, "%s", env);
        return 1;
    }
    if (cli_self && cli_realpath(cli_self, real, sizeof real)) {
        /* Walk up from <root>/build/<tool>/toolchain/tork to find libtork/include/tork.h. */
        int up;
        for (up = 0; up < 6; up++) {
            sl = strrchr(real, '/');
            if (!sl) break;
            *sl = '\0';
            snprintf(probe, sizeof probe, "%s/libtork/include/tork.h", real);
            if (cli_isfile(probe)) {
                snprintf(root, cap, "%s", real);
                return 1;
            }
        }
    }
    if (cli_isfile("libtork/include/tork.h")) {
        snprintf(root, cap, ".");
        return 1;
    }
    return 0;
}

static int copy_aot_header(const char *root, const char *dir)
{
    char srcpath[CLI_MAXPATH], dstpath[CLI_MAXPATH];
    size_t len = 0;
    char *hdr;
    snprintf(srcpath, sizeof srcpath, "%s/toolchain/native/runtime/tork_aot.h", root);
    hdr = cli_readfile(srcpath, &len);
    if (!hdr)
        return 0;
    snprintf(dstpath, sizeof dstpath, "%s/tork_aot.h", dir);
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

static int needs_packager(const AotBuildOpt *opt)
{
    return (opt->target && opt->target[0]) ||
           opt->release || opt->modding ||
           (opt->kind != TORK_KIND_AUTO && opt->kind != TORK_KIND_EXE && opt->kind != TORK_KIND_LIB) ||
           opt->nhybrid_targets > 0;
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

static int path_is_hybrid_target(const char *mpath, const AotBuildOpt *opt)
{
    int i;
    if (opt->release || opt->nhybrid_targets <= 0)
        return 0;
    for (i = 0; i < opt->nhybrid_targets; i++) {
        char pfx[256];
        snprintf(pfx, sizeof pfx, "Sources/%s/", opt->hybrid_targets[i]);
        if (strncmp(mpath, pfx, strlen(pfx)) == 0)
            return 1;
    }
    return 0;
}

/* ---- Build single .tork file via AOT ---- */

int aot_build_file(const char *file, const char *out, const AotBuildOpt *opt)
{
    size_t len = 0, bclen = 0;
    char *src, *bc;
    char chunk[CLI_MAXPATH + 1], base[128], cdir[CLI_MAXPATH], root[CLI_MAXPATH];
    char outpath[CLI_MAXPATH], modpath[CLI_MAXPATH], mainpath[CLI_MAXPATH], err[256];
    const char *slash = strrchr(file, '/');
    TorkBuildKind ekind = effective_kind(opt);
    int omit_main = kind_omits_main(ekind);
    tkc_Options copt;
    tkt_TirModule *m = NULL;
    Buf modc = {0}, mainc = {0};
    AotPkgMod mods[1];
    AotPkgSpec spec;
    const char *cfiles[2];
    int rc = 1;

    src = cli_readfile(file, &len);
    if (!src) {
        fprintf(stderr, "tork: cannot read %s\n", file);
        return 1;
    }
    snprintf(base, sizeof base, "%s", slash ? slash + 1 : file);
    if (cli_endswith(base, ".tork"))
        base[strlen(base) - 5] = '\0';
    snprintf(chunk, sizeof chunk, "@%s", file);

    memset(&copt, 0, sizeof copt);
    /* Keep bytecode-level inlining off during specialized AOT so @pure @bounded
       fast-ABI functions stay intact for native C99 -O3 inlining and unboxing. */
    copt.optimize = (!opt->no_specialize && opt->optimize >= 2) ? 1 : opt->optimize;
    copt.debuginfo = 1;
    copt.strip = 0; /* Keep line info during TIR/checker fact matching; opt->strip strips emitted C99. */
    bc = tkc_compile(src, len, chunk, &copt, &bclen);
    if (!bc || bclen == 0 || bc[0] == 0) {
        fprintf(stderr, "%.*s\n", bc && bclen > 1 ? (int)bclen - 1 : 19,
                bc && bclen > 1 ? bc + 1 : "not enough memory");
        free(src);
        tkc_free(bc);
        return 1;
    }

    if (!tkt_tir_decode(chunk, bc, bclen, &m, err, sizeof err) ||
        !aot_verify_module(m, err, sizeof err)) {
        fprintf(stderr, "tork build --aot: %s: %s\n", file, err);
        free(src);
        tkt_tir_free(m);
        tkc_free(bc);
        return 1;
    }
    tkc_free(bc);
    aot_analyze_coro(m);
    if (!opt->no_specialize) {
        aot_attach_checker_facts(m, src, len, chunk, opt->extern_header);
        aot_specialize_module(m, opt->interrupts);
        aot_analyze_loops(m);
        if (opt->report_alloc)
            aot_emit_alloc_report(m, stderr);
        if (!aot_verify_noalloc(m, err, sizeof err)) {
            fprintf(stderr, "tork build --aot: %s: %s\n", file, err);
            free(src);
            tkt_tir_free(m);
            return 1;
        }
    }
    free(src);

    if (opt->emit_c) {
        snprintf(cdir, sizeof cdir, "%s", opt->emit_c);
    } else if (out) {
        snprintf(cdir, sizeof cdir, "%s.aot.d", out);
    } else {
        snprintf(cdir, sizeof cdir, ".build/aot/%s", base);
    }
    if (!cli_mkdirs(cdir)) {
        fprintf(stderr, "tork build --aot: cannot create %s\n", cdir);
        tkt_tir_free(m);
        return 1;
    }

    {
        const char *export_alias = (omit_main || opt->emit_header) ? base : NULL;
        if (!aot_emit_module_c99(m, "tork_aot_mod_0", opt->strip, opt->extern_header, 0, export_alias, &modc)) {
            fprintf(stderr, "tork build --aot: failed to emit C99 for %s\n", file);
            goto cleanup;
        }
    }
    snprintf(modpath, sizeof modpath, "%s/mod_000.c", cdir);
    if (!cli_writefile(modpath, modc.p, modc.n)) {
        fprintf(stderr, "tork build --aot: cannot write %s\n", modpath);
        goto cleanup;
    }

    if (opt->emit_header) {
        const tkt_TirModule *marr[1] = { m };
        const char *sarr[1] = { "tork_aot_mod_0" };
        const char *aarr[1] = { base };
        Buf hdr = {0};
        if (!aot_emit_header_h(marr, sarr, aarr, 1, opt->emit_header, &hdr) ||
            !cli_writefile(opt->emit_header, hdr.p, hdr.n)) {
            buf_free(&hdr);
            fprintf(stderr, "tork build --aot: cannot write header %s\n", opt->emit_header);
            goto cleanup;
        }
        buf_free(&hdr);
    }

    mainpath[0] = '\0';
    if (!omit_main) {
        mods[0].name = base;
        mods[0].sym = "tork_aot_mod_0";
        mods[0].uses_exports = (m->protos[m->main_proto].flags & TKT_TIR_PF_EXPORTS) != 0;
        memset(&spec, 0, sizeof spec);
        spec.mods = mods;
        spec.nmods = 1;
        spec.entry_kind = 'f';
        spec.entry_name = base;
        spec.is_single_file = 1;
        spec.is_portable_c99 = (ekind == TORK_KIND_CPROJECT);
        spec.is_release = opt->release;
        spec.allow_modding = opt->modding;

        if (!aot_emit_main_c99(&spec, &mainc)) {
            fprintf(stderr, "tork build --aot: failed to emit entry harness\n");
            goto cleanup;
        }
        snprintf(mainpath, sizeof mainpath, "%s/tork_aot_main.c", cdir);
        if (!cli_writefile(mainpath, mainc.p, mainc.n)) {
            fprintf(stderr, "tork build --aot: cannot write %s\n", mainpath);
            goto cleanup;
        }
    }

    if (find_repo_root(root, sizeof root))
        (void)copy_aot_header(root, cdir);

    if (opt->emit_c) {
        rc = 0;
        goto cleanup;
    }

    if (!find_repo_root(root, sizeof root)) {
        fprintf(stderr, "tork build --aot: cannot locate Tork source tree (set TORK_REPO_ROOT)\n");
        rc = 2;
        goto cleanup;
    }
    if (out)
        snprintf(outpath, sizeof outpath, "%s", out);
    else
        default_output_path(NULL, base, opt, outpath, sizeof outpath);

    cfiles[0] = modpath;
    cfiles[1] = mainpath;
    if (is_ftlc_opt(opt) && (ekind != TORK_KIND_EXE || (opt->target && opt->target[0]))) {
        fprintf(stderr, "tork build --aot: ftlc only supports standalone host executables (--kind exe); use --cc=cc for libraries or cross-targets\n");
        rc = 2;
        goto cleanup;
    }
    if (needs_packager(opt) && !is_ftlc_opt(opt)) {
        TorkPackagerInput pin;
        memset(&pin, 0, sizeof pin);
        pin.root = root;
        pin.product = base;
        pin.cdir = cdir;
        pin.cfiles = cfiles;
        pin.ncfiles = omit_main ? 1U : 2U;
        pin.header_path = opt->emit_header;
        pin.out_path = outpath;
        pin.opt = opt;
        rc = tork_packager_build(&pin);
    } else {
        rc = aot_compile_and_link_cached(root, cdir, cfiles, omit_main ? 1U : 2U, outpath, opt);
    }
    if (rc == 0 && !opt->keep_c) {
        (void)remove(modpath);
        if (mainpath[0])
            (void)remove(mainpath);
        {
            char hpath[CLI_MAXPATH];
            snprintf(hpath, sizeof hpath, "%s/tork_aot.h", cdir);
            (void)remove(hpath);
        }
    }

cleanup:
    buf_free(&modc);
    buf_free(&mainc);
    tkt_tir_free(m);
    return rc;
}

/* ---- Build package product from in-memory .tkb bundle ---- */

static uint32_t b_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int aot_build_bundle(const char *product, const char *bundle, size_t bundle_len,
                     const char *out, const AotBuildOpt *opt)
{
    const uint8_t *p = (const uint8_t *)bundle, *end = p + bundle_len;
    uint32_t count, i, j;
    char cdir[CLI_MAXPATH], root[CLI_MAXPATH], outpath[CLI_MAXPATH], err[256];
    TorkBuildKind ekind = effective_kind(opt);
    int omit_main = kind_omits_main(ekind);
    AotPkgMod *mods = NULL;
    uint32_t nmods = 0;
    AotPkgHybridMod *hmods = NULL;
    uint32_t nhmods = 0;
    tkt_TirModule **tir_mods = NULL;
    const char **tir_syms = NULL;
    AotPkgLib *libs = NULL;
    uint32_t nlibs = 0;
    AotPkgAlias *aliases = NULL;
    uint32_t naliases = 0;
    char **owned_strs = NULL;
    uint32_t nowned = 0, capowned = 0;
    char **cfiles = NULL;
    uint32_t ncfiles = 0;
    int entry_kind = 'f';
    const char *entry_name = NULL;
    AotPkgSpec spec;
    Buf mainc = {0};
    int rc = 1;

    if (!bundle || bundle_len < 9 || memcmp(p, "TKBN", 4) != 0) {
        fprintf(stderr, "tork build --aot: invalid package bundle\n");
        return 1;
    }
    p += 5; /* magic + version */
    count = b_u32(p);
    p += 4;

    mods = (AotPkgMod *)calloc(count + 1, sizeof(AotPkgMod));
    hmods = (AotPkgHybridMod *)calloc(count + 1, sizeof(AotPkgHybridMod));
    tir_mods = (tkt_TirModule **)calloc(count + 1, sizeof(tkt_TirModule *));
    tir_syms = (const char **)calloc(count + 1, sizeof(const char *));
    libs = (AotPkgLib *)calloc(count + 1, sizeof(AotPkgLib));
    aliases = (AotPkgAlias *)calloc(count + 1, sizeof(AotPkgAlias));
    cfiles = (char **)calloc(count + 2, sizeof(char *));
    if (!mods || !hmods || !tir_mods || !tir_syms || !libs || !aliases || !cfiles)
        goto cleanup;

    if (opt->emit_c)
        snprintf(cdir, sizeof cdir, "%s/%s", opt->emit_c, product);
    else if (out)
        snprintf(cdir, sizeof cdir, "%s/%s.aot.d", out, product);
    else
        snprintf(cdir, sizeof cdir, ".build/aot/%s", product);
    if (!cli_mkdirs(cdir)) {
        fprintf(stderr, "tork build --aot: cannot create %s\n", cdir);
        goto cleanup;
    }

#define OWN_STR(dst_var, ptr, slen) do { \
    char *_s = (char *)malloc((size_t)(slen) + 1); \
    if (!_s) goto cleanup; \
    if (slen) memcpy(_s, (ptr), (slen)); \
    _s[(slen)] = '\0'; \
    if (nowned == capowned) { \
        uint32_t _nc = capowned ? capowned * 2 : 32; \
        char **_ns = (char **)realloc(owned_strs, (size_t)_nc * sizeof(char *)); \
        if (!_ns) { free(_s); goto cleanup; } \
        owned_strs = _ns; capowned = _nc; \
    } \
    owned_strs[nowned++] = _s; \
    (dst_var) = _s; \
} while (0)

    for (i = 0; i < count && p < end; i++) {
        uint8_t kind = *p++;
        if (kind == 'f' || kind == 'F') {
            uint32_t plen, clen;
            char *mpath, *mname, *msym, *cpath;
            char symbuf[64], cpathbuf[CLI_MAXPATH], chunkbuf[CLI_MAXPATH];
            tkt_TirModule *m = NULL;

            if ((size_t)(end - p) < 4) goto cleanup;
            plen = b_u32(p); p += 4;
            if ((size_t)(end - p) < plen + 4) goto cleanup;
            OWN_STR(mpath, p, plen); p += plen;
            clen = b_u32(p); p += 4;
            if ((size_t)(end - p) < clen) goto cleanup;

            if (kind == 'f' && cli_endswith(mpath, ".tork")) {
                OWN_STR(mname, mpath, plen - 5);
            } else {
                mname = mpath;
            }
            if (kind == 'f' && path_is_hybrid_target(mpath, opt)) {
                hmods[nhmods].name = mname;
                hmods[nhmods].disk_path = mpath;
                hmods[nhmods].bc = p;
                hmods[nhmods].bc_len = clen;
                nhmods++;
                p += clen;
                continue;
            }
            snprintf(chunkbuf, sizeof chunkbuf, "%s%s", kind == 'F' ? "=" : "@", mpath);
            if (!tkt_tir_decode(chunkbuf, (const char *)p, clen, &m, err, sizeof err) ||
                !aot_verify_module(m, err, sizeof err)) {
                fprintf(stderr, "tork build --aot: %s: %s\n", mpath, err);
                tkt_tir_free(m);
                goto cleanup;
            }
            p += clen;
            aot_analyze_coro(m);
            if (!opt->no_specialize) {
                if (kind == 'f') {
                    size_t slen = 0;
                    char *fsrc = cli_readfile(mpath, &slen);
                    if (fsrc) {
                        aot_attach_checker_facts(m, fsrc, slen, chunkbuf, opt->extern_header);
                        free(fsrc);
                    }
                }
                aot_specialize_module(m, opt->interrupts);
                aot_analyze_loops(m);
                if (opt->report_alloc)
                    aot_emit_alloc_report(m, stderr);
                if (!aot_verify_noalloc(m, err, sizeof err)) {
                    fprintf(stderr, "tork build --aot: %s: %s\n", mpath, err);
                    tkt_tir_free(m);
                    goto cleanup;
                }
            }

            snprintf(symbuf, sizeof symbuf, "tork_aot_mod_%u", (unsigned)nmods);
            OWN_STR(msym, symbuf, strlen(symbuf));
            snprintf(cpathbuf, sizeof cpathbuf, "%s/mod_%03u.c", cdir, (unsigned)nmods);
            OWN_STR(cpath, cpathbuf, strlen(cpathbuf));
            mods[nmods].name = mname;
            mods[nmods].sym = msym;
            mods[nmods].uses_exports = (m->protos[m->main_proto].flags & TKT_TIR_PF_EXPORTS) != 0;
            tir_mods[nmods] = m;
            tir_syms[nmods] = msym;
            nmods++;
            cfiles[ncfiles++] = cpath;
        } else if (kind == 'l') {
            uint32_t nlen, nf;
            char *lname;
            const char **flist;
            if ((size_t)(end - p) < 4) goto cleanup;
            nlen = b_u32(p); p += 4;
            if ((size_t)(end - p) < nlen + 4) goto cleanup;
            OWN_STR(lname, p, nlen); p += nlen;
            nf = b_u32(p); p += 4;
            flist = (const char **)calloc(nf + 1, sizeof(const char *));
            if (!flist) goto cleanup;
            libs[nlibs].name = lname;
            libs[nlibs].files = flist;
            libs[nlibs].nfiles = nf;
            nlibs++;
            for (j = 0; j < nf; j++) {
                uint32_t flen;
                char *fn;
                if ((size_t)(end - p) < 4) goto cleanup;
                flen = b_u32(p); p += 4;
                if ((size_t)(end - p) < flen) goto cleanup;
                if (flen > 5 && memcmp(p + flen - 5, ".tork", 5) == 0) {
                    OWN_STR(fn, p, flen - 5);
                } else {
                    OWN_STR(fn, p, flen);
                }
                p += flen;
                flist[j] = fn;
            }
        } else if (kind == 'a') {
            uint32_t nlen, plen;
            char *aname, *apath;
            if ((size_t)(end - p) < 4) goto cleanup;
            nlen = b_u32(p); p += 4;
            if ((size_t)(end - p) < nlen + 4) goto cleanup;
            OWN_STR(aname, p, nlen); p += nlen;
            plen = b_u32(p); p += 4;
            if ((size_t)(end - p) < plen) goto cleanup;
            OWN_STR(apath, p, plen); p += plen;
            aliases[naliases].name = aname;
            aliases[naliases].path = apath;
            naliases++;
        } else if (kind == 'e') {
            uint32_t elen;
            char *ename;
            if ((size_t)(end - p) < 5) goto cleanup;
            entry_kind = *p++;
            elen = b_u32(p); p += 4;
            if ((size_t)(end - p) < elen) goto cleanup;
            if (entry_kind == 'f' && elen > 5 && memcmp(p + elen - 5, ".tork", 5) == 0) {
                OWN_STR(ename, p, elen - 5);
            } else {
                OWN_STR(ename, p, elen);
            }
            p += elen;
            entry_name = ename;
        } else {
            fprintf(stderr, "tork build --aot: unknown bundle record '%c'\n", (char)kind);
            goto cleanup;
        }
    }
#undef OWN_STR

    if ((nmods == 0 && nhmods == 0) || !entry_name) {
        fprintf(stderr, "tork build --aot: bundle has no modules or entry\n");
        goto cleanup;
    }

    /* Emit unified cross-module tork_inlines.h across all package modules, then each mod_NNN.c. */
    if (nmods > 0) {
        Buf inl = {0};
        char inlpath[CLI_MAXPATH];
        snprintf(inlpath, sizeof inlpath, "%s/tork_inlines.h", cdir);
        if (!aot_emit_inlines_h((const tkt_TirModule *const *)tir_mods, tir_syms, nmods, &inl) ||
            !cli_writefile(inlpath, inl.p, inl.n)) {
            buf_free(&inl);
            fprintf(stderr, "tork build --aot: cannot write %s\n", inlpath);
            goto cleanup;
        }
        buf_free(&inl);
    }
    for (i = 0; i < nmods; i++) {
        Buf modc = {0};
        const char *export_alias = (omit_main || opt->emit_header) ? "" : NULL;
        /* Do not #include tork_inlines.h in every module so editing 1 module preserves 100% cache hits on the rest. */
        if (!aot_emit_module_c99(tir_mods[i], tir_syms[i], opt->strip, opt->extern_header, 0, export_alias, &modc) ||
            !cli_writefile(cfiles[i], modc.p, modc.n)) {
            buf_free(&modc);
            fprintf(stderr, "tork build --aot: cannot write %s\n", cfiles[i]);
            goto cleanup;
        }
        buf_free(&modc);
    }

    if (opt->emit_header && nmods > 0) {
        Buf hdr = {0};
        if (!aot_emit_header_h((const tkt_TirModule *const *)tir_mods, tir_syms, NULL, nmods, opt->emit_header, &hdr) ||
            !cli_writefile(opt->emit_header, hdr.p, hdr.n)) {
            buf_free(&hdr);
            fprintf(stderr, "tork build --aot: cannot write header %s\n", opt->emit_header);
            goto cleanup;
        }
        buf_free(&hdr);
    }

    if (!omit_main) {
        memset(&spec, 0, sizeof spec);
        spec.mods = mods;
        spec.nmods = nmods;
        spec.hybrid_mods = hmods;
        spec.nhybrid_mods = nhmods;
        spec.libs = libs;
        spec.nlibs = nlibs;
        spec.aliases = aliases;
        spec.naliases = naliases;
        spec.entry_kind = entry_kind;
        spec.entry_name = entry_name;
        spec.is_single_file = 0;
        spec.is_portable_c99 = (ekind == TORK_KIND_CPROJECT);
        spec.is_release = opt->release;
        spec.allow_modding = opt->modding;

        if (!aot_emit_main_c99(&spec, &mainc))
            goto cleanup;
        {
            char mainbuf[CLI_MAXPATH];
            snprintf(mainbuf, sizeof mainbuf, "%s/tork_aot_main.c", cdir);
            if (!cli_writefile(mainbuf, mainc.p, mainc.n)) {
                fprintf(stderr, "tork build --aot: cannot write %s\n", mainbuf);
                goto cleanup;
            }
            cfiles[ncfiles] = (char *)malloc(strlen(mainbuf) + 1);
            if (!cfiles[ncfiles]) goto cleanup;
            strcpy(cfiles[ncfiles], mainbuf);
            ncfiles++;
        }
    }

    if (find_repo_root(root, sizeof root))
        (void)copy_aot_header(root, cdir);

    if (opt->emit_c) {
        printf("%s\n", cdir);
        rc = 0;
        goto cleanup;
    }

    if (!find_repo_root(root, sizeof root)) {
        fprintf(stderr, "tork build --aot: cannot locate Tork source tree (set TORK_REPO_ROOT)\n");
        rc = 2;
        goto cleanup;
    }
    default_output_path(out ? out : ".build", product, opt, outpath, sizeof outpath);
    if (is_ftlc_opt(opt) && (ekind != TORK_KIND_EXE || (opt->target && opt->target[0]) || opt->nhybrid_targets > 0)) {
        fprintf(stderr, "tork build --aot: ftlc only supports standalone host executables (--kind exe); use --cc=cc for libraries, hybrid targets, or cross-targets\n");
        rc = 2;
        goto cleanup;
    }
    if (needs_packager(opt) && !is_ftlc_opt(opt)) {
        TorkPackagerInput pin;
        memset(&pin, 0, sizeof pin);
        pin.root = root;
        pin.product = product;
        pin.cdir = cdir;
        pin.cfiles = (const char *const *)cfiles;
        pin.ncfiles = ncfiles;
        pin.header_path = opt->emit_header;
        pin.out_path = outpath;
        pin.opt = opt;
        rc = tork_packager_build(&pin);
    } else {
        rc = aot_compile_and_link_cached(root, cdir, (const char *const *)cfiles, ncfiles, outpath, opt);
    }
    if (rc == 0) {
        printf("%s\n", outpath);
        if (!opt->keep_c) {
            for (i = 0; i < ncfiles; i++)
                (void)remove(cfiles[i]);
            {
                char hpath[CLI_MAXPATH];
                snprintf(hpath, sizeof hpath, "%s/tork_aot.h", cdir);
                (void)remove(hpath);
                snprintf(hpath, sizeof hpath, "%s/tork_inlines.h", cdir);
                (void)remove(hpath);
            }
        }
    }

cleanup:
    if (tir_mods) {
        for (i = 0; i < nmods; i++)
            tkt_tir_free(tir_mods[i]);
        free(tir_mods);
    }
    free((void *)tir_syms);
    if (cfiles && ncfiles > 0 && ncfiles > nmods)
        free(cfiles[ncfiles - 1]); /* mainbuf copy */
    free(cfiles);
    for (i = 0; i < nlibs; i++)
        free((void *)libs[i].files);
    free(libs);
    free(mods);
    free(hmods);
    free(aliases);
    for (i = 0; i < nowned; i++)
        free(owned_strs[i]);
    free(owned_strs);
    buf_free(&mainc);
    return rc;
}
