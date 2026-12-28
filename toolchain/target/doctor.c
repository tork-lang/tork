/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Toolchain discovery (`tork targets`, `tork doctor`).
*/
#if !defined(_WIN32)
#define _XOPEN_SOURCE 700
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif
#endif

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "target.h"
#include "../aot/aot_backend.h"

static void trim_trailing(char *s)
{
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t'))
        s[--n] = '\0';
}

static void first_line(char *s)
{
    char *nl = strchr(s, '\n');
    if (nl)
        *nl = '\0';
    trim_trailing(s);
}

int tork_run_capture(char *const *argv, char *out, size_t cap)
{
#if !defined(_WIN32)
    int fds[2];
    pid_t pid;
    size_t got = 0;
    int st = 0;
    if (cap > 0)
        out[0] = '\0';
    if (pipe(fds) != 0)
        return -1;
    pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    if (pid == 0) {
        close(fds[0]);
        (void)dup2(fds[1], 1);
        (void)dup2(fds[1], 2);
        close(fds[1]);
        execvp(argv[0], argv);
        _exit(127);
    }
    close(fds[1]);
    for (;;) {
        char discard[256];
        ssize_t n;
        if (cap > 1 && got + 1 < cap) {
            n = read(fds[0], out + got, cap - 1 - got);
            if (n <= 0)
                break;
            got += (size_t)n;
        } else {
            n = read(fds[0], discard, sizeof discard);
            if (n <= 0)
                break;
        }
    }
    if (cap > 0)
        out[got] = '\0';
    close(fds[0]);
    for (;;) {
        pid_t r = waitpid(pid, &st, 0);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        break;
    }
    return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : 1;
#else
    (void)argv;
    if (cap > 0)
        out[0] = '\0';
    return 1;
#endif
}

int tork_run_sync(char *const *argv)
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
    (void)argv;
    return 1;
#endif
}

static int probe_version(const char *tool, char *ver, size_t cap)
{
    char *argv[3];
    argv[0] = (char *)tool;
    argv[1] = (char *)"--version";
    argv[2] = NULL;
    if (tork_run_capture(argv, ver, cap) != 0) {
        ver[0] = '\0';
        return 0;
    }
    first_line(ver);
    return ver[0] != '\0';
}

#if defined(__APPLE__)
static int xcrun_sdk(const char *sdk, char *out, size_t cap)
{
    char *argv[5];
    argv[0] = (char *)"xcrun";
    argv[1] = (char *)"--sdk";
    argv[2] = (char *)sdk;
    argv[3] = (char *)"--show-sdk-path";
    argv[4] = NULL;
    if (tork_run_capture(argv, out, cap) != 0) {
        out[0] = '\0';
        return 0;
    }
    first_line(out);
    return out[0] != '\0' && cli_isdir(out);
}

static int xcrun_find(const char *sdk, const char *tool, char *out, size_t cap)
{
    char *argv[6];
    argv[0] = (char *)"xcrun";
    if (sdk) {
        argv[1] = (char *)"--sdk";
        argv[2] = (char *)sdk;
        argv[3] = (char *)"--find";
        argv[4] = (char *)tool;
        argv[5] = NULL;
    } else {
        argv[1] = (char *)"--find";
        argv[2] = (char *)tool;
        argv[3] = NULL;
    }
    if (tork_run_capture(argv, out, cap) != 0) {
        out[0] = '\0';
        return 0;
    }
    first_line(out);
    return out[0] != '\0';
}
#endif

static int resolve_android(const TorkTargetProfile *p, TorkResolvedTool *out)
{
    const char *ndk = getenv("ANDROID_NDK_HOME");
    static const char *const hosts[] = {
        "darwin-x86_64", "darwin-arm64", "linux-x86_64", "windows-x86_64"
    };
    const char *triple = strcmp(p->arch, "arm64") == 0
        ? "aarch64-linux-android24-clang"
        : "x86_64-linux-android24-clang";
    size_t i;
    if (!ndk || !*ndk)
        ndk = getenv("ANDROID_NDK_ROOT");
    if (!ndk || !*ndk) {
        snprintf(out->hint, sizeof out->hint, "set ANDROID_NDK_HOME or ANDROID_NDK_ROOT");
        return 0;
    }
    for (i = 0; i < sizeof(hosts) / sizeof(hosts[0]); i++) {
        char cc[CLI_MAXPATH], ar[CLI_MAXPATH];
        snprintf(cc, sizeof cc, "%s/toolchains/llvm/prebuilt/%s/bin/%s", ndk, hosts[i], triple);
        snprintf(ar, sizeof ar, "%s/toolchains/llvm/prebuilt/%s/bin/llvm-ar", ndk, hosts[i]);
        if (cli_isfile(cc)) {
            snprintf(out->cc, sizeof out->cc, "%s", cc);
            snprintf(out->ar, sizeof out->ar, "%s", cli_isfile(ar) ? ar : "ar");
            if (probe_version(out->cc, out->version, sizeof out->version)) {
                out->available = 1;
                return 1;
            }
        }
    }
    snprintf(out->hint, sizeof out->hint, "NDK llvm clang (%s) not found under %s", triple, ndk);
    return 0;
}

int tork_target_resolve_tool(const TorkTargetProfile *p, TorkResolvedTool *out)
{
    const char *host_id = tork_target_host_id();
    memset(out, 0, sizeof *out);
    if (!p)
        return 0;

    if (strcmp(p->id, "portable-c99") == 0) {
        out->available = 1;
        snprintf(out->version, sizeof out->version, "portable ISO C99 generator (no host SDK required)");
        return 1;
    }

    if (p->is_composite) {
        TorkResolvedTool t0, t1;
        const TorkTargetProfile *p0 = tork_target_find(p->subtargets[0]);
        const TorkTargetProfile *p1 = tork_target_find(p->subtargets[1]);
        int ok0 = p0 ? tork_target_resolve_tool(p0, &t0) : 0;
        int ok1 = p1 ? tork_target_resolve_tool(p1, &t1) : 0;
        if (ok0 && ok1) {
            *out = t0;
            out->available = 1;
            return 1;
        }
        snprintf(out->hint, sizeof out->hint, "%s", !ok0 ? t0.hint : t1.hint);
        return 0;
    }

    if (strcmp(p->id, "web-wasm32") == 0) {
        const char *emcc = getenv("EMCC");
        if (!emcc || !*emcc)
            emcc = "emcc";
        if (probe_version(emcc, out->version, sizeof out->version)) {
            const char *emar = getenv("EMAR");
            snprintf(out->cc, sizeof out->cc, "%s", emcc);
            snprintf(out->ar, sizeof out->ar, "%s", (emar && *emar) ? emar : "emar");
            out->available = 1;
            return 1;
        }
        snprintf(out->hint, sizeof out->hint, "install Emscripten (`brew install emscripten` or emsdk)");
        return 0;
    }

    if (strcmp(p->os, "android") == 0)
        return resolve_android(p, out);

#if defined(__APPLE__)
    if (strcmp(p->os, "macos") == 0 || strcmp(p->os, "ios") == 0) {
        static int tools_probed = 0;
        static TorkResolvedTool shared_tools;
        static int apple_cached[3] = {0, 0, 0};
        static TorkResolvedTool apple_cache[3];
        int slot = strcmp(p->os, "macos") == 0 ? 0
                 : strcmp(p->abi, "iossim") == 0 ? 2 : 1;
        const char *sdk = slot == 0 ? "macosx"
                        : slot == 2 ? "iphonesimulator" : "iphoneos";
        if (apple_cached[slot]) {
            *out = apple_cache[slot];
            return out->available;
        }
        if (!xcrun_sdk(sdk, out->sysroot, sizeof out->sysroot)) {
            snprintf(out->hint, sizeof out->hint, "Apple SDK '%s' not found (install Xcode)", sdk);
            apple_cache[slot] = *out;
            apple_cached[slot] = 1;
            return 0;
        }
        if (!tools_probed) {
            memset(&shared_tools, 0, sizeof shared_tools);
            if (!xcrun_find("macosx", "clang", shared_tools.cc, sizeof shared_tools.cc))
                snprintf(shared_tools.cc, sizeof shared_tools.cc, "clang");
            if (!xcrun_find("macosx", "ar", shared_tools.ar, sizeof shared_tools.ar))
                snprintf(shared_tools.ar, sizeof shared_tools.ar, "ar");
            (void)xcrun_find("macosx", "strip", shared_tools.strip, sizeof shared_tools.strip);
            (void)xcrun_find(NULL, "lipo", shared_tools.lipo, sizeof shared_tools.lipo);
            (void)xcrun_find(NULL, "codesign", shared_tools.codesign, sizeof shared_tools.codesign);
            (void)xcrun_find(NULL, "xcodebuild", shared_tools.xcodebuild, sizeof shared_tools.xcodebuild);
            (void)xcrun_find("macosx", "libtool", shared_tools.libtool, sizeof shared_tools.libtool);
            (void)probe_version(shared_tools.cc, shared_tools.version, sizeof shared_tools.version);
            tools_probed = 1;
        }
        snprintf(out->cc, sizeof out->cc, "%s", shared_tools.cc);
        snprintf(out->ar, sizeof out->ar, "%s", shared_tools.ar);
        snprintf(out->strip, sizeof out->strip, "%s", shared_tools.strip);
        snprintf(out->lipo, sizeof out->lipo, "%s", shared_tools.lipo);
        snprintf(out->codesign, sizeof out->codesign, "%s", shared_tools.codesign);
        snprintf(out->xcodebuild, sizeof out->xcodebuild, "%s", shared_tools.xcodebuild);
        snprintf(out->libtool, sizeof out->libtool, "%s", shared_tools.libtool);
        snprintf(out->version, sizeof out->version, "%s", shared_tools.version);
        if (!out->version[0]) {
            snprintf(out->hint, sizeof out->hint, "clang not runnable for SDK '%s'", sdk);
            apple_cache[slot] = *out;
            apple_cached[slot] = 1;
            return 0;
        }
        out->available = 1;
        apple_cache[slot] = *out;
        apple_cached[slot] = 1;
        return 1;
    }
#endif

    if (strcmp(p->id, host_id) == 0) {
        const char *cc = getenv("CC");
        const char *ar = getenv("AR");
        if (!cc || !*cc)
            cc = "cc";
        if (!ar || !*ar)
            ar = "ar";
        if (probe_version(cc, out->version, sizeof out->version)) {
            snprintf(out->cc, sizeof out->cc, "%s", cc);
            snprintf(out->ar, sizeof out->ar, "%s", ar);
            out->available = 1;
            return 1;
        }
        snprintf(out->hint, sizeof out->hint, "host C99 compiler `%s` not found", cc);
        return 0;
    }

    snprintf(out->hint, sizeof out->hint, "cross-toolchain for %s not installed on host %s", p->id, host_id);
    return 0;
}

static void append_kinds_str(unsigned int mask, char *buf, size_t cap)
{
    static const struct { unsigned int bit; const char *name; } ks[] = {
        {TORK_KM_EXE, "exe"}, {TORK_KM_LIB, "lib"}, {TORK_KM_SHARED, "shared"},
        {TORK_KM_XCFRAMEWORK, "xcframework"}, {TORK_KM_WEB, "web"}, {TORK_KM_CPROJECT, "c-project"}
    };
    size_t i, off = 0;
    buf[0] = '\0';
    for (i = 0; i < sizeof(ks) / sizeof(ks[0]); i++) {
        if ((mask & ks[i].bit) != 0) {
            off += (size_t)snprintf(buf + off, off < cap ? cap - off : 0,
                                    "%s%s", off ? "," : "", ks[i].name);
        }
    }
}

static void json_str_kv(Buf *b, const char *k, const char *v, int comma)
{
    if (comma)
        buf_add(b, ",", 1);
    json_quote(b, k, strlen(k));
    buf_add(b, ":", 1);
    json_quote(b, v ? v : "", v ? strlen(v) : 0);
}

int cmd_targets(int argc, char **argv)
{
    int json = 0, i;
    const char *host = tork_target_host_id();
    for (i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--json") == 0) {
            json = 1;
        } else {
            fprintf(stderr, "usage: tork targets [--json]\n");
            return 2;
        }
    }
    if (json) {
        Buf b = {0};
        size_t ti;
        buf_add(&b, "{\"type\":\"targets.response\",\"data\":{\"host\":", 42);
        json_quote(&b, host, strlen(host));
        buf_add(&b, ",\"targets\":[", 12);
        for (ti = 0; ti < tork_target_count(); ti++) {
            const TorkTargetProfile *p = tork_target_at(ti);
            static const struct { unsigned int bit; const char *name; } ks[] = {
                {TORK_KM_EXE, "exe"}, {TORK_KM_LIB, "lib"}, {TORK_KM_SHARED, "shared"},
                {TORK_KM_XCFRAMEWORK, "xcframework"}, {TORK_KM_WEB, "web"}, {TORK_KM_CPROJECT, "c-project"}
            };
            size_t ki;
            int first_k = 1;
            if (ti > 0)
                buf_add(&b, ",", 1);
            buf_add(&b, "{", 1);
            json_str_kv(&b, "id", p->id, 0);
            json_str_kv(&b, "os", p->os, 1);
            json_str_kv(&b, "arch", p->arch, 1);
            json_str_kv(&b, "abi", p->abi, 1);
            buf_add(&b, ",\"composite\":", 13);
            buf_add(&b, p->is_composite ? "true" : "false", p->is_composite ? 4 : 5);
            buf_add(&b, ",\"host\":", 8);
            buf_add(&b, strcmp(p->id, host) == 0 ? "true" : "false", strcmp(p->id, host) == 0 ? 4 : 5);
            buf_add(&b, ",\"kitSupported\":", 16);
            buf_add(&b, p->kit_supported ? "true" : "false", p->kit_supported ? 4 : 5);
            json_str_kv(&b, "defaultKind", tork_kind_name(p->default_kind), 1);
            buf_add(&b, ",\"kinds\":[", 10);
            for (ki = 0; ki < sizeof(ks) / sizeof(ks[0]); ki++) {
                if ((p->kinds_mask & ks[ki].bit) != 0) {
                    if (!first_k)
                        buf_add(&b, ",", 1);
                    json_quote(&b, ks[ki].name, strlen(ks[ki].name));
                    first_k = 0;
                }
            }
            buf_add(&b, "]", 1);
            json_str_kv(&b, "description", p->description, 1);
            buf_add(&b, "}", 1);
        }
        buf_add(&b, "]}}\n", 4);
        fwrite(b.p, 1, b.n, stdout);
        buf_free(&b);
        return 0;
    }

    printf("%-16s %-32s %s\n", "TARGET", "KINDS", "DESCRIPTION");
    for (i = 0; i < (int)tork_target_count(); i++) {
        const TorkTargetProfile *p = tork_target_at((size_t)i);
        char ks[128];
        append_kinds_str(p->kinds_mask, ks, sizeof ks);
        printf("%-16s %-32s %s%s\n", p->id, tork_target_supported(p) ? ks : "(not supported yet)", p->description,
               strcmp(p->id, host) == 0 ? " [host]" : "");
    }
    return 0;
}

int cmd_doctor(int argc, char **argv)
{
    int json = 0, write_cfg = 0, i;
    const char *host = tork_target_host_id();
    char home[CLI_MAXPATH], cfg_path[CLI_MAXPATH];
    Buf jb = {0};
    size_t ti;

    for (i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--json") == 0)
            json = 1;
        else if (strcmp(argv[i], "--write") == 0)
            write_cfg = 1;
        else {
            fprintf(stderr, "usage: tork doctor [--json] [--write]\n");
            return 2;
        }
    }

    tork_home_dir(home, sizeof home);
    cli_path(cfg_path, sizeof cfg_path, "%s/toolchains.json", home);

    buf_add(&jb, "{\"type\":\"doctor.response\",\"data\":{\"version\":", 44);
    json_quote(&jb, TORK_VERSION, strlen(TORK_VERSION));
    json_str_kv(&jb, "host", host, 1);
    json_str_kv(&jb, "torkHome", home, 1);
    {
        uint32_t bi, nb = 0;
        const AotBackend *const *bes = aot_backends_all(&nb);
        buf_add(&jb, ",\"backends\":[", 13);
        for (bi = 0; bi < nb; bi++) {
            if (bi > 0)
                buf_add(&jb, ",", 1);
            buf_add(&jb, "{", 1);
            json_str_kv(&jb, "name", bes[bi]->name, 0);
            if (bes[bi]->alias)
                json_str_kv(&jb, "alias", bes[bi]->alias, 1);
            json_str_kv(&jb, "summary", bes[bi]->summary, 1);
            buf_add(&jb, "}", 1);
        }
        buf_add(&jb, "]", 1);
    }
    buf_add(&jb, ",\"targets\":[", 12);

    if (!json) {
        uint32_t bi, nb = 0;
        const AotBackend *const *bes = aot_backends_all(&nb);
        printf("Tork %s toolchain doctor (host: %s, TORK_HOME: %s)\n", TORK_VERSION, host, home);
        for (bi = 0; bi < nb; bi++) {
            printf("  [be] %-15s %s\n", bes[bi]->name, bes[bi]->summary);
        }
    }

    for (ti = 0; ti < tork_target_count(); ti++) {
        const TorkTargetProfile *p = tork_target_at(ti);
        TorkResolvedTool tool;
        (void)tork_target_resolve_tool(p, &tool);

        if (ti > 0)
            buf_add(&jb, ",", 1);
        buf_add(&jb, "{", 1);
        json_str_kv(&jb, "id", p->id, 0);
        buf_add(&jb, ",\"available\":", 13);
        buf_add(&jb, tool.available ? "true" : "false", tool.available ? 4 : 5);
        if (tool.cc[0])
            json_str_kv(&jb, "cc", tool.cc, 1);
        if (tool.ar[0])
            json_str_kv(&jb, "ar", tool.ar, 1);
        if (tool.sysroot[0])
            json_str_kv(&jb, "sysroot", tool.sysroot, 1);
        if (tool.version[0])
            json_str_kv(&jb, "version", tool.version, 1);
        if (!tool.available && tool.hint[0])
            json_str_kv(&jb, "hint", tool.hint, 1);
        buf_add(&jb, "}", 1);

        if (!json) {
            printf("  [%-2s] %-15s %s\n",
                   tool.available ? "ok" : "--",
                   p->id,
                   tool.available ? tool.version : tool.hint);
        }
    }
    buf_add(&jb, "]}}\n", 4);

    if (write_cfg) {
        if (!cli_mkdirs(home) || !cli_writefile_atomic(cfg_path, jb.p, jb.n)) {
            fprintf(stderr, "tork doctor: cannot write %s\n", cfg_path);
            buf_free(&jb);
            return 2;
        }
        if (!json)
            printf("wrote %s\n", cfg_path);
    }

    if (json)
        fwrite(jb.p, 1, jb.n, stdout);
    buf_free(&jb);
    return 0;
}
