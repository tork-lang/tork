/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Backend-agnostic AOT frontend driver for `tork build --aot` and `tork disasm --tir`.
**
** Compiles .tork sources or package .tkb bundles into verified, specialized,
** loop-analyzed TIR modules and dispatches the resulting AotBuildUnit to the
** selected AotBackend (default: "c" / tork2c).
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tork.h"
#include "tork_compile.h"
#include "aot.h"
#include "aot_backend.h"

/* ---- Disassemble TIR (`tork disasm --tir`) ---- */

/* --strip: no positions in messages and traces. */
static void strip_lines(tkt_TirModule *m)
{
    uint32_t pi, i, k;
    for (pi = 0; pi < m->nprotos; pi++) {
        tkt_TirProto *p = &m->protos[pi];
        p->linedefined = 0;
        for (i = 0; i < p->ninsts; i++)
            p->insts[i].line = 0;
        for (i = 0; i < p->nloops; i++)
            for (k = 0; k < p->loops[i].nbce; k++)
                p->loops[i].bce[k].line = 0;
    }
}

static void write_stdout(void *ud, const char *s, size_t len)
{
    (void)ud;
    if (len > 0)
        (void)fwrite(s, 1, len, stdout);
}

/* Checks @forbid(Alloc) in a module built with --no-specialize: a copy of it
   gets the declarations from the source, which the module itself goes without. */
static int verify_unspecialized(const char *chunk, const char *bc, size_t bclen, const char *src, size_t len,
                                const char *extern_header, char *err, size_t cap)
{
    tkt_TirModule *m = NULL;
    int ok = tkt_tir_decode(chunk, bc, bclen, &m, err, cap);
    if (ok) {
        aot_attach_checker_facts(m, src, len, chunk, extern_header);
        ok = aot_verify_noalloc(m, err, cap);
        if (!ok && strlen(err) + 32 < cap)
            strcat(err, " (with --no-specialize)");
    }
    tkt_tir_free(m);
    return ok;
}

/* Makes the path of --extern-header a full one, in *local. */
static const AotBuildOpt *find_header(const AotBuildOpt *opt, const char *source, AotBuildOpt *local, char *path)
{
    if (!opt->extern_header || !opt->extern_header[0])
        return opt;
    if (!aot_find_extern_header(opt->extern_header, source, path, CLI_MAXPATH)) {
        fprintf(stderr, "tork build --aot: cannot read header %s\n", opt->extern_header);
        return NULL;
    }
    *local = *opt;
    local->extern_header = path;
    return local;
}

int aot_disasm_tir_file(const char *file, int level, int no_specialize, const char *extern_header)
{
    size_t len = 0, bclen = 0;
    char *src, *bc, chunk[CLI_MAXPATH + 1], err[256], header[CLI_MAXPATH];
    tkc_Options opt;
    tkt_TirModule *m = NULL;

    if (extern_header && extern_header[0]) {
        if (!aot_find_extern_header(extern_header, file, header, sizeof header)) {
            fprintf(stderr, "tork disasm --tir: cannot read header %s\n", extern_header);
            return 1;
        }
        extern_header = header;
    }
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

/* ---- Locate repo root ---- */

static int find_repo_root(char *root, size_t cap)
{
    const char *env = getenv("TORK_REPO_ROOT");
    char real[CLI_MAXPATH], probe[CLI_MAXPATH], *sl;
    if (env && *env) {
        snprintf(root, cap, "%s", env);
        return 1;
    }
    if (cli_self && cli_realpath(cli_self, real, sizeof real)) {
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

static const AotBackend *resolve_and_validate_backend(const AotBuildOpt *opt)
{
    const AotBackend *be = aot_backend_find(opt->backend);
    char err[256];
    if (!be) {
        uint32_t i, n = 0;
        const AotBackend *const *all = aot_backends_all(&n);
        fprintf(stderr, "tork build --aot: unknown backend '%s' (available:",
                opt->backend ? opt->backend : "");
        for (i = 0; i < n; i++)
            fprintf(stderr, "%s %s", i ? "," : "", all[i]->name);
        fprintf(stderr, ")\n");
        return NULL;
    }
    if (be->validate_opt && !be->validate_opt(opt, err, sizeof err)) {
        fprintf(stderr, "tork build --aot: %s\n", err);
        return NULL;
    }
    return be;
}

/* ---- Build single .tork file via AOT ---- */

int aot_build_file(const char *file, const char *out, const AotBuildOpt *opt)
{
    const AotBackend *be;
    size_t len = 0, bclen = 0;
    char *src, *bc;
    char chunk[CLI_MAXPATH + 1], base[128], root[CLI_MAXPATH], err[256];
    const char *slash = strrchr(file, '/');
    tkc_Options copt;
    tkt_TirModule *m = NULL;
    const tkt_TirModule *marr[1];
    AotPkgMod mods[1];
    AotBuildUnit unit;
    AotBuildOpt local;
    char header[CLI_MAXPATH];
    int rc = 1;

    be = resolve_and_validate_backend(opt);
    if (!be)
        return 2;
    opt = find_header(opt, file, &local, header);
    if (!opt)
        return 1;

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
    /* Keep bytecode-level inlining off during specialized AOT so fast-ABI
       functions stay intact for native backend inlining and unboxing. */
    copt.optimize = (!opt->no_specialize && opt->optimize >= 2) ? 1 : opt->optimize;
    copt.debuginfo = 1;
    copt.strip = 0;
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
    if (opt->no_specialize && !verify_unspecialized(chunk, bc, bclen, src, len, opt->extern_header, err, sizeof err)) {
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

    root[0] = '\0';
    (void)find_repo_root(root, sizeof root);

    marr[0] = m;
    mods[0].name = base;
    mods[0].sym = "tork_aot_mod_0";
    mods[0].uses_exports = (m->protos[m->main_proto].flags & TKT_TIR_PF_EXPORTS) != 0;

    memset(&unit, 0, sizeof unit);
    unit.root = root[0] ? root : NULL;
    unit.product = base;
    unit.out_path = out;
    unit.is_single_file = 1;
    unit.entry_kind = 'f';
    unit.entry_name = base;
    unit.mods = marr;
    unit.mod_meta = mods;
    unit.nmods = 1U;

    if (opt->strip)
        strip_lines(m);
    rc = be->build(&unit, opt);
    tkt_tir_free(m);
    return rc;
}

/* ---- Build package product from in-memory .tkb bundle ---- */

static uint32_t b_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* The first source file of a bundle that has the header next to it, or "". */
static void bundle_header_source(const uint8_t *p, const uint8_t *end, const char *header, char *out, size_t cap)
{
    char full[CLI_MAXPATH];
    out[0] = '\0';
    while (header && end - p > 6 && (*p == 'e' || *p == 'f' || *p == 'F')) {
        uint32_t skip = 0, len;
        int entry = *p++ == 'e';
        p += entry;
        len = b_u32(p);
        p += 4;
        if ((size_t)(end - p) < len + (entry ? 0u : 4u))
            return;
        snprintf(out, cap, "%.*s", (int)len, (const char *)p);
        if (aot_find_extern_header(header, out, full, sizeof full))
            return;
        p += len;
        if (!entry) {
            skip = b_u32(p);
            p += 4;
        }
        if ((size_t)(end - p) < skip)
            return;
        p += skip;
    }
    out[0] = '\0';
}

int aot_build_bundle(const char *product, const char *bundle, size_t bundle_len,
                     const char *out, const AotBuildOpt *opt)
{
    const AotBackend *be;
    const uint8_t *p = (const uint8_t *)bundle, *end = p + bundle_len;
    uint32_t count, i, j;
    char root[CLI_MAXPATH], err[256], source[CLI_MAXPATH];
    AotPkgMod *mods = NULL;
    uint32_t nmods = 0;
    AotPkgHybridMod *hmods = NULL;
    uint32_t nhmods = 0;
    tkt_TirModule **tir_mods = NULL;
    AotPkgLib *libs = NULL;
    uint32_t nlibs = 0;
    AotPkgAlias *aliases = NULL;
    uint32_t naliases = 0;
    char **owned_strs = NULL;
    uint32_t nowned = 0, capowned = 0;
    int entry_kind = 'f';
    const char *entry_name = NULL;
    AotBuildUnit unit;
    AotBuildOpt local;
    char header[CLI_MAXPATH];
    int rc = 1;

    be = resolve_and_validate_backend(opt);
    if (!be)
        return 2;

    if (!bundle || bundle_len < 9 || memcmp(p, "TKBN", 4) != 0) {
        fprintf(stderr, "tork build --aot: invalid package bundle\n");
        return 1;
    }
    p += 5; /* magic + version */
    count = b_u32(p);
    p += 4;
    bundle_header_source(p, end, opt->extern_header, source, sizeof source);
    opt = find_header(opt, source, &local, header);
    if (!opt)
        return 1;

    mods = (AotPkgMod *)calloc(count + 1, sizeof(AotPkgMod));
    hmods = (AotPkgHybridMod *)calloc(count + 1, sizeof(AotPkgHybridMod));
    tir_mods = (tkt_TirModule **)calloc(count + 1, sizeof(tkt_TirModule *));
    libs = (AotPkgLib *)calloc(count + 1, sizeof(AotPkgLib));
    aliases = (AotPkgAlias *)calloc(count + 1, sizeof(AotPkgAlias));
    if (!mods || !hmods || !tir_mods || !libs || !aliases)
        goto cleanup;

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
            char *mpath, *mname, *msym;
            char symbuf[64], chunkbuf[CLI_MAXPATH];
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
            if (opt->no_specialize && kind == 'f') {
                size_t slen = 0;
                char *fsrc = cli_readfile(mpath, &slen);
                int ok = !fsrc || verify_unspecialized(chunkbuf, (const char *)p, clen, fsrc, slen, opt->extern_header,
                                                       err, sizeof err);
                free(fsrc);
                if (!ok) {
                    fprintf(stderr, "tork build --aot: %s: %s\n", mpath, err);
                    tkt_tir_free(m);
                    goto cleanup;
                }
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
            mods[nmods].name = mname;
            mods[nmods].sym = msym;
            mods[nmods].uses_exports = (m->protos[m->main_proto].flags & TKT_TIR_PF_EXPORTS) != 0;
            tir_mods[nmods] = m;
            nmods++;
        } else if (kind == 'l') {
            uint32_t nlen, nf;
            char *lname;
            const char **flist;
            if ((size_t)(end - p) < 4) goto cleanup;
            nlen = b_u32(p); p += 4;
            if ((size_t)(end - p) < nlen + 4) goto cleanup;
            OWN_STR(lname, p, nlen); p += nlen;
            nf = b_u32(p); p += 4;
            flist = (const char **)calloc(nf ? nf : 1, sizeof(const char *));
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

    root[0] = '\0';
    (void)find_repo_root(root, sizeof root);

    memset(&unit, 0, sizeof unit);
    unit.root = root[0] ? root : NULL;
    unit.product = product;
    unit.out_path = out;
    unit.is_single_file = 0;
    unit.entry_kind = entry_kind;
    unit.entry_name = entry_name;
    unit.mods = (const tkt_TirModule *const *)tir_mods;
    unit.mod_meta = mods;
    unit.nmods = nmods;
    unit.hybrid_mods = hmods;
    unit.nhybrid_mods = nhmods;
    unit.libs = libs;
    unit.nlibs = nlibs;
    unit.aliases = aliases;
    unit.naliases = naliases;

    for (i = 0; opt->strip && i < nmods; i++)
        strip_lines(tir_mods[i]);
    rc = be->build(&unit, opt);

cleanup:
    if (tir_mods) {
        for (i = 0; i < nmods; i++)
            tkt_tir_free(tir_mods[i]);
        free(tir_mods);
    }
    for (i = 0; i < nlibs; i++)
        free((void *)libs[i].files);
    free(libs);
    free(mods);
    free(hmods);
    free(aliases);
    for (i = 0; i < nowned; i++)
        free(owned_strs[i]);
    free(owned_strs);
    return rc;
}
