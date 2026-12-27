/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Content-addressed SHA-256 shard object cache, parallel POSIX `cc -c`
** compilation, static archive (--kind lib), and `tork cache clean`.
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
#include <dirent.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "tork.h"
#include "tork2c.h"

static int find_lib_dir_cache(const char *root, char *libdir, size_t cap)
{
    const char *env = getenv("TORK_LIB_DIR");
    char probe[CLI_MAXPATH];
    if (env && *env) {
        snprintf(libdir, cap, "%s", env);
        return 1;
    }
    snprintf(probe, sizeof probe, "%s/build/make/libtork/libtork.a", root);
    if (cli_isfile(probe)) {
        snprintf(libdir, cap, "%s/build/make", root);
        return 1;
    }
    return 0;
}

static void get_cache_root(char *out, size_t cap)
{
    const char *env = getenv("TORK_AOT_CACHE_DIR");
    if (env && *env)
        snprintf(out, cap, "%s", env);
    else
        snprintf(out, cap, ".build/aot-cache");
}

static int detect_ncores(void)
{
#if !defined(_WIN32) && defined(_SC_NPROCESSORS_ONLN)
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if (n >= 1 && n <= 64)
        return (int)n;
#endif
    return 4;
}

/* Split whitespace-separated words into an argv vector (owned copies). */
typedef struct ArgVec {
    char **v;
    uint32_t n;
    uint32_t cap;
} ArgVec;

static void av_push(ArgVec *av, const char *s)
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

static void av_push_words(ArgVec *av, const char *s)
{
    const char *p = s;
    if (!s)
        return;
    while (*p) {
        const char *start;
        char *word;
        size_t len;
        while (*p && isspace((unsigned char)*p))
            p++;
        if (!*p)
            break;
        start = p;
        while (*p && !isspace((unsigned char)*p))
            p++;
        len = (size_t)(p - start);
        word = (char *)malloc(len + 1);
        if (!word)
            return;
        memcpy(word, start, len);
        word[len] = '\0';
        av_push(av, word);
        free(word);
    }
}

static void av_free(ArgVec *av)
{
    uint32_t i;
    for (i = 0; i < av->n; i++)
        free(av->v[i]);
    free(av->v);
    av->v = NULL;
    av->n = av->cap = 0;
}

#if defined(_WIN32)
static void append_shell_quoted_c(Buf *cmd, const char *arg)
{
    const char *p;
    buf_add(cmd, " '", 2);
    for (p = arg; *p; p++) {
        if (*p == '\'')
            buf_add(cmd, "'\\''", 4);
        else
            buf_add(cmd, p, 1);
    }
    buf_add(cmd, "'", 1);
}
#endif

static int run_argv_sync(char *const *argv)
{
#if !defined(_WIN32)
    pid_t pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        execvp(argv[0], argv);
        _exit(127);
    }
    for (;;) {
        int st = 0;
        pid_t r = waitpid(pid, &st, 0);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : 1;
    }
#else
    Buf cmd = {0};
    int i, rc;
    for (i = 0; argv[i]; i++) {
        if (i == 0)
            buf_add(&cmd, argv[i], strlen(argv[i]));
        else
            append_shell_quoted_c(&cmd, argv[i]);
    }
    buf_add(&cmd, "\0", 1);
    rc = system(cmd.p);
    buf_free(&cmd);
    return rc == 0 ? 0 : 1;
#endif
}

static void query_cc_version(const char *cc, char *out, size_t cap)
{
#if !defined(_WIN32)
    int fds[2];
    pid_t pid;
    size_t got = 0;
    if (cap == 0)
        return;
    out[0] = '\0';
    if (pipe(fds) != 0) {
        snprintf(out, cap, "%s", cc);
        return;
    }
    pid = fork();
    if (pid == 0) {
        char *vargv[3];
        close(fds[0]);
        (void)dup2(fds[1], 1);
        (void)dup2(fds[1], 2);
        close(fds[1]);
        vargv[0] = (char *)cc;
        vargv[1] = (char *)"--version";
        vargv[2] = NULL;
        execvp(cc, vargv);
        _exit(127);
    }
    close(fds[1]);
    if (pid > 0) {
        while (got + 1 < cap) {
            ssize_t n = read(fds[0], out + got, cap - 1 - got);
            if (n <= 0)
                break;
            got += (size_t)n;
        }
        out[got] = '\0';
        (void)waitpid(pid, NULL, 0);
    }
    close(fds[0]);
    if (got == 0)
        snprintf(out, cap, "%s", cc);
#else
    snprintf(out, cap, "%s", cc);
#endif
}

static void build_base_cflags(const char *cc, const char *root, const char *cdir,
                              const AotBuildOpt *opt, ArgVec *flags)
{
    static const char *const bats[] = {
        "foundation", "math", "concurrency", "testing", "logging", "inspect", "system", "io"
    };
    const char *extra_cflags = getenv("TORK_AOT_CFLAGS");
    char inc[CLI_MAXPATH];
    uint32_t i;

    av_push(flags, "-std=c99");
    av_push(flags, "-Wall");
    av_push(flags, "-Wextra");
    av_push(flags, "-pedantic");
    av_push(flags, "-Werror");
    if (opt->optimize == 0) {
        av_push(flags, "-O0");
        av_push(flags, "-g");
    } else if (opt->optimize == 1) {
        av_push(flags, "-O1");
    } else {
        av_push(flags, "-O3");
#if defined(__clang__) && defined(__aarch64__)
        if (strcmp(cc, "cc") == 0 || strstr(cc, "clang") != NULL)
            av_push(flags, "-mno-outline");
#else
        (void)cc;
#endif
    }
    if (extra_cflags && *extra_cflags)
        av_push_words(flags, extra_cflags);

    snprintf(inc, sizeof inc, "-I%s", cdir); av_push(flags, inc);
    snprintf(inc, sizeof inc, "-I%s/libtork/include", root); av_push(flags, inc);
    snprintf(inc, sizeof inc, "-I%s/libtork/src/vm", root); av_push(flags, inc);
    snprintf(inc, sizeof inc, "-I%s/libtork/src/bytecode", root); av_push(flags, inc);
    snprintf(inc, sizeof inc, "-I%s/toolchain/aot/runtime", root); av_push(flags, inc);
    for (i = 0; i < sizeof(bats) / sizeof(bats[0]); i++) {
        snprintf(inc, sizeof inc, "-I%s/batteries/%s/include", root, bats[i]);
        av_push(flags, inc);
    }
}

static void hash_file_into(AotSha256 *ctx, const char *path)
{
    size_t len = 0;
    char *data = cli_readfile(path, &len);
    if (data) {
        aot_sha256_update(ctx, data, len);
        free(data);
    }
    aot_sha256_update(ctx, "\0", 1);
}

static void hash_aot_headers(AotSha256 *ctx, const char *root)
{
    static const char *const hdrs[] = {
        "toolchain/aot/runtime/tork_aot.h",
        "libtork/include/tork.h",
        "libtork/src/vm/tk_value.h",
        "libtork/src/vm/tk_state.h",
        "libtork/src/vm/tk_table.h",
        "libtork/src/vm/tk_string.h",
        "libtork/src/vm/tk_func.h",
        "libtork/src/vm/tk_gc.h",
        "libtork/src/vm/tk_vmops.h"
    };
    uint32_t i;
    char p[CLI_MAXPATH];
    for (i = 0; i < sizeof(hdrs) / sizeof(hdrs[0]); i++) {
        snprintf(p, sizeof p, "%s/%s", root, hdrs[i]);
        hash_file_into(ctx, p);
    }
}

typedef struct CompileJob {
    const char *cfile;
    char objpath[CLI_MAXPATH];
    char tmppath[CLI_MAXPATH];
    int cache_hit;
    int pid;
} CompileJob;

int aot_compile_shards_for_target(const char *root, const char *cdir,
                                  const char *const *cfiles, uint32_t ncfiles,
                                  const char *target_id, const char *cc,
                                  const char *sysroot, const char *kit_incdir,
                                  const char *target_cflags, const AotBuildOpt *opt,
                                  char **out_objs)
{
    char cc_ver[512], cache_root[CLI_MAXPATH], shard_dir[CLI_MAXPATH];
    char inc[CLI_MAXPATH];
    const char *extra_cflags = getenv("TORK_AOT_CFLAGS");
    ArgVec base_flags = {0};
    AotSha256 env_ctx;
    CompileJob *jobs = NULL;
    uint32_t i, misses = 0;
    int max_jobs, rc = 0;
    int is_cross_nonhost = (target_id && (strstr(target_id, "wasm") != NULL || strstr(target_id, "ios") != NULL));

    av_push(&base_flags, "-std=c99");
    av_push(&base_flags, "-Wall");
    av_push(&base_flags, "-Wextra");
    av_push(&base_flags, "-pedantic");
    if (!is_cross_nonhost)
        av_push(&base_flags, "-Werror");
    if (opt->release) {
        av_push(&base_flags, "-O3");
    } else if (opt->optimize == 0) {
        av_push(&base_flags, "-O0");
        av_push(&base_flags, "-g");
    } else if (opt->optimize == 1) {
        av_push(&base_flags, "-O1");
    } else {
        av_push(&base_flags, "-O3");
    }
    if (sysroot && sysroot[0]) {
        av_push(&base_flags, "-isysroot");
        av_push(&base_flags, sysroot);
    }
    if (target_cflags && target_cflags[0])
        av_push_words(&base_flags, target_cflags);
    if (extra_cflags && *extra_cflags && !is_cross_nonhost)
        av_push_words(&base_flags, extra_cflags);

    snprintf(inc, sizeof inc, "-I%s", cdir); av_push(&base_flags, inc);
    if (kit_incdir && kit_incdir[0]) {
        snprintf(inc, sizeof inc, "-I%s", kit_incdir);
        av_push(&base_flags, inc);
    }
    snprintf(inc, sizeof inc, "-I%s/hosts/torkhost/include", root); av_push(&base_flags, inc);
    snprintf(inc, sizeof inc, "-I%s/libtork/include", root); av_push(&base_flags, inc);
    snprintf(inc, sizeof inc, "-I%s/libtork/src/vm", root); av_push(&base_flags, inc);
    snprintf(inc, sizeof inc, "-I%s/libtork/src/bytecode", root); av_push(&base_flags, inc);
    snprintf(inc, sizeof inc, "-I%s/toolchain/aot/runtime", root); av_push(&base_flags, inc);

    query_cc_version(cc, cc_ver, sizeof cc_ver);

    aot_sha256_init(&env_ctx);
    aot_sha256_update(&env_ctx, TORK_VERSION, strlen(TORK_VERSION) + 1);
    if (target_id && target_id[0])
        aot_sha256_update(&env_ctx, target_id, strlen(target_id) + 1);
    aot_sha256_update(&env_ctx, cc_ver, strlen(cc_ver) + 1);
    for (i = 0; i < base_flags.n; i++) {
        if (strncmp(base_flags.v[i], "-I", 2) != 0 || strcmp(base_flags.v[i] + 2, cdir) != 0)
            aot_sha256_update(&env_ctx, base_flags.v[i], strlen(base_flags.v[i]) + 1);
    }
    hash_aot_headers(&env_ctx, root);
    if (opt->extern_header && opt->extern_header[0])
        hash_file_into(&env_ctx, opt->extern_header);

    get_cache_root(cache_root, sizeof cache_root);
    snprintf(shard_dir, sizeof shard_dir, "%s/shards", cache_root);
    if (!opt->no_cache && !cli_mkdirs(shard_dir)) {
        fprintf(stderr, "tork build --aot: cannot create cache directory %s\n", shard_dir);
        av_free(&base_flags);
        return 2;
    }

    jobs = (CompileJob *)calloc(ncfiles ? ncfiles : 1, sizeof(CompileJob));
    if (!jobs) {
        av_free(&base_flags);
        return 2;
    }

    for (i = 0; i < ncfiles; i++) {
        AotSha256 ctx = env_ctx;
        uint8_t digest[32];
        char hex[65];
        jobs[i].cfile = cfiles[i];
        jobs[i].pid = -1;
        hash_file_into(&ctx, cfiles[i]);
        aot_sha256_final(&ctx, digest);
        aot_sha256_hex(digest, hex);
        if (!opt->no_cache) {
            snprintf(jobs[i].objpath, sizeof jobs[i].objpath, "%s/s_%s.o", shard_dir, hex);
            snprintf(jobs[i].tmppath, sizeof jobs[i].tmppath, "%s/s_%s.o.%d.%u.tmp",
                     shard_dir, hex, cli_pid(), (unsigned)i);
            if (cli_isfile(jobs[i].objpath)) {
                jobs[i].cache_hit = 1;
                continue;
            }
        } else {
            snprintf(jobs[i].objpath, sizeof jobs[i].objpath, "%s/unit_%s_%03u.o",
                     cdir, target_id ? target_id : "host", (unsigned)i);
            snprintf(jobs[i].tmppath, sizeof jobs[i].tmppath, "%s", jobs[i].objpath);
        }
        jobs[i].cache_hit = 0;
        misses++;
    }

    max_jobs = opt->shards > 0 ? opt->shards : detect_ncores();
    if (max_jobs < 1) max_jobs = 1;
    if (max_jobs > 16) max_jobs = 16;

    if (misses > 0) {
#if !defined(_WIN32)
        uint32_t next_idx = 0;
        int active = 0, failed = 0;
        while (next_idx < ncfiles || active > 0) {
            while (!failed && active < max_jobs && next_idx < ncfiles) {
                if (jobs[next_idx].cache_hit) { next_idx++; continue; }
                {
                    uint32_t ji = next_idx++;
                    ArgVec cargv = {0};
                    uint32_t k;
                    pid_t pid;
                    av_push_words(&cargv, cc);
                    for (k = 0; k < base_flags.n; k++)
                        av_push(&cargv, base_flags.v[k]);
                    av_push(&cargv, "-c");
                    av_push(&cargv, jobs[ji].cfile);
                    av_push(&cargv, "-o");
                    av_push(&cargv, jobs[ji].tmppath);
                    pid = fork();
                    if (pid == 0) {
                        execvp(cargv.v[0], cargv.v);
                        _exit(127);
                    }
                    av_free(&cargv);
                    if (pid < 0) { failed = 1; break; }
                    jobs[ji].pid = (int)pid;
                    active++;
                }
            }
            if (active > 0) {
                int st = 0;
                pid_t done = waitpid(-1, &st, 0);
                if (done < 0) {
                    if (errno == EINTR) continue;
                    failed = 1;
                    break;
                }
                active--;
                for (i = 0; i < ncfiles; i++) {
                    if (jobs[i].pid == (int)done) {
                        jobs[i].pid = -1;
                        if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
                            (void)remove(jobs[i].tmppath);
                            failed = 1;
                        } else if (!opt->no_cache) {
                            if (rename(jobs[i].tmppath, jobs[i].objpath) != 0) {
                                (void)remove(jobs[i].tmppath);
                                if (!cli_isfile(jobs[i].objpath))
                                    failed = 1;
                            }
                        }
                        break;
                    }
                }
            } else if (failed) {
                break;
            }
        }
        if (failed) {
            fprintf(stderr, "tork build --aot: C compiler failed for target %s\n",
                    target_id ? target_id : "host");
            rc = 2;
        }
#else
        for (i = 0; i < ncfiles; i++) {
            ArgVec cargv = {0};
            uint32_t k;
            if (jobs[i].cache_hit) continue;
            av_push_words(&cargv, cc);
            for (k = 0; k < base_flags.n; k++)
                av_push(&cargv, base_flags.v[k]);
            av_push(&cargv, "-c");
            av_push(&cargv, jobs[i].cfile);
            av_push(&cargv, "-o");
            av_push(&cargv, jobs[i].tmppath);
            if (run_argv_sync(cargv.v) != 0) {
                av_free(&cargv);
                rc = 2;
                break;
            }
            av_free(&cargv);
            if (!opt->no_cache && rename(jobs[i].tmppath, jobs[i].objpath) != 0)
                (void)remove(jobs[i].tmppath);
        }
#endif
    }

    if (rc == 0 && out_objs) {
        for (i = 0; i < ncfiles; i++) {
            out_objs[i] = (char *)malloc(strlen(jobs[i].objpath) + 1);
            if (out_objs[i])
                strcpy(out_objs[i], jobs[i].objpath);
        }
    }
    free(jobs);
    av_free(&base_flags);
    return rc;
}

static int is_ftlc_cc(const char *cc)
{
    const char *base;
    if (!cc || !*cc)
        return 0;
    base = strrchr(cc, '/');
    base = base ? base + 1 : cc;
    return strncmp(base, "ftlc", 4) == 0 &&
           (base[4] == '\0' || base[4] == '.' || base[4] == '-' || base[4] == ' ');
}

static void av_push_dir_cfiles(ArgVec *av, const char *dir)
{
    int n = 0, i;
    char **names = cli_listdir(dir, &n);
    if (!names)
        return;
    for (i = 0; i < n; i++) {
        if (cli_endswith(names[i], ".c")) {
            char path[CLI_MAXPATH];
            snprintf(path, sizeof path, "%s/%s", dir, names[i]);
            av_push(av, path);
        }
    }
    cli_freelist(names, n);
}

static int aot_compile_ftlc_exe(const char *cc, const char *root, const char *cdir,
                                const char *const *cfiles, uint32_t ncfiles,
                                const char *out_path, const AotBuildOpt *opt)
{
    static const char *const bats[] = {
        "foundation", "math", "concurrency", "testing", "logging", "inspect", "system", "io"
    };
    const char *extra_cflags = getenv("TORK_AOT_CFLAGS");
    char libdir[CLI_MAXPATH], path[CLI_MAXPATH];
    int no_comp = (opt->release && !opt->modding);
    ArgVec fargv = {0};
    uint32_t i;
    int rc;

    if (opt->kind_lib) {
        fprintf(stderr, "tork build --aot: ftlc does not support static library archives (--kind lib); use --cc=cc\n");
        return 2;
    }
    if (!find_lib_dir_cache(root, libdir, sizeof libdir)) {
        fprintf(stderr, "tork build --aot: cannot locate built runtime chunks (run `make` or set TORK_LIB_DIR)\n");
        return 2;
    }

    av_push_words(&fargv, cc);
    av_push(&fargv, "-std=c99");
    if (opt->optimize == 0) {
        av_push(&fargv, "-O0");
        av_push(&fargv, "-g");
    } else {
        av_push(&fargv, "-O3");
    }
    if (no_comp)
        av_push(&fargv, "-DTORK_NO_COMPILER");
    if (extra_cflags && *extra_cflags)
        av_push_words(&fargv, extra_cflags);

    snprintf(path, sizeof path, "-I%s", cdir); av_push(&fargv, path);
    snprintf(path, sizeof path, "-I%s/libtork/include", root); av_push(&fargv, path);
    snprintf(path, sizeof path, "-I%s/libtork/src/vm", root); av_push(&fargv, path);
    snprintf(path, sizeof path, "-I%s/libtork/src/bytecode", root); av_push(&fargv, path);
    snprintf(path, sizeof path, "-I%s/toolchain/aot/runtime", root); av_push(&fargv, path);
    for (i = 0; i < sizeof(bats) / sizeof(bats[0]); i++) {
        snprintf(path, sizeof path, "-I%s/batteries/%s/include", root, bats[i]);
        av_push(&fargv, path);
    }

    for (i = 0; i < ncfiles; i++)
        av_push(&fargv, cfiles[i]);
    snprintf(path, sizeof path, "%s/toolchain/aot/runtime/tork_aot_rt.c", root);
    av_push(&fargv, path);
    snprintf(path, sizeof path, "%s/libtork/src/vm", root);
    av_push_dir_cfiles(&fargv, path);
    snprintf(path, sizeof path, "%s/libtork/src/lib", root);
    av_push_dir_cfiles(&fargv, path);
    snprintf(path, sizeof path, "%s/libtork/stdlib_table.c", libdir);
    if (cli_isfile(path))
        av_push(&fargv, path);
    if (!no_comp) {
        snprintf(path, sizeof path, "%s/libtork/src/compiler", root);
        av_push_dir_cfiles(&fargv, path);
    }
    for (i = 0; i < sizeof(bats) / sizeof(bats[0]); i++) {
        snprintf(path, sizeof path, "%s/batteries/%s/native", root, bats[i]);
        av_push_dir_cfiles(&fargv, path);
        snprintf(path, sizeof path, "%s/batteries/%s/embedded.c", libdir, bats[i]);
        if (cli_isfile(path))
            av_push(&fargv, path);
    }
    av_push(&fargv, "-lm");
    av_push(&fargv, "-lpthread");
    av_push(&fargv, "-o");
    av_push(&fargv, out_path);

    rc = run_argv_sync(fargv.v);
    av_free(&fargv);
    if (rc != 0) {
        fprintf(stderr, "tork build --aot: ftlc compilation failed\n");
        return 2;
    }
    return 0;
}

int aot_compile_and_link_cached(const char *root, const char *cdir,
                                const char *const *cfiles, uint32_t ncfiles,
                                const char *out_path, const AotBuildOpt *opt)
{
    static const char *const bats[] = {
        "foundation", "math", "concurrency", "testing", "logging", "inspect", "system", "io"
    };
    const char *cc = (opt && opt->cc && opt->cc[0]) ? opt->cc : getenv("TORK_AOT_CC");
    char cc_ver[512], libdir[CLI_MAXPATH], cache_root[CLI_MAXPATH], shard_dir[CLI_MAXPATH];
    ArgVec base_flags = {0};
    AotSha256 env_ctx;
    CompileJob *jobs = NULL;
    uint32_t i, misses = 0;
    int max_jobs, rc = 0;

    if (!cc || !*cc)
        cc = getenv("CC");
    if (!cc || !*cc)
        cc = "cc";
    if (is_ftlc_cc(cc))
        return aot_compile_ftlc_exe(cc, root, cdir, cfiles, ncfiles, out_path, opt);
    if (!opt->kind_lib && !find_lib_dir_cache(root, libdir, sizeof libdir)) {
        fprintf(stderr, "tork build --aot: cannot locate built libraries (run `make` or set TORK_LIB_DIR)\n");
        return 2;
    }

    build_base_cflags(cc, root, cdir, opt, &base_flags);
    query_cc_version(cc, cc_ver, sizeof cc_ver);

    /* Compute shared environment digest prefix (Tork version + CC version + exact flags + headers). */
    aot_sha256_init(&env_ctx);
    aot_sha256_update(&env_ctx, TORK_VERSION, strlen(TORK_VERSION) + 1);
    aot_sha256_update(&env_ctx, cc_ver, strlen(cc_ver) + 1);
    for (i = 0; i < base_flags.n; i++) {
        /* Exclude ephemeral -I<cdir> path from hash so identical C bytes hit cache across directories. */
        if (i == 0 || strncmp(base_flags.v[i], "-I", 2) != 0 || strcmp(base_flags.v[i] + 2, cdir) != 0)
            aot_sha256_update(&env_ctx, base_flags.v[i], strlen(base_flags.v[i]) + 1);
    }
    hash_aot_headers(&env_ctx, root);
    if (opt->extern_header && opt->extern_header[0])
        hash_file_into(&env_ctx, opt->extern_header);

    get_cache_root(cache_root, sizeof cache_root);
    snprintf(shard_dir, sizeof shard_dir, "%s/shards", cache_root);
    if (!opt->no_cache) {
        if (!cli_mkdirs(shard_dir)) {
            fprintf(stderr, "tork build --aot: cannot create cache directory %s\n", shard_dir);
            av_free(&base_flags);
            return 2;
        }
    }

    jobs = (CompileJob *)calloc(ncfiles ? ncfiles : 1, sizeof(CompileJob));
    if (!jobs) {
        av_free(&base_flags);
        return 2;
    }

    /* Plan cache hits vs misses for every C translation unit. */
    for (i = 0; i < ncfiles; i++) {
        AotSha256 ctx = env_ctx;
        uint8_t digest[32];
        char hex[65];
        jobs[i].cfile = cfiles[i];
        jobs[i].pid = -1;
        hash_file_into(&ctx, cfiles[i]);
        aot_sha256_final(&ctx, digest);
        aot_sha256_hex(digest, hex);
        if (!opt->no_cache) {
            snprintf(jobs[i].objpath, sizeof jobs[i].objpath, "%s/s_%s.o", shard_dir, hex);
            snprintf(jobs[i].tmppath, sizeof jobs[i].tmppath, "%s/s_%s.o.%d.%u.tmp",
                     shard_dir, hex, cli_pid(), (unsigned)i);
            if (cli_isfile(jobs[i].objpath)) {
                jobs[i].cache_hit = 1;
                continue;
            }
        } else {
            snprintf(jobs[i].objpath, sizeof jobs[i].objpath, "%s/unit_%03u.o", cdir, (unsigned)i);
            snprintf(jobs[i].tmppath, sizeof jobs[i].tmppath, "%s", jobs[i].objpath);
        }
        jobs[i].cache_hit = 0;
        misses++;
    }

    max_jobs = opt->shards > 0 ? opt->shards : detect_ncores();
    if (max_jobs < 1) max_jobs = 1;
    if (max_jobs > 16) max_jobs = 16;

    /* Compile cache misses in parallel (bounded by max_jobs). */
    if (misses > 0) {
#if !defined(_WIN32)
        uint32_t next_idx = 0;
        int active = 0;
        int failed = 0;

        while (next_idx < ncfiles || active > 0) {
            while (!failed && active < max_jobs && next_idx < ncfiles) {
                if (jobs[next_idx].cache_hit) {
                    next_idx++;
                    continue;
                }
                {
                    uint32_t ji = next_idx++;
                    ArgVec cargv = {0};
                    uint32_t k;
                    pid_t pid;

                    av_push_words(&cargv, cc);
                    for (k = 0; k < base_flags.n; k++)
                        av_push(&cargv, base_flags.v[k]);
                    av_push(&cargv, "-c");
                    av_push(&cargv, jobs[ji].cfile);
                    av_push(&cargv, "-o");
                    av_push(&cargv, jobs[ji].tmppath);

                    pid = fork();
                    if (pid == 0) {
                        execvp(cargv.v[0], cargv.v);
                        _exit(127);
                    }
                    av_free(&cargv);
                    if (pid < 0) {
                        failed = 1;
                        break;
                    }
                    jobs[ji].pid = (int)pid;
                    active++;
                }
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
                for (i = 0; i < ncfiles; i++) {
                    if (jobs[i].pid == (int)done) {
                        jobs[i].pid = -1;
                        if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
                            (void)remove(jobs[i].tmppath);
                            failed = 1;
                        } else if (!opt->no_cache) {
                            if (rename(jobs[i].tmppath, jobs[i].objpath) != 0) {
                                /* Another parallel build may have populated it first; unlink temp. */
                                (void)remove(jobs[i].tmppath);
                                if (!cli_isfile(jobs[i].objpath))
                                    failed = 1;
                            }
                        }
                        break;
                    }
                }
            } else if (failed) {
                break;
            }
        }
        if (failed) {
            fprintf(stderr, "tork build --aot: C compiler failed\n");
            rc = 2;
            goto done;
        }
#else
        for (i = 0; i < ncfiles; i++) {
            ArgVec cargv = {0};
            uint32_t k;
            if (jobs[i].cache_hit)
                continue;
            av_push_words(&cargv, cc);
            for (k = 0; k < base_flags.n; k++)
                av_push(&cargv, base_flags.v[k]);
            av_push(&cargv, "-c");
            av_push(&cargv, jobs[i].cfile);
            av_push(&cargv, "-o");
            av_push(&cargv, jobs[i].tmppath);
            if (run_argv_sync(cargv.v) != 0) {
                av_free(&cargv);
                fprintf(stderr, "tork build --aot: C compiler failed\n");
                rc = 2;
                goto done;
            }
            av_free(&cargv);
            if (!opt->no_cache && rename(jobs[i].tmppath, jobs[i].objpath) != 0)
                (void)remove(jobs[i].tmppath);
        }
#endif
    }

    /* Final step: either archive static library (--kind lib) or link executable (--kind exe). */
    if (opt->kind_lib) {
        const char *ar = getenv("AR");
        ArgVec aargv = {0};
        if (!ar || !*ar)
            ar = "ar";
        (void)remove(out_path);
        av_push_words(&aargv, ar);
        av_push(&aargv, "rcs");
        av_push(&aargv, out_path);
        for (i = 0; i < ncfiles; i++)
            av_push(&aargv, jobs[i].objpath);
        rc = run_argv_sync(aargv.v);
        av_free(&aargv);
        if (rc != 0) {
            fprintf(stderr, "tork build --aot: archiver `%s` failed\n", ar);
            rc = 2;
            goto done;
        }
    } else {
        ArgVec largv = {0};
        const char *extra_cflags = getenv("TORK_AOT_CFLAGS");
        char aot_lib[CLI_MAXPATH], libtork[CLI_MAXPATH];

        av_push_words(&largv, cc);
        if (extra_cflags && *extra_cflags)
            av_push_words(&largv, extra_cflags);
        for (i = 0; i < ncfiles; i++)
            av_push(&largv, jobs[i].objpath);

        snprintf(aot_lib, sizeof aot_lib, "%s/aot/libtork_aot.a", libdir);
        if (!cli_isfile(aot_lib))
            snprintf(aot_lib, sizeof aot_lib, "%s/toolchain/aot/runtime/tork_aot_rt.c", root);
        av_push(&largv, aot_lib);

        for (i = 0; i < sizeof(bats) / sizeof(bats[0]); i++) {
            char blib[CLI_MAXPATH];
            snprintf(blib, sizeof blib, "%s/batteries/libtork_%s.a", libdir, bats[i]);
            if (cli_isfile(blib))
                av_push(&largv, blib);
        }
        snprintf(libtork, sizeof libtork, "%s/libtork/libtork.a", libdir);
        av_push(&largv, libtork);
        av_push(&largv, "-lm");
        av_push(&largv, "-lpthread");
        av_push(&largv, "-o");
        av_push(&largv, out_path);

        rc = run_argv_sync(largv.v);
        av_free(&largv);
        if (rc != 0) {
            fprintf(stderr, "tork build --aot: linker failed\n");
            rc = 2;
            goto done;
        }
    }

done:
    if (opt->no_cache && jobs) {
        for (i = 0; i < ncfiles; i++)
            (void)remove(jobs[i].objpath);
    }
    free(jobs);
    av_free(&base_flags);
    return rc;
}

/* ---- `tork cache clean` ---- */

static void remove_tree_contents(const char *dir)
{
    int n = 0, i;
    char **names = cli_listdir(dir, &n);
    if (!names)
        return;
    for (i = 0; i < n; i++) {
        char p[CLI_MAXPATH];
        snprintf(p, sizeof p, "%s/%s", dir, names[i]);
        if (cli_isdir(p)) {
            remove_tree_contents(p);
#if !defined(_WIN32)
            (void)rmdir(p);
#endif
        } else {
            (void)remove(p);
        }
    }
    cli_freelist(names, n);
}

int aot_cache_clean(const char *cache_dir)
{
    char dir[CLI_MAXPATH];
    if (cache_dir && *cache_dir)
        snprintf(dir, sizeof dir, "%s", cache_dir);
    else
        get_cache_root(dir, sizeof dir);
    if (!cli_isdir(dir))
        return 0;
    remove_tree_contents(dir);
#if !defined(_WIN32)
    (void)rmdir(dir);
#endif
    return 0;
}

int cmd_cache(int argc, char **argv)
{
    if (argc == 1 && strcmp(argv[0], "clean") == 0)
        return aot_cache_clean(NULL);
    fprintf(stderr, "usage: tork cache clean\n");
    return 2;
}
