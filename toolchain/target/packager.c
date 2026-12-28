/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Multi-target packagers: exe, lib, shared, xcframework, web-wasm32, and
** zero-POSIX portable-c99 c-project.
*/
#if !defined(_WIN32)
#define _XOPEN_SOURCE 700
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif
#endif

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <unistd.h>
#endif

#include "tork.h"
#include "target.h"

static const char *const PKG_BATTERIES[] = {
    "foundation", "math", "concurrency", "testing", "logging", "inspect", "system", "io"
};

typedef struct PArgVec {
    char **v;
    uint32_t n;
    uint32_t cap;
} PArgVec;

static void pav_push(PArgVec *av, const char *s)
{
    char *copy;
    if (av->n + 2 > av->cap) {
        uint32_t nc = av->cap ? av->cap * 2 : 32;
        char **nv = (char **)realloc(av->v, (size_t)nc * sizeof(char *));
        if (!nv)
            return;
        av->v = nv;
        av->cap = nc;
    }
    copy = (char *)malloc(strlen(s) + 1);
    if (!copy)
        return;
    strcpy(copy, s);
    av->v[av->n++] = copy;
    av->v[av->n] = NULL;
}

static void pav_push_words(PArgVec *av, const char *s)
{
    const char *p = s;
    if (!s)
        return;
    while (*p) {
        const char *st;
        char *w;
        size_t len;
        while (*p && isspace((unsigned char)*p))
            p++;
        if (!*p)
            break;
        st = p;
        while (*p && !isspace((unsigned char)*p))
            p++;
        len = (size_t)(p - st);
        w = (char *)malloc(len + 1);
        if (!w)
            return;
        memcpy(w, st, len);
        w[len] = '\0';
        pav_push(av, w);
        free(w);
    }
}

static void pav_free(PArgVec *av)
{
    uint32_t i;
    for (i = 0; i < av->n; i++)
        free(av->v[i]);
    free(av->v);
    av->v = NULL;
    av->n = av->cap = 0;
}

static int pkg_copy_file(const char *src, const char *dst)
{
    size_t len = 0;
    char *data = cli_readfile(src, &len);
    int ok;
    if (!data)
        return 0;
    ok = cli_writefile(dst, data, len);
    free(data);
    return ok;
}

static const char *path_basename(const char *p)
{
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

static void copy_dir_ext(const char *src_dir, const char *dst_dir, const char *ext,
                         Buf *list_json, Buf *list_cmake, const char *rel_prefix)
{
    int n = 0, i;
    char **names = cli_listdir(src_dir, &n);
    for (i = 0; names && i < n; i++) {
        char sp[CLI_MAXPATH], dp[CLI_MAXPATH], rel[CLI_MAXPATH];
        if (!cli_endswith(names[i], ext))
            continue;
        snprintf(sp, sizeof sp, "%s/%s", src_dir, names[i]);
        snprintf(dp, sizeof dp, "%s/%s", dst_dir, names[i]);
        if (pkg_copy_file(sp, dp)) {
            snprintf(rel, sizeof rel, "%s/%s", rel_prefix, names[i]);
            if (list_json) {
                if (list_json->n > 0)
                    buf_add(list_json, ",\n    ", 6);
                else
                    buf_add(list_json, "    ", 4);
                json_quote(list_json, rel, strlen(rel));
            }
            if (list_cmake) {
                buf_add(list_cmake, "  ", 2);
                buf_add(list_cmake, rel, strlen(rel));
                buf_add(list_cmake, "\n", 1);
            }
        }
    }
    cli_freelist(names, n);
}

static TorkKitConfig kit_config_for(const AotBuildOpt *opt)
{
    if (!opt->release)
        return TORK_KIT_DEBUG;
    return opt->modding ? TORK_KIT_RELEASE_MODDING : TORK_KIT_RELEASE;
}

/* ---- portable-c99 (--kind c-project) ---- */

static int package_c_project(const TorkPackagerInput *in)
{
    char outdir[CLI_MAXPATH], srcdir[CLI_MAXPATH], ltdir[CLI_MAXPATH], incdir[CLI_MAXPATH];
    char sp[CLI_MAXPATH], dp[CLI_MAXPATH], rel[CLI_MAXPATH];
    int no_compiler = (in->opt->release && !in->opt->modding);
    Buf jsrc = {0}, csrc = {0}, json = {0}, cmake = {0};
    uint32_t i;
    int has_main = 0;

    snprintf(outdir, sizeof outdir, "%s", in->out_path);
    snprintf(srcdir, sizeof srcdir, "%s/src", outdir);
    snprintf(ltdir, sizeof ltdir, "%s/src/libtork", outdir);
    snprintf(incdir, sizeof incdir, "%s/include", outdir);
    if (!cli_mkdirs(srcdir) || !cli_mkdirs(ltdir) || !cli_mkdirs(incdir)) {
        fprintf(stderr, "tork build --aot: cannot create c-project directory %s\n", outdir);
        return 2;
    }

    /* Copy headers (pure ISO C99, zero POSIX). */
    snprintf(sp, sizeof sp, "%s/libtork/include", in->root);
    copy_dir_ext(sp, incdir, ".h", NULL, NULL, "include");
    snprintf(sp, sizeof sp, "%s/libtork/src/vm", in->root);
    copy_dir_ext(sp, incdir, ".h", NULL, NULL, "include");
    snprintf(sp, sizeof sp, "%s/libtork/src/lib", in->root);
    copy_dir_ext(sp, incdir, ".h", NULL, NULL, "include");
    snprintf(sp, sizeof sp, "%s/libtork/src/bytecode", in->root);
    copy_dir_ext(sp, incdir, ".h", NULL, NULL, "include");
    if (!no_compiler) {
        snprintf(sp, sizeof sp, "%s/libtork/src/compiler", in->root);
        copy_dir_ext(sp, incdir, ".h", NULL, NULL, "include");
        snprintf(sp, sizeof sp, "%s/libtork/src/compiler/tools", in->root);
        snprintf(dp, sizeof dp, "%s/tools", incdir);
        if (!cli_mkdirs(dp))
            return 2;
        copy_dir_ext(sp, dp, ".def", NULL, NULL, "include/tools");
    }
    snprintf(sp, sizeof sp, "%s/toolchain/aot/runtime/tork_aot.h", in->root);
    snprintf(dp, sizeof dp, "%s/tork_aot.h", incdir);
    (void)pkg_copy_file(sp, dp);
    snprintf(sp, sizeof sp, "%s/hosts/torkhost/include/tork_host.h", in->root);
    snprintf(dp, sizeof dp, "%s/tork_host.h", incdir);
    (void)pkg_copy_file(sp, dp);
    if (in->header_path && cli_isfile(in->header_path)) {
        snprintf(dp, sizeof dp, "%s/%s", incdir, path_basename(in->header_path));
        (void)pkg_copy_file(in->header_path, dp);
    }

    /* Copy libtork C99 runtime sources. */
    snprintf(sp, sizeof sp, "%s/libtork/src/vm", in->root);
    copy_dir_ext(sp, ltdir, ".c", &jsrc, &csrc, "src/libtork");
    snprintf(sp, sizeof sp, "%s/libtork/src/lib", in->root);
    copy_dir_ext(sp, ltdir, ".c", &jsrc, &csrc, "src/libtork");
    if (!no_compiler) {
        snprintf(sp, sizeof sp, "%s/libtork/src/compiler", in->root);
        copy_dir_ext(sp, ltdir, ".c", &jsrc, &csrc, "src/libtork");
    }
    snprintf(sp, sizeof sp, "%s/build/make/libtork/stdlib_table.c", in->root);
    snprintf(dp, sizeof dp, "%s/stdlib_table.c", ltdir);
    if (pkg_copy_file(sp, dp)) {
        const char *r = "src/libtork/stdlib_table.c";
        if (jsrc.n > 0) buf_add(&jsrc, ",\n    ", 6); else buf_add(&jsrc, "    ", 4);
        json_quote(&jsrc, r, strlen(r));
        buf_add(&csrc, "  ", 2); buf_add(&csrc, r, strlen(r)); buf_add(&csrc, "\n", 1);
    }

    /* Copy AOT runtime & standard hybrid host. */
    snprintf(sp, sizeof sp, "%s/toolchain/aot/runtime/tork_aot_rt.c", in->root);
    snprintf(dp, sizeof dp, "%s/tork_aot_rt.c", srcdir);
    if (pkg_copy_file(sp, dp)) {
        const char *r = "src/tork_aot_rt.c";
        buf_add(&jsrc, ",\n    ", 6); json_quote(&jsrc, r, strlen(r));
        buf_add(&csrc, "  ", 2); buf_add(&csrc, r, strlen(r)); buf_add(&csrc, "\n", 1);
    }
    snprintf(sp, sizeof sp, "%s/hosts/torkhost/src/tork_host.c", in->root);
    snprintf(dp, sizeof dp, "%s/tork_host.c", srcdir);
    if (pkg_copy_file(sp, dp)) {
        const char *r = "src/tork_host.c";
        buf_add(&jsrc, ",\n    ", 6); json_quote(&jsrc, r, strlen(r));
        buf_add(&csrc, "  ", 2); buf_add(&csrc, r, strlen(r)); buf_add(&csrc, "\n", 1);
    }

    /* Copy emitted AOT module C files (and main harness if present). */
    for (i = 0; i < in->ncfiles; i++) {
        const char *bn = path_basename(in->cfiles[i]);
        snprintf(dp, sizeof dp, "%s/%s", srcdir, bn);
        if (!pkg_copy_file(in->cfiles[i], dp)) {
            fprintf(stderr, "tork build --aot: cannot copy %s into c-project\n", in->cfiles[i]);
            goto fail;
        }
        if (strcmp(bn, "tork_aot_main.c") == 0) {
            has_main = 1;
            continue;
        }
        snprintf(rel, sizeof rel, "src/%s", bn);
        buf_add(&jsrc, ",\n    ", 6); json_quote(&jsrc, rel, strlen(rel));
        buf_add(&csrc, "  ", 2); buf_add(&csrc, rel, strlen(rel)); buf_add(&csrc, "\n", 1);
    }

    /* Emit sources.json */
    buf_add(&json, "{\n  \"format\": \"tork-c-project-v1\",\n  \"torkVersion\": ", 51);
    json_quote(&json, TORK_VERSION, strlen(TORK_VERSION));
    buf_add(&json, ",\n  \"product\": ", 15);
    json_quote(&json, in->product, strlen(in->product));
    buf_add(&json, ",\n  \"cStandard\": \"c99\",\n  \"posixRequired\": false,\n  \"defines\": [", 64);
    if (no_compiler)
        buf_add(&json, "\"TORK_NO_COMPILER\"", 18);
    buf_add(&json, "],\n  \"includeDirs\": [\"include\"],\n  \"librarySources\": [\n", 55);
    buf_add(&json, jsrc.p, jsrc.n);
    buf_add(&json, "\n  ]", 4);
    if (has_main)
        buf_add(&json, ",\n  \"entrySource\": \"src/tork_aot_main.c\"", 40);
    buf_add(&json, "\n}\n", 3);
    snprintf(dp, sizeof dp, "%s/sources.json", outdir);
    if (!cli_writefile(dp, json.p, json.n))
        goto fail;

    /* Emit portable CMakeLists.txt */
    {
        char hdr[512];
        snprintf(hdr, sizeof hdr,
                 "cmake_minimum_required(VERSION 3.16)\n"
                 "project(%s C)\n"
                 "set(CMAKE_C_STANDARD 99)\n"
                 "set(CMAKE_C_STANDARD_REQUIRED ON)\n"
                 "set(CMAKE_C_EXTENSIONS OFF)\n"
                 "add_library(%s_lib STATIC\n",
                 in->product, in->product);
        buf_add(&cmake, hdr, strlen(hdr));
        buf_add(&cmake, csrc.p, csrc.n);
        snprintf(hdr, sizeof hdr,
                 ")\n"
                 "target_include_directories(%s_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)\n",
                 in->product);
        buf_add(&cmake, hdr, strlen(hdr));
        if (no_compiler) {
            snprintf(hdr, sizeof hdr, "target_compile_definitions(%s_lib PUBLIC TORK_NO_COMPILER)\n", in->product);
            buf_add(&cmake, hdr, strlen(hdr));
        }
        if (has_main) {
            snprintf(hdr, sizeof hdr,
                     "add_executable(%s src/tork_aot_main.c)\n"
                     "target_link_libraries(%s PRIVATE %s_lib m)\n",
                     in->product, in->product, in->product);
            buf_add(&cmake, hdr, strlen(hdr));
        }
    }
    snprintf(dp, sizeof dp, "%s/CMakeLists.txt", outdir);
    if (!cli_writefile(dp, cmake.p, cmake.n))
        goto fail;

    buf_free(&jsrc);
    buf_free(&csrc);
    buf_free(&json);
    buf_free(&cmake);
    return 0;

fail:
    buf_free(&jsrc);
    buf_free(&csrc);
    buf_free(&json);
    buf_free(&cmake);
    return 2;
}

/* ---- Single non-composite target link / archive ---- */

static int build_single_target(const TorkPackagerInput *in, const TorkTargetProfile *p,
                               TorkBuildKind kind, const char *out_path,
                               int bundle_kit_into_lib)
{
    TorkResolvedTool tool;
    TorkKitPaths kit;
    TorkKitConfig kcfg = kit_config_for(in->opt);
    char **objs = NULL;
    char extra_cflags[512];
    int no_compiler = (kcfg == TORK_KIT_RELEASE);
    int rc = 2;
    uint32_t i;

    if (!tork_target_resolve_tool(p, &tool)) {
        fprintf(stderr, "tork build --aot: target '%s' toolchain unavailable: %s\n", p->id, tool.hint);
        return 2;
    }
    if (tork_kit_ensure(in->root, p, kcfg, 0, &kit) != 0)
        return 2;

    extra_cflags[0] = '\0';
    if (p->default_cflags && p->default_cflags[0])
        snprintf(extra_cflags, sizeof extra_cflags, "%s", p->default_cflags);
    if (kind == TORK_KIND_SHARED && (!p->default_cflags || !strstr(p->default_cflags, "-fPIC"))) {
        size_t l = strlen(extra_cflags);
        snprintf(extra_cflags + l, sizeof extra_cflags - l, "%s-fPIC", l ? " " : "");
    }
    if (no_compiler) {
        size_t l = strlen(extra_cflags);
        snprintf(extra_cflags + l, sizeof extra_cflags - l, "%s-DTORK_NO_COMPILER", l ? " " : "");
    }
    if (strcmp(p->os, "web") == 0 || strcmp(p->os, "ios") == 0) {
        size_t l = strlen(extra_cflags);
        snprintf(extra_cflags + l, sizeof extra_cflags - l, "%s-DTORK_AOT_NO_OS_BATTERIES", l ? " " : "");
    }

    objs = (char **)calloc(in->ncfiles ? in->ncfiles : 1, sizeof(char *));
    if (!objs)
        return 2;

    if (aot_compile_shards_for_target(in->root, in->cdir, in->cfiles, in->ncfiles,
                                      p->id, tool.cc, tool.sysroot, kit.incdir,
                                      extra_cflags, in->opt, objs) != 0) {
        goto cleanup;
    }

    if (kind == TORK_KIND_LIB) {
        if (bundle_kit_into_lib && tool.libtool[0]) {
            PArgVec av = {0};
            (void)remove(out_path);
            pav_push(&av, tool.libtool);
            pav_push(&av, "-static");
            pav_push(&av, "-o");
            pav_push(&av, out_path);
            for (i = 0; i < in->ncfiles; i++)
                pav_push(&av, objs[i]);
            pav_push(&av, kit.libaot);
            pav_push(&av, kit.libhost);
            for (i = 0; i < sizeof(PKG_BATTERIES) / sizeof(PKG_BATTERIES[0]); i++) {
                char blib[CLI_MAXPATH];
                snprintf(blib, sizeof blib, "%s/libtork_%s.a", kit.libdir, PKG_BATTERIES[i]);
                if (cli_isfile(blib))
                    pav_push(&av, blib);
            }
            pav_push(&av, kit.libtork);
            rc = tork_run_sync(av.v);
            pav_free(&av);
        } else {
            PArgVec av = {0};
            (void)remove(out_path);
            pav_push_words(&av, tool.ar[0] ? tool.ar : "ar");
            pav_push(&av, "rcs");
            pav_push(&av, out_path);
            for (i = 0; i < in->ncfiles; i++)
                pav_push(&av, objs[i]);
            rc = tork_run_sync(av.v);
            pav_free(&av);
        }
        if (rc != 0) {
            fprintf(stderr, "tork build --aot: archiver failed for %s\n", out_path);
            rc = 2;
        }
    } else if (kind == TORK_KIND_SHARED) {
        PArgVec av = {0};
        pav_push_words(&av, tool.cc);
        if (tool.sysroot[0]) {
            pav_push(&av, "-isysroot");
            pav_push(&av, tool.sysroot);
        }
        pav_push(&av, "-shared");
        if (strcmp(p->os, "macos") == 0) {
            char iname[CLI_MAXPATH];
            snprintf(iname, sizeof iname, "@rpath/%s", path_basename(out_path));
            pav_push(&av, "-install_name");
            pav_push(&av, iname);
        }
        for (i = 0; i < in->ncfiles; i++)
            pav_push(&av, objs[i]);
        pav_push(&av, kit.libaot);
        pav_push(&av, kit.libhost);
        for (i = 0; i < sizeof(PKG_BATTERIES) / sizeof(PKG_BATTERIES[0]); i++) {
            char blib[CLI_MAXPATH];
            snprintf(blib, sizeof blib, "%s/libtork_%s.a", kit.libdir, PKG_BATTERIES[i]);
            if (cli_isfile(blib))
                pav_push(&av, blib);
        }
        pav_push(&av, kit.libtork);
        if (p->default_ldflags && p->default_ldflags[0])
            pav_push_words(&av, p->default_ldflags);
        pav_push(&av, "-o");
        pav_push(&av, out_path);
        rc = tork_run_sync(av.v);
        pav_free(&av);
        if (rc != 0) {
            fprintf(stderr, "tork build --aot: shared link failed for %s\n", out_path);
            rc = 2;
        }
    } else {
        /* EXE or WEB */
        PArgVec av = {0};
        const char *extra_ld = getenv("TORK_AOT_CFLAGS");
        pav_push_words(&av, tool.cc);
        if (tool.sysroot[0]) {
            pav_push(&av, "-isysroot");
            pav_push(&av, tool.sysroot);
        }
        if (in->opt->release)
            pav_push(&av, "-O3");
        if (extra_ld && *extra_ld && strcmp(p->os, "web") != 0 && strcmp(p->os, "ios") != 0)
            pav_push_words(&av, extra_ld);
        for (i = 0; i < in->ncfiles; i++)
            pav_push(&av, objs[i]);
        pav_push(&av, kit.libaot);
        pav_push(&av, kit.libhost);
        for (i = 0; i < sizeof(PKG_BATTERIES) / sizeof(PKG_BATTERIES[0]); i++) {
            char blib[CLI_MAXPATH];
            snprintf(blib, sizeof blib, "%s/libtork_%s.a", kit.libdir, PKG_BATTERIES[i]);
            if (cli_isfile(blib))
                pav_push(&av, blib);
        }
        pav_push(&av, kit.libtork);
        if (p->default_ldflags && p->default_ldflags[0])
            pav_push_words(&av, p->default_ldflags);
        pav_push(&av, "-o");
        pav_push(&av, out_path);
        rc = tork_run_sync(av.v);
        pav_free(&av);
        if (rc != 0) {
            fprintf(stderr, "tork build --aot: linker failed for %s (%s)\n", out_path, p->id);
            rc = 2;
        }
    }

cleanup:
    if (objs) {
        for (i = 0; i < in->ncfiles; i++)
            free(objs[i]);
        free(objs);
    }
    return rc;
}

/* ---- Apple XCFramework packager (`--target ios|macos --kind xcframework`) ---- */

static void remove_dir_recursive(const char *dir)
{
    int n = 0, i;
    char **names = cli_listdir(dir, &n);
    for (i = 0; names && i < n; i++) {
        char p[CLI_MAXPATH];
        snprintf(p, sizeof p, "%s/%s", dir, names[i]);
        if (cli_isdir(p)) {
            remove_dir_recursive(p);
#if !defined(_WIN32)
            (void)rmdir(p);
#endif
        } else {
            (void)remove(p);
        }
    }
    cli_freelist(names, n);
}

static int package_xcframework(const TorkPackagerInput *in, const TorkTargetProfile *p)
{
    const TorkTargetProfile *slices[2];
    int nslices = 0, s;
    TorkResolvedTool tool;
    char stage[CLI_MAXPATH], hdrdir[CLI_MAXPATH], slice_lib[2][CLI_MAXPATH];
    char dst[CLI_MAXPATH], src[CLI_MAXPATH], mm_path[CLI_MAXPATH];
    Buf mm = {0};
    PArgVec av = {0};
    int rc = 2;

    if (p->is_composite) {
        slices[0] = tork_target_find(p->subtargets[0]);
        slices[1] = tork_target_find(p->subtargets[1]);
        nslices = 2;
    } else {
        slices[0] = p;
        nslices = 1;
    }
    if (!slices[0] || !tork_target_resolve_tool(slices[0], &tool) || !tool.xcodebuild[0]) {
        fprintf(stderr, "tork build --aot: xcodebuild not available for --kind xcframework\n");
        return 2;
    }

    snprintf(stage, sizeof stage, "%s/xcf_stage", in->cdir);
    snprintf(hdrdir, sizeof hdrdir, "%s/include", stage);
    if (!cli_mkdirs(hdrdir))
        return 2;

    /* Copy umbrella headers + module.modulemap */
    snprintf(src, sizeof src, "%s/libtork/include/tork.h", in->root);
    snprintf(dst, sizeof dst, "%s/tork.h", hdrdir);
    (void)pkg_copy_file(src, dst);
    snprintf(src, sizeof src, "%s/libtork/include/tork_lib.h", in->root);
    snprintf(dst, sizeof dst, "%s/tork_lib.h", hdrdir);
    (void)pkg_copy_file(src, dst);
    snprintf(src, sizeof src, "%s/hosts/torkhost/include/tork_host.h", in->root);
    snprintf(dst, sizeof dst, "%s/tork_host.h", hdrdir);
    (void)pkg_copy_file(src, dst);
    if (in->header_path && cli_isfile(in->header_path)) {
        snprintf(dst, sizeof dst, "%s/%s", hdrdir, path_basename(in->header_path));
        (void)pkg_copy_file(in->header_path, dst);
    }

    {
        char line[512];
        snprintf(line, sizeof line, "module %s {\n", in->product);
        buf_add(&mm, line, strlen(line));
        if (in->header_path && cli_isfile(in->header_path)) {
            snprintf(line, sizeof line, "    header \"%s\"\n", path_basename(in->header_path));
            buf_add(&mm, line, strlen(line));
        }
        buf_add(&mm, "    header \"tork.h\"\n    header \"tork_host.h\"\n    export *\n}\n", 61);
        snprintf(mm_path, sizeof mm_path, "%s/module.modulemap", hdrdir);
        if (!cli_writefile(mm_path, mm.p, mm.n)) {
            buf_free(&mm);
            return 2;
        }
        buf_free(&mm);
    }

    /* Build bundled static archive per slice. */
    for (s = 0; s < nslices; s++) {
        char sdir[CLI_MAXPATH];
        snprintf(sdir, sizeof sdir, "%s/%s", stage, slices[s]->id);
        if (!cli_mkdirs(sdir))
            return 2;
        snprintf(slice_lib[s], sizeof slice_lib[s], "%s/lib%s.a", sdir, in->product);
        if (build_single_target(in, slices[s], TORK_KIND_LIB, slice_lib[s], 1) != 0)
            return 2;
    }

    /* Remove any existing .xcframework at output path before xcodebuild creates it. */
    if (cli_isdir(in->out_path)) {
        remove_dir_recursive(in->out_path);
#if !defined(_WIN32)
        (void)rmdir(in->out_path);
#endif
    }

    pav_push(&av, tool.xcodebuild);
    pav_push(&av, "-create-xcframework");
    for (s = 0; s < nslices; s++) {
        pav_push(&av, "-library");
        pav_push(&av, slice_lib[s]);
        pav_push(&av, "-headers");
        pav_push(&av, hdrdir);
    }
    pav_push(&av, "-output");
    pav_push(&av, in->out_path);
    rc = tork_run_sync(av.v);
    pav_free(&av);
    if (rc != 0) {
        fprintf(stderr, "tork build --aot: xcodebuild -create-xcframework failed\n");
        return 2;
    }
    return 0;
}

/* ---- macOS universal lipo packager (`--target macos`) ---- */

static int package_macos_universal(const TorkPackagerInput *in, const TorkTargetProfile *p,
                                   TorkBuildKind kind)
{
    const TorkTargetProfile *p0 = tork_target_find(p->subtargets[0]);
    const TorkTargetProfile *p1 = tork_target_find(p->subtargets[1]);
    TorkResolvedTool tool;
    char s0[CLI_MAXPATH], s1[CLI_MAXPATH];
    PArgVec av = {0};
    int rc;

    if (!p0 || !p1 || !tork_target_resolve_tool(p0, &tool) || !tool.lipo[0]) {
        fprintf(stderr, "tork build --aot: lipo not available for universal macOS build\n");
        return 2;
    }
    snprintf(s0, sizeof s0, "%s/slice_arm64", in->cdir);
    snprintf(s1, sizeof s1, "%s/slice_x64", in->cdir);
    if (build_single_target(in, p0, kind, s0, 0) != 0)
        return 2;
    if (build_single_target(in, p1, kind, s1, 0) != 0)
        return 2;

    (void)remove(in->out_path);
    pav_push(&av, tool.lipo);
    pav_push(&av, "-create");
    pav_push(&av, s0);
    pav_push(&av, s1);
    pav_push(&av, "-output");
    pav_push(&av, in->out_path);
    rc = tork_run_sync(av.v);
    pav_free(&av);
    (void)remove(s0);
    (void)remove(s1);
    if (rc != 0) {
        fprintf(stderr, "tork build --aot: lipo failed for %s\n", in->out_path);
        return 2;
    }

    if ((kind == TORK_KIND_EXE || kind == TORK_KIND_SHARED) && tool.codesign[0]) {
        PArgVec cs = {0};
        pav_push(&cs, tool.codesign);
        pav_push(&cs, "--force");
        pav_push(&cs, "--sign");
        pav_push(&cs, "-");
        pav_push(&cs, in->out_path);
        (void)tork_run_sync(cs.v);
        pav_free(&cs);
    }
    return 0;
}

/* ---- Main packager dispatch ---- */

int tork_packager_build(const TorkPackagerInput *in)
{
    const char *tid = (in->opt->target && in->opt->target[0]) ? in->opt->target : tork_target_host_id();
    const TorkTargetProfile *p = tork_target_find(tid);
    TorkBuildKind kind;
    unsigned int kbit;

    if (!p) {
        fprintf(stderr, "tork build --aot: unknown target '%s' (run `tork targets`)\n", tid);
        return 2;
    }
    kind = in->opt->kind ? (TorkBuildKind)in->opt->kind : p->default_kind;
    kbit = (kind == TORK_KIND_EXE) ? TORK_KM_EXE
         : (kind == TORK_KIND_LIB) ? TORK_KM_LIB
         : (kind == TORK_KIND_SHARED) ? TORK_KM_SHARED
         : (kind == TORK_KIND_XCFRAMEWORK) ? TORK_KM_XCFRAMEWORK
         : (kind == TORK_KIND_WEB) ? TORK_KM_WEB
         : (kind == TORK_KIND_CPROJECT) ? TORK_KM_CPROJECT : 0;
    if ((p->kinds_mask & kbit) == 0) {
        fprintf(stderr, "tork build --aot: --kind %s is not supported for target '%s'\n",
                tork_kind_name(kind), p->id);
        return 2;
    }

    if (kind == TORK_KIND_CPROJECT)
        return package_c_project(in);
    if (kind == TORK_KIND_XCFRAMEWORK)
        return package_xcframework(in, p);
    if (p->is_composite && strcmp(p->id, "macos") == 0)
        return package_macos_universal(in, p, kind);
    if (p->is_composite) {
        /* Composite android / ios lib: build each subtarget into <out>/<subtarget>/ */
        int s;
        for (s = 0; s < 2; s++) {
            const TorkTargetProfile *sp = tork_target_find(p->subtargets[s]);
            char sdir[CLI_MAXPATH], sout[CLI_MAXPATH];
            if (!sp) continue;
            snprintf(sdir, sizeof sdir, "%s/%s", in->out_path, sp->id);
            if (!cli_mkdirs(sdir))
                return 2;
            snprintf(sout, sizeof sout, "%s/%s%s%s", sdir,
                     kind == TORK_KIND_SHARED ? sp->shared_prefix : sp->lib_prefix,
                     in->product,
                     kind == TORK_KIND_SHARED ? sp->shared_ext : sp->lib_ext);
            if (build_single_target(in, sp, kind, sout, 0) != 0)
                return 2;
        }
        return 0;
    }
    return build_single_target(in, p, kind, in->out_path, 0);
}
