/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Single-source target profile table and path/kind helpers.
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "target.h"

static const TorkTargetProfile TARGET_PROFILES[] = {
    {
        "macos-arm64", "macos", "arm64", "darwin", 0, {NULL, NULL},
        "", "lib", ".a", "lib", ".dylib",
        "-arch arm64 -mmacosx-version-min=12.0",
        "-arch arm64 -mmacosx-version-min=12.0 -lm -lpthread",
        TORK_KM_EXE | TORK_KM_LIB | TORK_KM_SHARED | TORK_KM_XCFRAMEWORK,
        TORK_KIND_EXE, 1, "macOS Apple Silicon (arm64)"
    },
    {
        "macos-x64", "macos", "x64", "darwin", 0, {NULL, NULL},
        "", "lib", ".a", "lib", ".dylib",
        "-arch x86_64 -mmacosx-version-min=12.0",
        "-arch x86_64 -mmacosx-version-min=12.0 -lm -lpthread",
        TORK_KM_EXE | TORK_KM_LIB | TORK_KM_SHARED | TORK_KM_XCFRAMEWORK,
        TORK_KIND_EXE, 1, "macOS Intel (x86_64)"
    },
    {
        "macos", "macos", "universal", "darwin", 1, {"macos-arm64", "macos-x64"},
        "", "lib", ".a", "lib", ".dylib",
        "-mmacosx-version-min=12.0",
        "-mmacosx-version-min=12.0 -lm -lpthread",
        TORK_KM_EXE | TORK_KM_LIB | TORK_KM_SHARED | TORK_KM_XCFRAMEWORK,
        TORK_KIND_EXE, 1, "macOS Universal (arm64 + x86_64 via lipo)"
    },
    {
        "ios-arm64", "ios", "arm64", "ios", 0, {NULL, NULL},
        "", "lib", ".a", "lib", ".dylib",
        "-arch arm64 -miphoneos-version-min=15.0",
        "-arch arm64 -miphoneos-version-min=15.0 -lm -lpthread",
        TORK_KM_LIB | TORK_KM_XCFRAMEWORK,
        TORK_KIND_LIB, 1, "iOS device (arm64)"
    },
    {
        "iossim-arm64", "ios", "arm64", "iossim", 0, {NULL, NULL},
        "", "lib", ".a", "lib", ".dylib",
        "-arch arm64 -mios-simulator-version-min=15.0",
        "-arch arm64 -mios-simulator-version-min=15.0 -lm -lpthread",
        TORK_KM_LIB | TORK_KM_XCFRAMEWORK,
        TORK_KIND_LIB, 1, "iOS Simulator (arm64)"
    },
    {
        "ios", "ios", "universal", "ios", 1, {"ios-arm64", "iossim-arm64"},
        "", "lib", ".a", "lib", ".dylib",
        "", "",
        TORK_KM_XCFRAMEWORK | TORK_KM_LIB,
        TORK_KIND_XCFRAMEWORK, 1, "iOS XCFramework (ios-arm64 + iossim-arm64)"
    },
    {
        "android-arm64", "android", "arm64", "android24", 0, {NULL, NULL},
        "", "lib", ".a", "lib", ".so",
        "-fPIC",
        "-fPIC -Wl,-z,max-page-size=16384 -lm",
        TORK_KM_EXE | TORK_KM_LIB | TORK_KM_SHARED,
        TORK_KIND_SHARED, 1, "Android ARM64 (API 24+, 16 KiB page aligned)"
    },
    {
        "android-x64", "android", "x64", "android24", 0, {NULL, NULL},
        "", "lib", ".a", "lib", ".so",
        "-fPIC",
        "-fPIC -Wl,-z,max-page-size=16384 -lm",
        TORK_KM_EXE | TORK_KM_LIB | TORK_KM_SHARED,
        TORK_KIND_SHARED, 1, "Android x86_64 emulator (API 24+, 16 KiB page aligned)"
    },
    {
        "android", "android", "universal", "android24", 1, {"android-arm64", "android-x64"},
        "", "lib", ".a", "lib", ".so",
        "-fPIC",
        "-fPIC -Wl,-z,max-page-size=16384 -lm",
        TORK_KM_SHARED | TORK_KM_LIB,
        TORK_KIND_SHARED, 1, "Android multi-ABI (arm64-v8a + x86_64)"
    },
    {
        "linux-x64", "linux", "x64", "gnu", 0, {NULL, NULL},
        "", "lib", ".a", "lib", ".so",
        "-fPIC",
        "-lm -lpthread",
        TORK_KM_EXE | TORK_KM_LIB | TORK_KM_SHARED,
        TORK_KIND_EXE, 1, "Linux x86_64 (GNU)"
    },
    {
        "linux-arm64", "linux", "arm64", "gnu", 0, {NULL, NULL},
        "", "lib", ".a", "lib", ".so",
        "-fPIC",
        "-lm -lpthread",
        TORK_KM_EXE | TORK_KM_LIB | TORK_KM_SHARED,
        TORK_KIND_EXE, 1, "Linux ARM64 (GNU)"
    },
    {
        "windows-x64", "windows", "x64", "msvc", 0, {NULL, NULL},
        ".exe", "", ".lib", "", ".dll",
        "", "",
        TORK_KM_EXE | TORK_KM_LIB | TORK_KM_SHARED,
        TORK_KIND_EXE, 1, "Windows x86_64"
    },
    {
        "windows-arm64", "windows", "arm64", "msvc", 0, {NULL, NULL},
        ".exe", "", ".lib", "", ".dll",
        "", "",
        TORK_KM_EXE | TORK_KM_LIB | TORK_KM_SHARED,
        TORK_KIND_EXE, 1, "Windows ARM64"
    },
    {
        "web-wasm32", "web", "wasm32", "emscripten", 0, {NULL, NULL},
        ".js", "lib", ".a", "", ".wasm",
        "-fwasm-exceptions -sSUPPORT_LONGJMP=wasm",
        "-fwasm-exceptions -sSUPPORT_LONGJMP=wasm -sALLOW_MEMORY_GROWTH=1 -sEXIT_RUNTIME=1",
        TORK_KM_WEB | TORK_KM_EXE | TORK_KM_LIB,
        TORK_KIND_WEB, 1, "WebAssembly (Emscripten wasm32 + native Wasm exceptions)"
    },
    {
        "portable-c99", "portable", "c99", "c99", 0, {NULL, NULL},
        "", "lib", ".a", "", "",
        "", "",
        TORK_KM_CPROJECT,
        TORK_KIND_CPROJECT, 0, "Zero-POSIX portable C99 project (Switch, PS5, Xbox, Unreal, Godot)"
    }
};

size_t tork_target_count(void)
{
    return sizeof(TARGET_PROFILES) / sizeof(TARGET_PROFILES[0]);
}

const TorkTargetProfile *tork_target_at(size_t idx)
{
    if (idx >= tork_target_count())
        return NULL;
    return &TARGET_PROFILES[idx];
}

const TorkTargetProfile *tork_target_find(const char *id)
{
    size_t i;
    if (!id || !*id)
        return NULL;
    for (i = 0; i < tork_target_count(); i++) {
        if (strcmp(TARGET_PROFILES[i].id, id) == 0)
            return &TARGET_PROFILES[i];
    }
    return NULL;
}

const char *tork_target_host_id(void)
{
#if defined(__APPLE__)
#if defined(__aarch64__) || defined(__arm64__)
    return "macos-arm64";
#else
    return "macos-x64";
#endif
#elif defined(_WIN32)
#if defined(_M_ARM64) || defined(__aarch64__)
    return "windows-arm64";
#else
    return "windows-x64";
#endif
#elif defined(__aarch64__)
    return "linux-arm64";
#else
    return "linux-x64";
#endif
}

const char *tork_kind_name(TorkBuildKind kind)
{
    switch (kind) {
    case TORK_KIND_EXE:         return "exe";
    case TORK_KIND_LIB:         return "lib";
    case TORK_KIND_SHARED:      return "shared";
    case TORK_KIND_XCFRAMEWORK: return "xcframework";
    case TORK_KIND_WEB:         return "web";
    case TORK_KIND_CPROJECT:    return "c-project";
    default:                    return "auto";
    }
}

int tork_kind_parse(const char *s, TorkBuildKind *out)
{
    if (!s || !out)
        return 0;
    if (strcmp(s, "exe") == 0)         { *out = TORK_KIND_EXE; return 1; }
    if (strcmp(s, "lib") == 0)         { *out = TORK_KIND_LIB; return 1; }
    if (strcmp(s, "shared") == 0)      { *out = TORK_KIND_SHARED; return 1; }
    if (strcmp(s, "xcframework") == 0) { *out = TORK_KIND_XCFRAMEWORK; return 1; }
    if (strcmp(s, "web") == 0)         { *out = TORK_KIND_WEB; return 1; }
    if (strcmp(s, "c-project") == 0)   { *out = TORK_KIND_CPROJECT; return 1; }
    return 0;
}

const char *tork_kit_config_name(TorkKitConfig cfg)
{
    switch (cfg) {
    case TORK_KIT_DEBUG:           return "debug";
    case TORK_KIT_RELEASE:         return "release";
    case TORK_KIT_RELEASE_MODDING: return "release-modding";
    default:                       return "debug";
    }
}

void tork_home_dir(char *out, size_t cap)
{
    const char *env = getenv("TORK_HOME");
    if (env && *env) {
        snprintf(out, cap, "%s", env);
        return;
    }
    env = cli_home();
    if (env && *env) {
        snprintf(out, cap, "%s/.tork", env);
        return;
    }
    snprintf(out, cap, ".tork");
}

int tork_find_repo_root(char *root, size_t cap)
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
            if (!sl)
                break;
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
