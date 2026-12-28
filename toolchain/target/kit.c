/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Target kits (`tork kit build|list|clean`): builds and caches per-target
** libtork.a (-DTORK_NO_COMPILER for release), libtork_aot.a, libtorkhost.a,
** battery archives, headers, and kit.json under $TORK_HOME/kits/.
*/
#if !defined(_WIN32)
#define _XOPEN_SOURCE 700
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif
#endif

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "tork.h"
#include "target.h"

#define TORK_KIT_ABI_TAG "tork-kit-v1"

static const char *const KIT_BATTERIES[] = {
    "foundation", "math", "concurrency", "testing", "logging", "inspect", "system", "io"
};

/* ---- Dynamic argv helper ---- */

typedef struct KArgVec {
    char **v;
    uint32_t n;
    uint32_t cap;
} KArgVec;

static void kav_push(KArgVec *av, const char *s)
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

static void kav_push_words(KArgVec *av, const char *s)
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
        kav_push(av, w);
        free(w);
    }
}

static void kav_free(KArgVec *av)
{
    uint32_t i;
    for (i = 0; i < av->n; i++)
        free(av->v[i]);
    free(av->v);
    av->v = NULL;
    av->n = av->cap = 0;
}

static void kit_hash_file(AotSha256 *ctx, const char *path)
{
    size_t len = 0;
    char *data = cli_readfile(path, &len);
    if (data) {
        aot_sha256_update(ctx, data, len);
        free(data);
    }
    aot_sha256_update(ctx, "\0", 1);
}

static void kit_hash_dir_c(AotSha256 *ctx, const char *dir)
{
    int n = 0, i;
    char **names = cli_listdir(dir, &n);
    for (i = 0; names && i < n; i++) {
        if (cli_endswith(names[i], ".c") || cli_endswith(names[i], ".h") || cli_endswith(names[i], ".def")) {
            char p[CLI_MAXPATH];
            snprintf(p, sizeof p, "%s/%s", dir, names[i]);
            aot_sha256_update(ctx, names[i], strlen(names[i]) + 1);
            kit_hash_file(ctx, p);
        }
    }
    cli_freelist(names, n);
}

static int copy_file_bytes(const char *src, const char *dst)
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

static int kit_detect_cores(void)
{
#if !defined(_WIN32) && defined(_SC_NPROCESSORS_ONLN)
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if (n >= 1 && n <= 16)
        return (int)n;
#endif
    return 4;
}

typedef struct KitCompileUnit {
    char src[CLI_MAXPATH];
    char obj[CLI_MAXPATH];
    char extra_inc[512];
    int pid;
} KitCompileUnit;

static int kit_compile_units(const TorkTargetProfile *p, const TorkResolvedTool *tool,
                             TorkKitConfig cfg, const char *root,
                             KitCompileUnit *units, size_t nunits, int no_compiler)
{
    int max_jobs = kit_detect_cores();
    size_t next_idx = 0, i;
    int active = 0, failed = 0;

    if (nunits == 0)
        return 0;

#if !defined(_WIN32)
    while (next_idx < nunits || active > 0) {
        while (!failed && active < max_jobs && next_idx < nunits) {
            size_t ui = next_idx++;
            KArgVec av = {0};
            char inc[CLI_MAXPATH];
            pid_t pid;

            kav_push_words(&av, tool->cc);
            kav_push(&av, "-std=c99");
            kav_push(&av, "-Wall");
            kav_push(&av, "-Wextra");
            kav_push(&av, "-pedantic");
            if (cfg == TORK_KIT_DEBUG) {
                kav_push(&av, "-O1");
                kav_push(&av, "-g");
            } else {
                kav_push(&av, "-O2");
            }
            if (no_compiler)
                kav_push(&av, "-DTORK_NO_COMPILER");
            if (tool->sysroot[0]) {
                kav_push(&av, "-isysroot");
                kav_push(&av, tool->sysroot);
            }
            if (p->default_cflags && p->default_cflags[0])
                kav_push_words(&av, p->default_cflags);

            snprintf(inc, sizeof inc, "-I%s/libtork/include", root); kav_push(&av, inc);
            snprintf(inc, sizeof inc, "-I%s/libtork/src/vm", root); kav_push(&av, inc);
            snprintf(inc, sizeof inc, "-I%s/libtork/src/bytecode", root); kav_push(&av, inc);
            snprintf(inc, sizeof inc, "-I%s/toolchain/aot/runtime", root); kav_push(&av, inc);
            snprintf(inc, sizeof inc, "-I%s/hosts/torkhost/include", root); kav_push(&av, inc);
            if (units[ui].extra_inc[0])
                kav_push_words(&av, units[ui].extra_inc);
            kav_push(&av, "-c");
            kav_push(&av, units[ui].src);
            kav_push(&av, "-o");
            kav_push(&av, units[ui].obj);

            pid = fork();
            if (pid == 0) {
                execvp(av.v[0], av.v);
                _exit(127);
            }
            kav_free(&av);
            if (pid < 0) {
                failed = 1;
                break;
            }
            units[ui].pid = (int)pid;
            active++;
        }
        if (active > 0) {
            int st = 0;
            pid_t done = waitpid(-1, &st, 0);
            if (done < 0) {
                if (errno == EINTR)
                    continue;
                failed = 1;
                break;
            }
            active--;
            for (i = 0; i < nunits; i++) {
                if (units[i].pid == (int)done) {
                    units[i].pid = -1;
                    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0)
                        failed = 1;
                    break;
                }
            }
        } else if (failed) {
            break;
        }
    }
    return failed ? 1 : 0;
#else
    (void)p; (void)tool; (void)cfg; (void)root; (void)units; (void)no_compiler;
    (void)max_jobs; (void)next_idx; (void)i; (void)active; (void)failed;
    return 1;
#endif
}

static int kit_archive(const TorkResolvedTool *tool, const char *out_a,
                       const KitCompileUnit *units, size_t start, size_t count)
{
    KArgVec av = {0};
    size_t i;
    int rc;
    (void)remove(out_a);
    kav_push_words(&av, tool->ar[0] ? tool->ar : "ar");
    kav_push(&av, "rcs");
    kav_push(&av, out_a);
    for (i = 0; i < count; i++)
        kav_push(&av, units[start + i].obj);
    rc = tork_run_sync(av.v);
    kav_free(&av);
    return rc;
}

static void add_dir_units(const char *dir, const char *objdir, const char *prefix,
                          const char *extra_inc,
                          KitCompileUnit **arr, size_t *n, size_t *cap)
{
    int count = 0, i;
    char **names = cli_listdir(dir, &count);
    for (i = 0; names && i < count; i++) {
        KitCompileUnit *u;
        if (!cli_endswith(names[i], ".c"))
            continue;
        if (*n >= *cap) {
            size_t nc = *cap ? (*cap) * 2 : 64;
            KitCompileUnit *na = (KitCompileUnit *)realloc(*arr, nc * sizeof(KitCompileUnit));
            if (!na)
                break;
            *arr = na;
            *cap = nc;
        }
        u = &(*arr)[(*n)++];
        memset(u, 0, sizeof *u);
        u->pid = -1;
        snprintf(u->src, sizeof u->src, "%s/%s", dir, names[i]);
        snprintf(u->obj, sizeof u->obj, "%s/%s_%s.o", objdir, prefix, names[i]);
        if (extra_inc)
            snprintf(u->extra_inc, sizeof u->extra_inc, "%s", extra_inc);
    }
    cli_freelist(names, count);
}

static void add_one_unit(const char *src, const char *obj, const char *extra_inc,
                         KitCompileUnit **arr, size_t *n, size_t *cap)
{
    KitCompileUnit *u;
    if (*n >= *cap) {
        size_t nc = *cap ? (*cap) * 2 : 64;
        KitCompileUnit *na = (KitCompileUnit *)realloc(*arr, nc * sizeof(KitCompileUnit));
        if (!na)
            return;
        *arr = na;
        *cap = nc;
    }
    u = &(*arr)[(*n)++];
    memset(u, 0, sizeof *u);
    u->pid = -1;
    snprintf(u->src, sizeof u->src, "%s", src);
    snprintf(u->obj, sizeof u->obj, "%s", obj);
    if (extra_inc)
        snprintf(u->extra_inc, sizeof u->extra_inc, "%s", extra_inc);
}

static void compute_kit_hash(const char *root, const TorkTargetProfile *p,
                             const TorkResolvedTool *tool, TorkKitConfig cfg,
                             char hex[65])
{
    AotSha256 ctx;
    uint8_t digest[32];
    char path[CLI_MAXPATH];
    const char *cfg_name = tork_kit_config_name(cfg);
    size_t i;

    aot_sha256_init(&ctx);
    aot_sha256_update(&ctx, TORK_KIT_ABI_TAG, strlen(TORK_KIT_ABI_TAG) + 1);
    aot_sha256_update(&ctx, TORK_VERSION, strlen(TORK_VERSION) + 1);
    aot_sha256_update(&ctx, p->id, strlen(p->id) + 1);
    aot_sha256_update(&ctx, cfg_name, strlen(cfg_name) + 1);
    aot_sha256_update(&ctx, tool->version, strlen(tool->version) + 1);
    if (p->default_cflags)
        aot_sha256_update(&ctx, p->default_cflags, strlen(p->default_cflags) + 1);

    snprintf(path, sizeof path, "%s/libtork/include", root); kit_hash_dir_c(&ctx, path);
    snprintf(path, sizeof path, "%s/libtork/src/vm", root); kit_hash_dir_c(&ctx, path);
    snprintf(path, sizeof path, "%s/libtork/src/lib", root); kit_hash_dir_c(&ctx, path);
    if (cfg != TORK_KIT_RELEASE) {
        snprintf(path, sizeof path, "%s/libtork/src/compiler", root);
        kit_hash_dir_c(&ctx, path);
        snprintf(path, sizeof path, "%s/libtork/src/compiler/tools", root);
        kit_hash_dir_c(&ctx, path);
    }
    snprintf(path, sizeof path, "%s/libtork/src/bytecode", root); kit_hash_dir_c(&ctx, path);
    snprintf(path, sizeof path, "%s/build/make/libtork/stdlib_table.c", root); kit_hash_file(&ctx, path);
    for (i = 0; i < sizeof(KIT_BATTERIES) / sizeof(KIT_BATTERIES[0]); i++) {
        const char *b = KIT_BATTERIES[i];
        snprintf(path, sizeof path, "%s/batteries/%s/include", root, b); kit_hash_dir_c(&ctx, path);
        snprintf(path, sizeof path, "%s/batteries/%s/native", root, b); kit_hash_dir_c(&ctx, path);
        snprintf(path, sizeof path, "%s/build/make/batteries/%s/embedded.c", root, b); kit_hash_file(&ctx, path);
    }
    snprintf(path, sizeof path, "%s/toolchain/aot/runtime", root); kit_hash_dir_c(&ctx, path);
    snprintf(path, sizeof path, "%s/hosts/torkhost/include", root); kit_hash_dir_c(&ctx, path);
    snprintf(path, sizeof path, "%s/hosts/torkhost/src", root); kit_hash_dir_c(&ctx, path);

    aot_sha256_final(&ctx, digest);
    aot_sha256_hex(digest, hex);
}

static void copy_dir_headers(const char *src_dir, const char *dst_dir)
{
    int n = 0, i;
    char **names = cli_listdir(src_dir, &n);
    for (i = 0; names && i < n; i++) {
        if (cli_endswith(names[i], ".h")) {
            char sp[CLI_MAXPATH], dp[CLI_MAXPATH];
            snprintf(sp, sizeof sp, "%s/%s", src_dir, names[i]);
            snprintf(dp, sizeof dp, "%s/%s", dst_dir, names[i]);
            (void)copy_file_bytes(sp, dp);
        }
    }
    cli_freelist(names, n);
}

static int kit_is_complete(const char *dir)
{
    static const char *const files[] = {"kit.json", "lib/libtork.a", "lib/libtork_aot.a", "lib/libtorkhost.a"};
    char path[CLI_MAXPATH];
    size_t i;
    for (i = 0; i < sizeof files / sizeof files[0]; i++) {
        snprintf(path, sizeof path, "%s/%s", dir, files[i]);
        if (!cli_isfile(path))
            return 0;
    }
    return 1;
}

/* Puts a kit built in tmp in its place, unless another build got there first. */
static int kit_install(const char *tmp, const char *dir)
{
    if (rename(tmp, dir) == 0)
        return 1;
    if (!kit_is_complete(dir)) { /* what an interrupted build left */
        tork_rm_tree(dir);
        if (rename(tmp, dir) == 0)
            return 1;
    }
    return kit_is_complete(dir);
}

static int ensure_single_kit(const char *root, const TorkTargetProfile *p, TorkKitConfig cfg,
                             int verbose, TorkKitPaths *out)
{
    TorkResolvedTool tool;
    char home[CLI_MAXPATH], hex[65], kit_dir[CLI_MAXPATH], tmp_dir[CLI_MAXPATH], marker[CLI_MAXPATH];
    char obj_dir[CLI_MAXPATH], inc_dir[CLI_MAXPATH], lib_dir[CLI_MAXPATH];
    char stdlib_c[CLI_MAXPATH];
    int no_compiler = (cfg == TORK_KIT_RELEASE);
    KitCompileUnit *units = NULL;
    size_t nunits = 0, capunits = 0;
    size_t libtork_start = 0, libtork_count = 0;
    size_t aot_start = 0, aot_count = 0;
    size_t host_start = 0, host_count = 0;
    size_t bat_starts[16], bat_counts[16];
    size_t bi, ui;
    int rc = 1;

    if (!tork_target_supported(p)) {
        fprintf(stderr, "tork kit: target '%s' is not supported yet\n", p->id);
        return 2;
    }
    if (!p->kit_supported) {
        fprintf(stderr, "tork kit: target '%s' does not use a binary kit\n", p->id);
        return 2;
    }
    if (!tork_target_resolve_tool(p, &tool)) {
        fprintf(stderr, "tork kit: toolchain for '%s' unavailable: %s\n", p->id, tool.hint);
        return 2;
    }

    compute_kit_hash(root, p, &tool, cfg, hex);
    tork_home_dir(home, sizeof home);
    snprintf(kit_dir, sizeof kit_dir, "%s/kits/%s/%s/%s-%.16s",
             home, TORK_VERSION, p->id, tork_kit_config_name(cfg), hex);
    snprintf(inc_dir, sizeof inc_dir, "%s/include", kit_dir);
    snprintf(lib_dir, sizeof lib_dir, "%s/lib", kit_dir);

    if (out) {
        memset(out, 0, sizeof *out);
        snprintf(out->dir, sizeof out->dir, "%s", kit_dir);
        snprintf(out->incdir, sizeof out->incdir, "%s", inc_dir);
        snprintf(out->libdir, sizeof out->libdir, "%s", lib_dir);
        snprintf(out->libtork, sizeof out->libtork, "%s/libtork.a", lib_dir);
        snprintf(out->libaot, sizeof out->libaot, "%s/libtork_aot.a", lib_dir);
        snprintf(out->libhost, sizeof out->libhost, "%s/libtorkhost.a", lib_dir);
        snprintf(out->hash, sizeof out->hash, "%s", hex);
    }

    if (kit_is_complete(kit_dir)) {
        if (verbose)
            printf("kit hit: %s\n", kit_dir);
        return 0;
    }

    snprintf(stdlib_c, sizeof stdlib_c, "%s/build/make/libtork/stdlib_table.c", root);
    if (!cli_isfile(stdlib_c)) {
        fprintf(stderr, "tork kit: missing %s (run `make` in the Tork repository first)\n", stdlib_c);
        return 2;
    }

    snprintf(tmp_dir, sizeof tmp_dir, "%s.tmp%d", kit_dir, cli_pid());
    snprintf(inc_dir, sizeof inc_dir, "%s/include", tmp_dir);
    snprintf(lib_dir, sizeof lib_dir, "%s/lib", tmp_dir);
    snprintf(obj_dir, sizeof obj_dir, "%s/obj", tmp_dir);
    snprintf(marker, sizeof marker, "%s/kit.json", tmp_dir);
    if (!cli_mkdirs(inc_dir) || !cli_mkdirs(lib_dir) || !cli_mkdirs(obj_dir)) {
        fprintf(stderr, "tork kit: cannot create %s\n", tmp_dir);
        tork_rm_tree(tmp_dir);
        return 2;
    }

    /* 1. libtork units */
    libtork_start = nunits;
    {
        char d[CLI_MAXPATH], o[CLI_MAXPATH];
        snprintf(d, sizeof d, "%s/libtork/src/vm", root);
        add_dir_units(d, obj_dir, "vm", NULL, &units, &nunits, &capunits);
        snprintf(d, sizeof d, "%s/libtork/src/lib", root);
        add_dir_units(d, obj_dir, "lib", NULL, &units, &nunits, &capunits);
        if (!no_compiler) {
            snprintf(d, sizeof d, "%s/libtork/src/compiler", root);
            add_dir_units(d, obj_dir, "cmp", NULL, &units, &nunits, &capunits);
        }
        snprintf(o, sizeof o, "%s/stdlib_table.o", obj_dir);
        add_one_unit(stdlib_c, o, NULL, &units, &nunits, &capunits);
    }
    libtork_count = nunits - libtork_start;

    /* 2. libtork_aot units */
    aot_start = nunits;
    {
        char s[CLI_MAXPATH], o[CLI_MAXPATH];
        snprintf(s, sizeof s, "%s/toolchain/aot/runtime/tork_aot_rt.c", root);
        snprintf(o, sizeof o, "%s/tork_aot_rt.o", obj_dir);
        add_one_unit(s, o, NULL, &units, &nunits, &capunits);
    }
    aot_count = nunits - aot_start;

    /* 3. libtorkhost units */
    host_start = nunits;
    {
        char s[CLI_MAXPATH], o[CLI_MAXPATH];
        snprintf(s, sizeof s, "%s/hosts/torkhost/src/tork_host.c", root);
        snprintf(o, sizeof o, "%s/tork_host.o", obj_dir);
        add_one_unit(s, o, NULL, &units, &nunits, &capunits);
    }
    host_count = nunits - host_start;

    /* 4. Battery units (skip OS-bound system/io only if unavailable; compile all portable batteries). */
    for (bi = 0; bi < sizeof(KIT_BATTERIES) / sizeof(KIT_BATTERIES[0]); bi++) {
        const char *b = KIT_BATTERIES[bi];
        char ndir[CLI_MAXPATH], emb[CLI_MAXPATH], eobj[CLI_MAXPATH], binc[512];
        bat_starts[bi] = nunits;
        bat_counts[bi] = 0;
        /* For web-wasm32 and iOS, keep pure-C batteries; skip system/io on iOS/wasm if not needed. */
        if ((strcmp(p->os, "ios") == 0 || strcmp(p->os, "web") == 0) &&
            (strcmp(b, "system") == 0 || strcmp(b, "io") == 0))
            continue;
        snprintf(ndir, sizeof ndir, "%s/batteries/%s/native", root, b);
        snprintf(emb, sizeof emb, "%s/build/make/batteries/%s/embedded.c", root, b);
        if (!cli_isdir(ndir) || !cli_isfile(emb))
            continue;
        if (strcmp(b, "system") == 0)
            snprintf(binc, sizeof binc, "-I%s/batteries/system/include -I%s/batteries/io/include", root, root);
        else
            snprintf(binc, sizeof binc, "-I%s/batteries/%s/include", root, b);
        add_dir_units(ndir, obj_dir, b, binc, &units, &nunits, &capunits);
        snprintf(eobj, sizeof eobj, "%s/%s_embedded.o", obj_dir, b);
        add_one_unit(emb, eobj, binc, &units, &nunits, &capunits);
        bat_counts[bi] = nunits - bat_starts[bi];
    }

    if (verbose)
        printf("building kit %s (%s): compiling %u units...\n",
               p->id, tork_kit_config_name(cfg), (unsigned)nunits);

    if (kit_compile_units(p, &tool, cfg, root, units, nunits, no_compiler) != 0) {
        fprintf(stderr, "tork kit: compilation failed for target '%s'\n", p->id);
        goto cleanup;
    }

    /* Archive static libraries. */
    {
        char a[CLI_MAXPATH];
        snprintf(a, sizeof a, "%s/libtork.a", lib_dir);
        if (kit_archive(&tool, a, units, libtork_start, libtork_count) != 0)
            goto cleanup;
        snprintf(a, sizeof a, "%s/libtork_aot.a", lib_dir);
        if (kit_archive(&tool, a, units, aot_start, aot_count) != 0)
            goto cleanup;
        snprintf(a, sizeof a, "%s/libtorkhost.a", lib_dir);
        if (kit_archive(&tool, a, units, host_start, host_count) != 0)
            goto cleanup;
        for (bi = 0; bi < sizeof(KIT_BATTERIES) / sizeof(KIT_BATTERIES[0]); bi++) {
            if (bat_counts[bi] == 0)
                continue;
            snprintf(a, sizeof a, "%s/libtork_%s.a", lib_dir, KIT_BATTERIES[bi]);
            if (kit_archive(&tool, a, units, bat_starts[bi], bat_counts[bi]) != 0)
                goto cleanup;
        }
    }

    /* Copy headers into kit include/. */
    {
        char src[CLI_MAXPATH], dst[CLI_MAXPATH];
        snprintf(src, sizeof src, "%s/libtork/include", root); copy_dir_headers(src, inc_dir);
        snprintf(src, sizeof src, "%s/libtork/src/vm", root); copy_dir_headers(src, inc_dir);
        snprintf(src, sizeof src, "%s/libtork/src/bytecode", root); copy_dir_headers(src, inc_dir);
        snprintf(src, sizeof src, "%s/toolchain/aot/runtime/tork_aot.h", root);
        snprintf(dst, sizeof dst, "%s/tork_aot.h", inc_dir);
        (void)copy_file_bytes(src, dst);
        snprintf(src, sizeof src, "%s/hosts/torkhost/include/tork_host.h", root);
        snprintf(dst, sizeof dst, "%s/tork_host.h", inc_dir);
        (void)copy_file_bytes(src, dst);
        for (bi = 0; bi < sizeof(KIT_BATTERIES) / sizeof(KIT_BATTERIES[0]); bi++) {
            snprintf(src, sizeof src, "%s/batteries/%s/include", root, KIT_BATTERIES[bi]);
            if (cli_isdir(src))
                copy_dir_headers(src, inc_dir);
        }
    }

    /* Clean intermediate object files to keep the kit compact. */
    for (ui = 0; ui < nunits; ui++)
        (void)remove(units[ui].obj);
#if !defined(_WIN32)
    (void)rmdir(obj_dir);
#endif

    /* kit.json describes the kit; the rename makes it visible. */
    {
        Buf meta = {0};
        const char *cfg_name = tork_kit_config_name(cfg);
        buf_add(&meta, "{\n  \"version\": ", 15);
        json_quote(&meta, TORK_VERSION, strlen(TORK_VERSION));
        buf_add(&meta, ",\n  \"target\": ", 14);
        json_quote(&meta, p->id, strlen(p->id));
        buf_add(&meta, ",\n  \"config\": ", 14);
        json_quote(&meta, cfg_name, strlen(cfg_name));
        buf_add(&meta, ",\n  \"torkNoCompiler\": ", 22);
        buf_add(&meta, no_compiler ? "true" : "false", no_compiler ? 4 : 5);
        buf_add(&meta, ",\n  \"compiler\": ", 16);
        json_quote(&meta, tool.version, strlen(tool.version));
        buf_add(&meta, ",\n  \"hash\": ", 12);
        json_quote(&meta, hex, strlen(hex));
        buf_add(&meta, "\n}\n", 3);
        if (!cli_writefile_atomic(marker, meta.p, meta.n)) {
            buf_free(&meta);
            fprintf(stderr, "tork kit: cannot write %s\n", marker);
            goto cleanup;
        }
        buf_free(&meta);
    }
    if (!kit_install(tmp_dir, kit_dir)) {
        fprintf(stderr, "tork kit: cannot write %s\n", kit_dir);
        goto cleanup;
    }

    if (verbose)
        printf("built kit: %s\n", kit_dir);
    rc = 0;

cleanup:
    if (cli_isdir(tmp_dir))
        tork_rm_tree(tmp_dir);
    free(units);
    return rc;
}

int tork_kit_ensure(const char *root, const TorkTargetProfile *p, TorkKitConfig cfg,
                    int verbose, TorkKitPaths *out)
{
    if (!p)
        return 2;
    if (p->is_composite) {
        int r0 = ensure_single_kit(root, tork_target_find(p->subtargets[0]), cfg, verbose, out);
        int r1 = r0 == 0 ? ensure_single_kit(root, tork_target_find(p->subtargets[1]), cfg, verbose, NULL) : r0;
        return r1;
    }
    return ensure_single_kit(root, p, cfg, verbose, out);
}

int cmd_kit(int argc, char **argv)
{
    char home[CLI_MAXPATH], kits_root[CLI_MAXPATH], root[CLI_MAXPATH];
    tork_home_dir(home, sizeof home);
    snprintf(kits_root, sizeof kits_root, "%s/kits", home);

    if (argc >= 1 && strcmp(argv[0], "clean") == 0) {
        if (cli_isdir(kits_root))
            tork_rm_tree(kits_root);
        tork_clean_sources();
        return 0;
    }

    if (argc >= 1 && strcmp(argv[0], "list") == 0) {
        int json = (argc >= 2 && strcmp(argv[1], "--json") == 0);
        char ver_dir[CLI_MAXPATH];
        int nt = 0, i;
        char **targets;
        Buf jb = {0};
        int first = 1;
        snprintf(ver_dir, sizeof ver_dir, "%s/%s", kits_root, TORK_VERSION);
        targets = cli_isdir(ver_dir) ? cli_listdir(ver_dir, &nt) : NULL;
        if (json) {
            buf_add(&jb, "{\"type\":\"kit.list\",\"data\":{\"kitsRoot\":", 38);
            json_quote(&jb, kits_root, strlen(kits_root));
            buf_add(&jb, ",\"kits\":[", 9);
        }
        for (i = 0; targets && i < nt; i++) {
            char tdir[CLI_MAXPATH];
            int nc = 0, j;
            char **cfgs;
            snprintf(tdir, sizeof tdir, "%s/%s", ver_dir, targets[i]);
            cfgs = cli_isdir(tdir) ? cli_listdir(tdir, &nc) : NULL;
            for (j = 0; cfgs && j < nc; j++) {
                char mpath[CLI_MAXPATH];
                snprintf(mpath, sizeof mpath, "%s/%s/kit.json", tdir, cfgs[j]);
                if (!cli_isfile(mpath))
                    continue;
                if (json) {
                    if (!first)
                        buf_add(&jb, ",", 1);
                    first = 0;
                    buf_add(&jb, "{\"target\":", 10);
                    json_quote(&jb, targets[i], strlen(targets[i]));
                    buf_add(&jb, ",\"entry\":", 9);
                    json_quote(&jb, cfgs[j], strlen(cfgs[j]));
                    buf_add(&jb, "}", 1);
                } else {
                    printf("%-16s %s\n", targets[i], cfgs[j]);
                }
            }
            cli_freelist(cfgs, nc);
        }
        cli_freelist(targets, nt);
        if (json) {
            buf_add(&jb, "]}}\n", 4);
            fwrite(jb.p, 1, jb.n, stdout);
            buf_free(&jb);
        } else if (first) {
            printf("(no kits built yet under %s)\n", kits_root);
        }
        return 0;
    }

    if (argc >= 2 && strcmp(argv[0], "build") == 0) {
        const char *tid = NULL;
        TorkKitConfig cfg = TORK_KIT_RELEASE;
        const TorkTargetProfile *p;
        int i;
        for (i = 1; i < argc; i++) {
            if (strcmp(argv[i], "--debug") == 0)
                cfg = TORK_KIT_DEBUG;
            else if (strcmp(argv[i], "--release") == 0)
                cfg = TORK_KIT_RELEASE;
            else if (strcmp(argv[i], "--modding") == 0)
                cfg = TORK_KIT_RELEASE_MODDING;
            else if (argv[i][0] != '-' && !tid)
                tid = argv[i];
            else {
                fprintf(stderr, "usage: tork kit build <target> [--debug|--release|--modding]\n");
                return 2;
            }
        }
        if (!tid)
            tid = tork_target_host_id();
        p = tork_target_find(tid);
        if (!p) {
            fprintf(stderr, "tork kit build: unknown target '%s' (run `tork targets`)\n", tid);
            return 2;
        }
        if (!tork_find_repo_root(root, sizeof root)) {
            fprintf(stderr, "tork kit build: cannot locate Tork source tree (set TORK_REPO_ROOT)\n");
            return 2;
        }
        return tork_kit_ensure(root, p, cfg, 1, NULL);
    }

    fprintf(stderr, "usage: tork kit build <target> [--debug|--release|--modding]\n"
                    "       tork kit list [--json]\n"
                    "       tork kit clean\n");
    return 2;
}
