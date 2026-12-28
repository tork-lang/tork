/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
/*
** Single-source target profiles, toolchain discovery (`tork targets`,
** `tork doctor`), target kits (`tork kit`), and multi-target packagers.
*/
#ifndef TORK_TARGET_H
#define TORK_TARGET_H

#include <stddef.h>
#include <stdint.h>

#include "../cli/cli.h"
#include "../aot/aot.h"
#include "../aot/backends/tork2c/tork2c.h"

/* Output kinds for `tork build --aot --kind <kind>`. */
typedef enum TorkBuildKind {
    TORK_KIND_AUTO        = 0, /* target default: exe, or web for web-wasm32, c-project for portable-c99 */
    TORK_KIND_EXE         = 1,
    TORK_KIND_LIB         = 2,
    TORK_KIND_SHARED      = 3,
    TORK_KIND_XCFRAMEWORK = 4,
    TORK_KIND_WEB         = 5,
    TORK_KIND_CPROJECT    = 6
} TorkBuildKind;

/* Bitmask of supported kinds per target profile. */
#define TORK_KM_EXE         (1u << 0)
#define TORK_KM_LIB         (1u << 1)
#define TORK_KM_SHARED      (1u << 2)
#define TORK_KM_XCFRAMEWORK (1u << 3)
#define TORK_KM_WEB         (1u << 4)
#define TORK_KM_CPROJECT    (1u << 5)

/* Kit configurations. */
typedef enum TorkKitConfig {
    TORK_KIT_DEBUG           = 0, /* compiler enabled, -O0/-O1 */
    TORK_KIT_RELEASE         = 1, /* -DTORK_NO_COMPILER, -O2/-O3, locked release */
    TORK_KIT_RELEASE_MODDING = 2  /* compiler enabled, -O2/-O3, sandboxed modding */
} TorkKitConfig;

/* Single-source target profile table entry. */
typedef struct TorkTargetProfile {
    const char *id;            /* canonical id, e.g. "macos-arm64", "ios", "web-wasm32" */
    const char *os;            /* "macos", "ios", "android", "linux", "windows", "web", "portable" */
    const char *arch;          /* "arm64", "x64", "universal", "wasm32", "c99" */
    const char *abi;           /* "darwin", "ios", "iossim", "android24", "gnu", "msvc", "emscripten", "c99" */
    int is_composite;          /* 1 for macos / ios / android umbrella targets */
    const char *subtargets[2]; /* non-NULL subtarget IDs when is_composite == 1 */
    const char *exe_ext;       /* "", ".exe", ".js" */
    const char *lib_prefix;    /* "lib" or "" */
    const char *lib_ext;       /* ".a" or ".lib" */
    const char *shared_prefix; /* "lib" or "" */
    const char *shared_ext;    /* ".dylib", ".so", ".dll" */
    const char *default_cflags;
    const char *default_ldflags;
    unsigned int kinds_mask;
    TorkBuildKind default_kind;
    int kit_supported;         /* 1 if `tork kit build` builds a binary kit for this target */
    const char *description;
} TorkTargetProfile;

/* Resolved external toolchain binaries for a single non-composite target. */
typedef struct TorkResolvedTool {
    int available;
    char cc[CLI_MAXPATH];
    char ar[CLI_MAXPATH];
    char strip[CLI_MAXPATH];
    char sysroot[CLI_MAXPATH];
    char lipo[CLI_MAXPATH];
    char codesign[CLI_MAXPATH];
    char xcodebuild[CLI_MAXPATH];
    char libtool[CLI_MAXPATH];
    char version[256];
    char hint[256];
} TorkResolvedTool;

/* Resolved kit paths for a target + configuration. */
typedef struct TorkKitPaths {
    char dir[CLI_MAXPATH];
    char incdir[CLI_MAXPATH];
    char libdir[CLI_MAXPATH];
    char libtork[CLI_MAXPATH];
    char libaot[CLI_MAXPATH];
    char libhost[CLI_MAXPATH];
    char hash[65];
} TorkKitPaths;

/* ---- Target profile table (target_profile.c) ---- */

size_t tork_target_count(void);
const TorkTargetProfile *tork_target_at(size_t idx);
const TorkTargetProfile *tork_target_find(const char *id);
/* 0 for a target that is listed but cannot be built yet. */
int tork_target_supported(const TorkTargetProfile *p);
const char *tork_target_host_id(void);
const char *tork_kind_name(TorkBuildKind kind);
int tork_kind_parse(const char *s, TorkBuildKind *out);
const char *tork_kit_config_name(TorkKitConfig cfg);
void tork_home_dir(char *out, size_t cap);
/* The Tork source tree AOT builds use: $TORK_REPO_ROOT, the built repository
   around this binary, or the sources embedded in it, unpacked. */
int tork_find_repo_root(char *root, size_t cap);
void tork_clean_sources(void);
void tork_rm_tree(const char *dir);

/* ---- Toolchain discovery & CLI (`tork targets`, `tork doctor`) (doctor.c) ---- */

int tork_target_resolve_tool(const TorkTargetProfile *p, TorkResolvedTool *out);
int tork_run_capture(char *const *argv, char *out, size_t cap);
int tork_run_sync(char *const *argv);
int cmd_targets(int argc, char **argv);
int cmd_doctor(int argc, char **argv);

/* ---- Target kits (`tork kit`) (kit.c) ---- */

int tork_kit_ensure(const char *root, const TorkTargetProfile *p, TorkKitConfig cfg,
                    int verbose, TorkKitPaths *out);
int cmd_kit(int argc, char **argv);

/* ---- Multi-target packager (packager.c) ---- */

typedef struct TorkPackagerInput {
    const char *root;
    const char *product;
    const char *cdir;
    const char *const *cfiles;
    uint32_t ncfiles;
    const char *header_path;   /* optional generated C header path */
    const char *out_path;      /* target output path/dir */
    const AotBuildOpt *opt;
} TorkPackagerInput;

int tork_packager_build(const TorkPackagerInput *in);

#endif
