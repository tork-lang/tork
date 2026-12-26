# Deployment architecture

Tork ships both a bytecode deployment path (`tork build`, `--c-array`, release
hardening) and an ahead-of-time **Tork -> TIR -> C99** multi-target pipeline
(`tork targets`, `tork doctor`, `tork kit`, `tork build --aot --target <id>
--kind <kind>`, and the standard hybrid host `hosts/torkhost/`).

Higher-level app shells (Xcode/Gradle templates), generated Swift/Kotlin
bindings, multi-threaded worker states, and remote device debug channels
described in the later sections of this reference remain future design notes.

For the supported CLI and embedding APIs, see [embedding](README.md),
[builds](../toolchain/build.md), [packages](../toolchain/packages.md),
[Task](../library/task.md), and [debugging](../toolchain/debug.md).

## Overview

### Available components

| Piece | Available behavior |
|---|---|
| Bytecode | `tork build --bytecode file.tork`; bundles (`.tkb`) per package product; C arrays (`--c-array`); release hardening (`--strip`, `--profile`, `--encrypt`, `--mangle`) ([build.md](../toolchain/build.md)) |
| Bundle loading | `tkL_loadbundle` + `tkL_openrequire`, also in hosts built with `TORK_NO_COMPILER` |
| Ahead-of-time C99 (`--aot`) | `Tork -> TIR -> C99` with automatic type/effect unboxing, C-header direct host calls (`--extern-header`), `struct` packed arrays, `@forbid(Alloc)` verification, parallel SHA-256 shard caching, and C99/C11 host headers (`--emit-header`) |
| Targets & kits | `tork targets`, `tork doctor`, `tork kit build\|list\|clean` building content-addressed per-target kits under `$TORK_HOME/kits/` (with `-DTORK_NO_COMPILER` for `--release`) |
| Multi-target packaging | `--kind exe\|lib\|shared\|xcframework\|web\|c-project` for macOS (including universal `lipo`), iOS XCFrameworks, Linux, Windows, Android, WebAssembly (`web-wasm32`), and zero-POSIX console/engine exports (`portable-c99`) |
| Hybrid host (`hosts/torkhost/`) | `tork_host.h` (`libtorkhost.a`) hosts AOT C modules and hot-reloadable VM modules (`mode: .hybrid` in `Package.tork`) inside one `tk_State`, while `--release` locks all targets to AOT with zero `.tkb` bytecode |
| Task scheduling | the host drives `tk_taskstep(L, now, budget)` and `tk_tasknext(L)` ([task.md](../library/task.md)) |
| WebAssembly | Playground at [tork-lang.org](https://tork-lang.org) and AOT `--target web-wasm32` (`emcc -fwasm-exceptions -sSUPPORT_LONGJMP=wasm`) |
| Debugger | `tork debug`, `tork debug --dap`, in the `tork` process |
| Platforms | See [embedding](README.md) and `tork targets` for the complete list of supported host and cross targets. |

### Architecture sketch

```
                    ┌────────────────────────────────────────────────────────────┐
 Package.tork  ───► │ tork build --target <id> --kind <kind>                     │
 Sources/           │   A targets & toolchains   B kits (runtime per target)     │
 Assets/            │   C standard host          D appended executables          │
 Native/            │   E whole-product AOT      F ELF / Mach-O platforms / COFF │
                    │   H manifest, constants, assets   M native extensions      │
                    └────────────┬───────────────────────────────────────────────┘
                                 │
     ┌───────────────┬───────────┼─────────────┬──────────────┬──────────────┐
     ▼               ▼           ▼             ▼              ▼              ▼
  macOS/Linux     Windows      iOS          Android         Web          dev loop
  exe, lib        exe, lib     xcframework  .so, app        notes.js     tork run --target
  (D, E, F)       (G)          app (I)      (J)             (K)          --hot (L)

                     The app platform (a separate project): the app platform (separate project) supplies
                     the shells (Xcode/Gradle/HTML templates) and App modules.

                     A shared library for native iOS and Android apps: a Tork library used from existing Swift and Kotlin
                     apps through generated, typed APIs (SwiftPM package, Gradle module).

                     Worker states: using several cores: worker states on other threads (Web Workers on the web)
                     for heavy computation, exchanging copied values.

                     Debugging everywhere: apps, libraries, Xcode and release crashes: one source-level debugger on every target, for apps and
                     for libraries inside native apps; LLDB commands; release symbolication.
```

A game engine is another host of libtork
and can use any part (kits, the standard host, AOT for a whole product)
without depending on the app platform.

---

## Architectural constraints

These hold for every component. A component must satisfy the constraints before its interface is available.

### The runtime is not modified

| Area | Rule |
|---|---|
| `libtork/src/vm/`, `libtork/src/lib/`, `libtork/src/bytecode/` | **no change** |
| `libtork/include/tork.h`, `tork_lib.h`, `tork_compile.h` | **no change** |
| Bytecode format, opcodes, `TK_BCVERSION` | **no change** |
| Bundle format `.tkb` and `tkL_loadbundle` | **no change** (new data travels in a separate container, [Interpreted executables without a linker](#interpreted-executables-without-a-linker)) |
| Value representation, GC, allocator, tables, strings | **no change** |
| `libtork/src/compiler/` | **no change**, except none is needed: build constants use the existing `knownlibs`/`libconstant` options ([Application manifest, build constants and assets](#build-constants-without-runtime-cost)) |
| Native backend | Not implemented. Object writers, target selection and calling conventions below require a separate backend; no code generator is part of current libtork. |

New code lives in new places:

| New folder (illustrative) | Contents | May depend on |
|---|---|---|
| `hosts/` | the standard host library `torkhost` and its per-target glue ([The standard host library](#the-standard-host-library)) | `libtork`, `batteries` |
| `toolchain/target/` | targets, toolchains, kits, packaging, payload writers | `libtork`, `hosts` (as data/sources), `toolchain/cli` |
| `toolchain/dev/` | the dev server: reload, device launch | `toolchain/cli` |

`libtork` must not depend on any of them (existing dependency rules,
[contributing.md](../contributing.md)).

### Performance must not degrade

- **Runtime:** for every existing benchmark, the libtork objects that run it
  are the same bytes as before. This is checked mechanically: the
  `libtork/src/vm` and `lib` object files built before and after a part must
  hash equal ([Verification, test matrix and performance gates](#the-runtime-unchanged-check)). Identical bytes rule
  out a runtime regression; the official benchmark suite is still run for each configuration, as R1 requires.
- **Native code:** once native host targets exist, `tork disasm --native=asm`
  of the benchmark workloads and `tork build --native-object` output are
  byte-identical before and after.
- **New paths have their own budgets** (startup, size, memory), measured
  against the existing equivalent: a packaged program must start no slower
  than `tork run --bytecode` of the same bundle, and the WebAssembly runtime
  must run no slower than the Playground build with the same flags.
  [Verification, test matrix and performance gates](#verification-test-matrix-and-performance-gates) lists
  every gate.

### Everything generated goes under `build/` or the package's `.build/`

R5 holds. Kits are cached outside the repo, in `$TORK_HOME`
([Target kits: the runtime built for each target](#kit-cache-layout)). Templates that the user owns after the
first build (`ios/`, `android/`) are created once in the package; this is
the one deliberate exception, and it is opt-in ([iOS](#the-app-kind-and-shells)).

### Original code only

R4 holds. Dart is studied for **ideas** (referenced by path in the Dart SDK
below); nothing is copied, translated or linked. Object-file writers,
payload readers, the JS loader and the dev protocol are written from
scratch for Tork.

---

## Architectural comparisons

| Dart (SDK path) | What it does | What Tork takes |
|---|---|---|
| `pkg/dartdev/lib/src/commands/compile.dart` | `dart compile exe|aot-snapshot|jit-snapshot|kernel|js|wasm`; `--target-os/--target-arch` cross-compilation (`crossCompilationTarget`, `resolveTargetBinaries`) | one `--target` flag; prebuilt pieces per target resolved by the tool ([Targets and toolchain discovery](#targets-and-toolchain-discovery), [B](#target-kits-the-runtime-built-for-each-target)) |
| `pkg/dart2native/lib/dart2native.dart` (`writeAppendedExecutable`) | standalone exe = prebuilt `dartaotruntime` + appended snapshot + footer (offset, magic) for ELF | appended **interpreted** executables with no linker ([Interpreted executables without a linker](#interpreted-executables-without-a-linker)) |
| `pkg/dart2native/lib/dart2native_macho.dart`, `macho.dart` | inserts the payload as a Mach-O `LC_NOTE` before `__LINKEDIT`, then re-signs ad hoc with `codesign` | same idea for macOS runners, with Tork's own Mach-O editor ([Embedding the payload per executable format](#embedding-the-payload-per-executable-format)) |
| `pkg/dart2native/lib/dart2native_pe.dart` | adds a PE section holding the snapshot | the Windows runner's `.tork` section ([Interpreted Windows first](#interpreted-windows-first)) |
| `runtime/bin/snapshot_utils.cc` (`TryReadAppendedAppSnapshot*`) | the runtime finds the payload in its own executable per format | `tkh_appended` ([Finding an appended payload](#finding-an-appended-payload)) |
| `runtime/vm/elf.cc`, `--snapshot-kind=app-aot-elf|assembly` | Dart writes its own ELF; iOS uses assembly that Xcode assembles | direct object emission would need Mach-O, ELF/COFF and the iOS platform tags ([Object formats and cross-compiling native code](#object-formats-and-cross-compiling-native-code)) |
| `pkg/dartdev/lib/src/commands/build.dart` (`dart build cli`) | app bundle `bundle/bin`, `bundle/lib` per OS/arch | output layout per target and kind ([Output layout](#output-layout)) |
| `pkg/dartdev/lib/src/native_assets*.dart`, hooks | packages build native code per target through build hooks (arbitrary Dart code) and bundle it | **declarative** native targets, no build-time code execution ([Native extensions](#native-extensions)) |
| `runtime/docs/hot-reload.md` | late binding of methods, immutable methods, state retained, atomic accept/reject | reload semantics on the public C API ([Development loop: run on device, hot restart, hot reload](#hot-reload-semantics)) |
| `runtime/include/dart_native_api.h` (`Dart_CObject`) | values detached from the managed heap, as a tagged C structure, to cross into native code | one encoded buffer per call for composite values ([The boundary value encoding](#the-boundary-value-encoding)) |
| `sdk/lib/ffi/native_finalizer.dart` (`NativeFinalizer`) | native resources released when the managed object holding them is collected | callback contexts released by a userdata finalizer ([Callbacks from Tork into the app](#callbacks-from-tork-into-the-app)) |
| Flutter's model (embedder + engine + AOT) | per-platform embedder around an AOT app | the standard host + shells from the app platform ([the standard host](#the-standard-host-library), [N](#the-app-platform-a-separate-project)) |

**What Tork does not take:**
- **Whole-program type-flow AOT.** Dart's AOT speed comes from sound static
  types. Tork's semantics are dynamic: AOT code keeps its guards, and gains
  come from no compile step, no executable memory, and predictable speed.
- **Downloading prebuilt runtimes.** Tork is pure C99, so every target's
  runtime is built from source on the developer's machine in seconds
  ([Target kits: the runtime built for each target](#target-kits-the-runtime-built-for-each-target)).
- **Build hooks that run code.** Manifests stay sandboxed ([packages.md](../toolchain/packages.md#the-manifest)).

---

## Vocabulary

| Term | Meaning |
|---|---|
| **target** | an OS + architecture (+ variant) to build for, e.g. `ios-arm64`, `web-wasm32` ([Target identifiers](#target-identifiers)) |
| **toolchain** | the C compiler, archiver and linker for a target (Xcode clang, NDK clang, Emscripten, MSVC/clang-cl) |
| **kit** | libtork, the batteries and the standard host, compiled for one target and configuration, cached in `$TORK_HOME` ([Target kits: the runtime built for each target](#target-kits-the-runtime-built-for-each-target)) |
| **runner** | a prebuilt executable in a kit that runs an appended payload ([Interpreted executables without a linker](#interpreted-executables-without-a-linker)) |
| **standard host** | `torkhost`: the C library that starts a product, binds its native code, drives tasks, exposes assets ([The standard host library](#the-standard-host-library)) |
| **product** | an executable, library or application product of a package |
| **payload** | the data a packaged product carries: bundle, assets, manifest, build constants ([Payload format (`TKAP`)](#payload-format-tkap)) |
| **kind** | what `tork build` produces for a target: `exe`, `lib`, `shared`, `xcframework`, `web`, `app`, and for libraries with bindings `swiftpm`, `gradle`, `aar` ([Output kinds](#output-kinds), [Output kinds](#output-kinds)) |
| **worker** | another `tk_State` of the same product on its own thread, exchanging copied values with its owner ([Worker states: using several cores](#worker-states-using-several-cores)) |
| **debug agent** | the part of a debug `torkhost` that serves breakpoints, stepping and inspection to `tork` over the dev channel ([The debug agent](#the-debug-agent)) |
| **bindings** | generated C, Swift and Kotlin APIs over a library product's public, typed declarations ([A shared library for native iOS and Android apps](#a-shared-library-for-native-ios-and-android-apps)) |
| **shell** | a platform project template (Xcode project, Gradle project, HTML page) that turns a product into an app ([The app platform (a separate project)](#the-app-platform-a-separate-project)) |
| **mode** | `interpreted` (bytecode only) or `native` (bytecode + AOT objects) |
| **configuration** | `debug` (dev host, reload channel, debug info 2, `-O 0`) or `release` (`-O 2` **Illustrative**, no dev channel) |

---

## Checker integration

The [checker](../toolchain/check.md), [language server](../toolchain/lsp.md)
and [diagnostic catalog](../toolchain/diagnostics.md) define the current
conventions for structured tooling. The interfaces below extend those
conventions in the unimplemented deployment design.

### Shared conventions

| Tooling convention | Applied here |
|---|---|
| Structured output: one JSON document per one-shot `--json` command; protocol blocks are exactly `type` + `data`; a response carries its result or `data.error` (with `reason` and `message`), never both, and no status fields | every `--json` output of this design ([Commands](#commands)), the dev channel ([The dev host](#the-dev-host)) and the debug agent messages ([The debug agent](#the-debug-agent)) |
| Diagnostics: `code` (`Ennnn`/`Wnnnn`), `severity`, `message`, `range`, optional `related`, grouped by file under `data.files` | build, manifest and bindings diagnostics ([Commands](#commands), [Tests](#tests), [What is exported](#what-is-exported)) |
| Exit codes 0 / 1 / 2: success / any source diagnostic / operation or usage failure (`data.error`) | every new command; a failed compile, link or signing step is an operation failure |
| Source-diagnostic identities come only from the [catalog](../toolchain/diagnostics.md)'s single registry; codes are never inferred from messages | new source diagnostics of this design ([4.3](#new-source-diagnostics-need-catalog-identities)) |
| Root-first discovery: `tork --help` lists every *installed* command; nothing pending is advertised; human and structured help come from one command metadata | each new command and flag appears in root help when implemented ([Commands](#commands)) |
| Runtime performance never slower; evidence under `build/`; R1 | [1. Invariants](#architectural-constraints) |

### Target-aware checking

Target-aware checking would need these additional inputs per build:

- the **target** (`Build.os == "web"` branches; modules that exist only on
  some targets, such as `Web`);
- the **build constants** (`-D` defines and the manifest's `defines`,
  [Build constants without runtime cost](#build-constants-without-runtime-cost)).

Two interface alternatives ([Open decisions](#design-alternatives)):

1. **Manifest-driven (illustrative):** `tork check` reads `defines` and the
   declared platforms from `Package.tork`. It checks shared code against the
   union of the declared platforms' modules, and reports a use of a
   target-only module outside a matching `Build.os` guard. No new flag is
   needed.
2. **Flags:** add `--target <id>` and `--define NAME=VALUE` to the checker
   grammar, its help, schema and session rules. These options are not part of the current
   [checker interface](../toolchain/check.md).

Installed commands are discovered through the existing command metadata.
Unimplemented commands and flags must not appear in installed help.

### New source diagnostics need catalog identities

These findings point at source positions, so they are source diagnostics and
get `Ennnn`/`Wnnnn` allocations in the catalog before being emitted:

| Finding | Part | Illustrative severity |
|---|---|---|
| invalid application/library/native settings in `Package.tork` (missing required key, unknown permission, unknown platform, wrong value type) | [H](#checker-definitions-for-the-manifest-and-the-new-modules) | error |
| a target-only module used outside a matching `Build.os` guard | [4.2](#target-aware-checking) | warning |
| a `Worker("…")` literal naming a module that is not in the product | [Products and packaging](#products-and-packaging) | warning |
| a public declaration skipped by bindings (untyped, unsupported type) | [What is exported](#what-is-exported) | warning (error with `exported: "strict"`) |
| `import` of a native target not built for the current platform | [Building](#building) | error |

Failures that are not about a source position stay **operation errors**
(`data.error`): a missing toolchain, a failed link, a signing failure, an
unreachable device, a corrupted payload.

### Analysis prerequisites

Bindings and target-aware validation require retained declaration records,
stable diagnostic identities, bounded analysis, and accurate `async`/`throws`
metadata. The current [checker contract](../toolchain/check.md) describes the
available facts and their dynamic boundaries. A generator must stop on an
operation failure rather than emit a partial API.

---

## Targets and toolchain discovery

one vocabulary for targets, a way to see which ones this machine
can build, and the `--target` flag on `tork build` and `tork run`.

### Target identifiers

Form: `<os>-<arch>` with an optional variant. **Illustrative** list:

| Target | Mode(s) | Object format | Notes |
|---|---|---|---|
| `macos-arm64` | interpreted, native | Mach-O (macOS) | arm64 macOS |
| `macos-x64` | interpreted, native | Mach-O (macOS) | x64 macOS, including Rosetta 2 |
| `linux-x64` | interpreted, native | ELF | needs the ELF writer ([ELF](#elf)) |
| `linux-arm64` | interpreted, native | ELF | |
| `windows-x64` | interpreted; native after [Native code on Windows](#native-code-on-windows) | COFF | |
| `windows-arm64` | interpreted; native after G2 | COFF | |
| `ios-arm64` | native, interpreted | Mach-O (iOS) | device |
| `iossim-arm64` | native, interpreted | Mach-O (iOS simulator) | Apple Silicon simulator |
| `iossim-x64` | native, interpreted | Mach-O (iOS simulator) | Intel simulator (**Illustrative**: optional) |
| `android-arm64` | native, interpreted | ELF | `arm64-v8a` |
| `android-x64` | native, interpreted | ELF | emulator |
| `android-arm32` | interpreted | — | `armeabi-v7a`; no 32-bit code generator (**Illustrative**: optional) |
| `web-wasm32` | interpreted | — | The web: one file in any page |

Aliases: `host` (the machine running `tork`), `ios` = `ios-arm64` +
`iossim-arm64`, `android` = `android-arm64` + `android-x64`, `web` =
`web-wasm32`, `macos` = `macos-arm64` + `macos-x64` (a universal binary,
[Output layout](#output-layout)).

### Toolchains

`tork` finds a C toolchain per target. The order: command-line flags, then
`$TORK_HOME/toolchains.json`, then auto-detection.

| Target family | Auto-detected toolchain |
|---|---|
| `macos-*`, `ios*-*` | `xcrun --sdk macosx|iphoneos|iphonesimulator clang`, `libtool`, `lipo`, `codesign` |
| `linux-*` | `cc` for the host arch; `clang --target=<triple> --sysroot=<dir>` for cross (sysroot from `toolchains.json`) |
| `android-*` | `$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/<host>/bin/<triple><api>-clang` |
| `windows-*` | `cl` or `clang-cl` on Windows; `clang --target=x86_64-pc-windows-msvc` with an SDK sysroot elsewhere |
| `web-wasm32` | `emcc` (Emscripten, already used by the Playground) |

`$TORK_HOME/toolchains.json` (written by the user or by `tork doctor --write`):

```json
{
  "linux-arm64": {
    "cc": "clang",
    "cflags": ["--target=aarch64-linux-gnu", "--sysroot=/opt/sysroots/aarch64"],
    "ar": "llvm-ar",
    "ld": "clang",
    "ldflags": ["--target=aarch64-linux-gnu", "--sysroot=/opt/sysroots/aarch64", "-fuse-ld=lld"]
  },
  "android-arm64": { "ndk": "/Users/me/Library/Android/sdk/ndk/27.0.12077973", "api": 26 }
}
```

### Output kinds

| Kind | What it is | Targets |
|---|---|---|
| `exe` | a standalone executable | macOS, Linux, Windows |
| `lib` | a static library + header exposing the product (`<name>_product()`) | all native targets |
| `shared` | a shared library (`.so`, `.dylib`, `.dll`) exposing the product | macOS, Linux, Windows, Android |
| `xcframework` | `lib` for device + simulator (and optionally macOS) in one XCFramework | Apple |
| `web` | a single `.js` file (or split files) defining a custom element | `web-wasm32` |
| `app` | a platform app built through a shell (`.app`/`.ipa`, `.apk`/`.aab`, HTML page) | iOS, Android, macOS, web; needs The app platform (a separate project) |
| `swiftpm`, `gradle`, `aar` | a library product with generated Swift or Kotlin bindings ([Output kinds](#output-kinds)) | Apple, Android |

**Illustrative** defaults: `exe` for desktop targets, `xcframework` for `ios`,
`shared` for `android`, `web` for `web-wasm32`.

### Output layout

```
.build/
  <target>/<configuration>/<product>/        one folder per target/config/product
     notes                                   kind exe
     libnotes.a, notes.h                     kind lib
     libnotes.so                             kind shared
     product.c, objects/*.o, payload.tkap    intermediates (kept for inspection)
  apple/<configuration>/Notes.xcframework    kind xcframework
  macos/<configuration>/notes                universal (lipo) when --target macos
  web/<configuration>/notes.js               kind web
```

The existing outputs of `tork build` with no `--target` are unchanged
(`.build/<product>.tkb`).

### Commands

```
tork targets [--json]
    Lists every target, whether this machine can build it (toolchain found),
    the modes it supports, and whether its kit is built.

tork doctor [--json] [--write]
    Checks every toolchain (versions, SDK paths, NDK API levels, emcc), the
    signing identities on macOS, adb/simctl/devicectl, and prints what is
    missing for each target. --write records what it found in toolchains.json.

tork build [product] --target <id>[,<id>...] [--kind <kind>]
           [--mode interpreted|native] [--debug|--release]
           [-O level] [-D name=value]... [--cpu baseline|native]
           [--seed hex] [--shell path] [-o dir] [--json]
    Builds a product for targets (the packaging and platform sections). Without --target: existing bytecode behavior.

tork run [product] --target <id> [--device <id>] [--hot] [args...]
    Builds a debug product, installs it, runs it with the dev channel (Development loop: run on device, hot restart, hot reload).

tork devices [--json]
    Lists simulators, emulators, attached devices and browsers (Development loop: run on device, hot restart, hot reload).
```

Exit codes follow the shared rule ([4.1](#shared-conventions)):
0 success; 1 a source diagnostic (in the manifest or the sources); 2 a usage
error or an operation failure (missing toolchain, failed link or signing,
unreachable device). `--json` prints one
document with the checker's envelope, a result or `data.error`, never both:

```json
{"type": "build.response", "data": {
  "products": [
    {"product": "notes", "target": "macos-arm64", "kind": "exe", "mode": "native",
     "configuration": "release", "path": ".build/macos-arm64/release/notes/notes",
     "size": 812344, "modules": 14, "native_modules": 14, "seed": "9f3c0a5e11d2b744"}
  ],
  "files": [
    {"file": "Package.tork", "diagnostics": []}
  ]
}}
```

```json
{"type": "build.response", "data": {"error": {"reason": "unavailable-toolchain",
  "message": "no iOS SDK found: install Xcode or run 'tork doctor' for details"}}}
```

`targets`, `doctor`, `devices`, `kit list` and `bindings` use the same
envelope (`targets.response`, `doctor.response`, …). New `data.error`
reasons (`unavailable-toolchain`, `link-failed`, `signing-failed`,
`device-unavailable`, `invalid-payload`) are added to the shared reason list
with their part. Only implemented commands and flags appear in `tork --help` and structured help.

### Validation

**Tests:** `tork targets --json` lists the host target as buildable; an
unknown target exits 2 with the list of valid ids; `doctor` with a fake
`toolchains.json` reports a missing compiler by path.

---

## Target kits: the runtime built for each target

have libtork, the batteries and the standard host compiled for each
target, without shipping binaries and without the developer touching C.

### What a kit is

A kit is the output of compiling Tork's own sources with a target's
toolchain, once per (Tork version, target, configuration, battery set,
flags). Libtork is pure C99 and small (the runtime without compiler is under
20K lines, per [Embedding](../embedding/README.md#rules)), so a kit
builds in seconds.

| File in a kit | Contents |
|---|---|
| `lib/libtork.a` | libtork with `TORK_NO_COMPILER`, in both configurations: debug devices receive compiled bytecode from `tork` ([The dev host](#the-dev-host)) |
| `lib/libtork_codegen.a` | the code generator's **binding** part only for native modes (objects are bound, never compiled on device) |
| `lib/libtork_<battery>.a` | each enabled battery |
| `lib/libtorkhost.a` | the standard host ([The standard host library](#the-standard-host-library)) |
| `bin/tork-runner` (`.exe` on Windows) | the runner for appended executables (desktop targets) |
| `wasm/tork-runtime.wasm`, `wasm/loader.js` | the web runtime (web target, [The web: one file in any page](#the-web-one-file-in-any-page)) |
| `include/` | `tork.h`, `tork_lib.h`, `tork_codegen.h`, `tork_host.h`, battery headers |
| `layout.bin` | the target's struct layout table ([Layout table and ABI check](#layout-table-and-abi-check)) |
| `kit.json` | how it was built ([`kit.json`](#kitjson)) |

**Note to verify during B:** whether "binding only" can be separated from
the rest of the code generator without changing it. If not, the kit links the
whole `tork_codegen` library; the size budget ([Gates per part](#gates-per-part)) then
includes it.

### Kit cache layout

```
$TORK_HOME/                          default ~/.tork (Windows: %LOCALAPPDATA%\tork)
  toolchains.json
  kits/0.2.0/
    ios-arm64/release-6c1a…/         <configuration>-<hash of the kit inputs>
      kit.json  layout.bin  include/  lib/
    web-wasm32/release-91be…/
      kit.json  wasm/tork-runtime.wasm  wasm/loader.js
```

The hash covers: Tork version, the source hashes of every compiled file,
compiler path and version string, flags, battery set and configuration. A
change in any of them builds a new kit; `tork kit clean` removes old ones.

### `kit.json`

```json
{
  "tork": "0.2.0",
  "bytecode": 7,
  "target": "ios-arm64",
  "configuration": "release",
  "toolchain": {"cc": "/usr/bin/xcrun -sdk iphoneos clang", "version": "Apple clang 17.0.0"},
  "cflags": ["-std=c99", "-O2", "-arch", "arm64", "-mios-version-min=15.0", "-DTORK_NO_COMPILER"],
  "batteries": ["foundation", "math", "concurrency", "logging", "networking"],
  "objabi": "5b17e0c2",
  "layout": "sha256:…",
  "files": {"lib/libtork.a": "sha256:…", "lib/libtorkhost.a": "sha256:…"}
}
```

### Layout table and ABI check

Native code embeds offsets of runtime structures (the ABI fingerprint in
`tkn_object.c` mixes `sizeof`/`offsetof` of `tk_State`, `tki_Global`,
`tki_Frame`, `tki_Proto`, `tki_Table`, …). The code generator runs on the
build machine, so it emits **the build machine's** offsets. Before writing an
object for another target, the toolchain must prove the target's layout is
the same.

The kit build compiles one generated C file **for the target** (never run):

```c
/* generated: build/kits/…/layout.c — compiled with the target's cc -c */
#include "tk_state.h"   /* private headers, same include path as libtork */
const unsigned long long tork_layout[] = {
    0x544B4C59u,                         /* 'TKLY' */
    sizeof(void *), sizeof(tk_Value),
    sizeof(tk_State), offsetof(tk_State, ci), offsetof(tk_State, stack),
    offsetof(tk_State, top), offsetof(tk_State, g), offsetof(tk_State, singlestep),
    sizeof(tki_Global), offsetof(tki_Global, native), offsetof(tki_Global, builtins),
    offsetof(tki_Global, interruptreq),
    /* … every term tkn_objabi mixes, in the same order … */
};
```

`tork` reads the constants back from the produced object's data section
(Mach-O `__DATA,__const`, ELF `.rodata`, COFF `.rdata`; no relocations are
involved) and compares them with its own. **Different layout → native mode is
refused for that target** with a clear message, and interpreted mode still
works. In practice all 64-bit targets with the same alignment rules agree.
`wasm32` never uses native mode.

### Kit build commands

```
tork kit build <target>... [--debug|--release] [--batteries a,b,…]
tork kit path <target> [--debug|--release]        prints the kit folder
tork kit list [--json]
tork kit clean [--all]
```

`tork build --target` builds missing kits automatically. A kit build is a
plain sequence of compiler invocations driven by `tork` itself, with no make
or CMake required. For example, for `ios-arm64` release:

```
xcrun -sdk iphoneos clang -std=c99 -O2 -arch arm64 -mios-version-min=15.0 \
      -DTORK_NO_COMPILER -Ilibtork/include -Ilibtork/src/vm -Ilibtork/src/bytecode \
      -c libtork/src/vm/tk_api.c -o $KIT/obj/vm/tk_api.o
…                                            # every runtime and lib file
xcrun -sdk iphoneos libtool -static -o $KIT/lib/libtork.a $KIT/obj/vm/*.o $KIT/obj/lib/*.o
```

The sources come from the `tork` installation: `share/tork/src/` holds
libtork, batteries and hosts sources, installed with the command (the same
sources `make dist` amalgamates). **Illustrative:** kits compile the amalgamation
(`build/dist/tork.c`) plus separate battery and host files, so a kit is a
handful of compiler invocations.

### Gates

- A kit's `libtork.a` for the host target, built by `tork kit build host`,
  contains object files whose code sections hash equal to `make`'s build
  with the same flags ([The runtime-unchanged check](#the-runtime-unchanged-check)).
- Kit build time for one target: reported, no gate (**Illustrative**: < 10 s on
  the reference machine).

---

## The standard host library

one small C library that starts any packaged product the same way
on every target, so packagers and shells never write runtime glue.
It uses **only the public C API**.

### API: `hosts/include/tork_host.h`

```c
/* SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung. */
#ifndef TORK_HOST_H
#define TORK_HOST_H
#include <stddef.h>
#include <stdint.h>
#include "tork.h"
#include "tork_codegen.h"

/* A module with ahead-of-time code: its module name and one object per CPU
   variant, best first (docs/toolchain/targets.md). */
typedef struct tkh_Module {
    const char *name;
    const tk_CodegenObject *const *variants;
    uint32_t nvariants;
} tkh_Module;

/* Everything a packaged product carries. Generated by tork build (product.c)
   or read from an appended payload (tkh_appended). */
typedef struct tkh_Product {
    uint32_t version;                 /* TKH_PRODUCT_VERSION */
    const char *name;
    const char *entry;                /* module name of the entry */
    uint64_t hash_seed;               /* the seed native objects were built with */
    const unsigned char *bundle;      /* .tkb bytes; modules without objects */
    size_t bundle_size;
    const tkh_Module *modules;        /* modules with objects; their chunks come from the objects */
    uint32_t nmodules;
    const unsigned char *assets;      /* TKAS archive or NULL (Application manifest, build constants and assets) */
    size_t assets_size;
    const unsigned char *constants;   /* build constants (Application manifest, build constants and assets) */
    size_t constants_size;
    uint32_t batteries;               /* TKH_BATTERY_* opened before the entry */
} tkh_Product;

#define TKH_PRODUCT_VERSION 1
enum {
    TKH_BATTERY_FOUNDATION = 1 << 0, TKH_BATTERY_MATH = 1 << 1,
    TKH_BATTERY_CONCURRENCY = 1 << 2, TKH_BATTERY_LOGGING = 1 << 3,
    TKH_BATTERY_INSPECT = 1 << 4, TKH_BATTERY_SYSTEM = 1 << 5,
    TKH_BATTERY_TESTING = 1 << 6, TKH_BATTERY_NETWORKING = 1 << 7
};

typedef struct tkh_Config {
    size_t heap_limit;                /* 0: none */
    int argc;
    char **argv;                      /* CommandLine.arguments (System battery) */
    int native;                       /* bind ahead-of-time objects: 1 (default) or 0 */
    void (*output)(void *ud, int stream, const char *s, size_t n);   /* print/errors; NULL: stdout/stderr */
    void (*opened)(void *ud, tk_State *L);    /* after libraries, before the entry: platform modules */
    void (*wake)(void *ud);           /* any thread: schedule a tkh_step soon (Worker states: using several cores) */
    void *ud;
} tkh_Config;

typedef struct tkh_App tkh_App;

/* Creates the state: libraries, batteries, require over the product's modules,
   Assets and Build modules, native objects bound. NULL with err filled. */
tkh_App  *tkh_create(const tkh_Product *p, const tkh_Config *cfg, char *err, size_t errcap);
/* Runs the entry chunk. 0, or 1 with the error reported through output. */
int       tkh_start(tkh_App *a);
/* One turn of the event loop: due timers and ready tasks, until budget
   seconds pass (<= 0: no limit). Returns seconds until the next turn is
   needed: 0 (work is ready), > 0 (a timer), TKH_IDLE (waiting for the host),
   or TKH_DONE (no task left). */
double    tkh_step(tkh_App *a, double now, double budget);
#define TKH_IDLE (-1.0)
#define TKH_DONE (-2.0)
tk_State *tkh_state(tkh_App *a);
int       tkh_exitcode(tkh_App *a);       /* System.exit's code, or 0/1 */
void      tkh_destroy(tkh_App *a);

/* A command-line program: create, start, loop (sleeping until timers), exit code. */
int       tkh_main(const tkh_Product *p, int argc, char **argv);

/* The payload appended to an executable (Interpreted executables without a linker), as a product. */
const tkh_Product *tkh_appended(const char *exepath, char *err, size_t errcap);
const char       *tkh_selfpath(char *buf, size_t cap);   /* this executable's path */

#endif
```

### What `tkh_create` does, in order

1. `tk_newstate(alloc, ud, &cfg)` with `hash_seed = product->hash_seed`
   (required for objects to bind, [native objects](#ahead-of-time-compilation-of-a-whole-product)) and `heap_limit`.
2. `tk_openlibs(L)`; open the batteries in `product->batteries`.
3. Replace the global `print` with a C function that writes through
   `cfg->output` when set (the base library's `print` writes to `stdout`).
   This uses `tk_pushcfunction` + `tk_setglobal`, before sandboxing.
4. Register the **Build** module from `product->constants` and the
   **Assets** module from `product->assets` ([Application manifest, build constants and assets](#application-manifest-build-constants-and-assets)).
5. Native modules: when `cfg->native` and the code generator is present,
   `tk_codegen_create(L)`; for each `tkh_Module`, take the chunk from the first
   variant (`tk_codegen_objectchunk`) and register a loader
   (`tkL_registermodule`) that loads it with `tk_load` and binds it with
   `tk_codegen_bindobject`, trying variants in order until one returns
   `TK_CODEGEN_OK`. `TK_CODEGEN_MISMATCH` on every variant leaves the module
   interpreted, which is correct but slower. A debug build prints a one-line
   warning for that case.
6. `tkL_loadbundle(L, bundle, size)` for the remaining modules (unchanged
   loader), then `tkL_openrequire(L)`.
7. `cfg->opened(ud, L)`: platform modules from a shell (The app platform (a separate project)).
8. `tk_sandbox(L)`.

`tkh_start` requires the entry module and calls it under `tk_pcall`. Errors
go through `tk_settaskerror` and `cfg->output`.

### The event loop contract

`tkh_step` wraps `tk_taskstep(L, now, budget)` and `tk_tasknext(L)`. Every
platform drives it the same way:

| Platform | Driver |
|---|---|
| CLI (`tkh_main`) | loop: step; sleep `next` seconds; stop at `TKH_DONE` |
| iOS/macOS app | `CADisplayLink`/`CVDisplayLink` while frames are needed; otherwise a `CFRunLoopTimer` armed to `next` |
| Android | `ALooper` callbacks + `Choreographer` frames |
| Web | `requestAnimationFrame` while visible, `setTimeout(next)` otherwise ([Event loop in the page](#event-loop-in-the-page)) |

The host owns time (seconds since start, monotonic). Host operations follow
the existing pattern: `tk_taskcurrent` → `tk_yield` → later `tk_taskresume`
or `tk_taskfail`.

### `tkh_main` (the whole CLI host)

```c
int tkh_main(const tkh_Product *p, int argc, char **argv)
{
    char err[256];
    tkh_Config cfg = {0};
    tkh_App *a;
    double t0 = tkh_now(), next;
    int code;
    cfg.argc = argc;
    cfg.argv = argv;
    cfg.native = 1;
    if ((a = tkh_create(p, &cfg, err, sizeof err)) == NULL) {
        fprintf(stderr, "%s: %s\n", p ? p->name : "tork", err);
        return 1;
    }
    if (tkh_start(a) == 0) {
        while ((next = tkh_step(a, tkh_now() - t0, 0)) != TKH_DONE && next != TKH_IDLE)
            if (next > 0)
                tkh_sleep(next);
    }
    code = tkh_exitcode(a);
    tkh_destroy(a);
    return code;
}
```

`tkh_now`/`tkh_sleep` are the host's only platform calls: `clock_gettime` +
`nanosleep` (POSIX), `QueryPerformanceCounter` + `Sleep` (Windows),
`emscripten_get_now` (web, which never sleeps). They live in
`hosts/src/tkh_posix.c`, `tkh_win32.c` and `tkh_web.c`.

### Finding an appended payload

`tkh_appended(exepath)` reads the executable file (no mapping as code, no
`dlopen`) and finds the payload per format ([Embedding the payload per executable format](#embedding-the-payload-per-executable-format)):
Mach-O: the `LC_NOTE` whose owner is `"tork.payload"`; PE: the `.tork`
section; ELF/other: the trailer at the end of the file. It validates the
`TKAP` header ([Payload format (`TKAP`)](#payload-format-tkap)) and returns a `tkh_Product` whose
pointers refer into one heap copy of the payload.

`tkh_selfpath`: `_NSGetExecutablePath` (macOS), `readlink("/proc/self/exe")`
(Linux/Android), `GetModuleFileNameW` (Windows).

### Size and dependencies

`torkhost` is C99 plus at most one platform file per OS. **Illustrative budget:**
under 1,500 lines and 24 KB of machine code (arm64, `-O2`), not counting
libtork and batteries.

**Tests:**
- a product with two modules, one native and one interpreted, runs and prints;
- a product whose object was built with a different seed still runs (interpreted) and warns in debug;
- `tkh_step` returns `TKH_DONE` after the last task, and a timer's delay before that;
- `print` goes to `output` when set.

---

## Interpreted executables without a linker

`tork build --target <desktop> --kind exe --mode interpreted`
produces a working executable with **no C toolchain**, by appending the
product to the kit's prebuilt runner. This also gives cross-compiling for
free: building `linux-x64` from a Mac needs only that target's runner.

### How it works

```
 kit/bin/tork-runner  (tkh_main(tkh_appended(tkh_selfpath())))
          +
 payload.tkap  (bundle + assets + constants + manifest)
          =
 .build/linux-x64/release/notes/notes
```

The runner is built once per kit. When it starts, it reads its own file,
finds the payload and runs it.

Getting runners for targets this machine cannot compile (for example
`windows-x64` from macOS without a Windows SDK): `tork kit build` needs that
toolchain once. **Illustrative:** Tork releases may also publish signed runners
per target, as an alternative to building them; that is an open decision
([Open decisions](#design-alternatives)).

### Payload format (`TKAP`)

All integers little-endian. Strings are `u32 length` + bytes.

```
payload   := header section{nsections} 
header    := "TKAP" version:u8 flags:u8 reserved:u16
             hash_seed:u64 nsections:u32
             name:string entry:string batteries:u32
section   := kind:u32 offset:u64 size:u64        offset from the payload's first byte
kinds     := 'BNDL' a .tkb bundle (unchanged format, build.md)
             'ASTS' an assets archive (TKAS, Application manifest, build constants and assets)
             'CNST' build constants (Application manifest, build constants and assets)
             'MNFS' the application manifest as JSON (Application manifest, build constants and assets)
trailer   := payload_offset:u64 payload_size:u64 "TKAPEND\0"   (24 bytes, ELF/raw only)
```

`flags` bit 0: debug payload (the dev channel is allowed, Development loop: run on device, hot restart, hot reload). The
reader rejects an unknown version, overlapping or out-of-range sections, and
a bundle whose chunks carry another bytecode version (`tk_load` checks that
too).

### Embedding the payload per executable format

| Format | Where the payload goes | Signing |
|---|---|---|
| ELF (Linux) | appended after the file, page-aligned (64 KB, the largest page size), followed by the 24-byte trailer | none needed |
| Mach-O (macOS) | inside the file, before `__LINKEDIT`, described by a new `LC_NOTE` load command (`data_owner = "tork.payload"`); `__LINKEDIT`'s file offset and the symbol-table offsets are shifted by the inserted size, rounded to 16 KB | arm64 macOS refuses unsigned code: re-sign ad hoc (`codesign -f -s - out`) on macOS, or with a Developer ID (`--sign "Developer ID Application: …"`). Cross-building a macOS exe on another OS produces an unsigned file and a warning |
| PE (Windows) | a new section `.tork` (read-only data) appended to the section table; `SizeOfImage` and the checksum updated | Authenticode signing afterwards (`signtool`), optional |

The Mach-O editor (`toolchain/target/macho_edit.c`) does exactly one
operation: insert one `LC_NOTE` and its data, adjusting `__LINKEDIT` and the
`LC_SYMTAB`, `LC_DYSYMTAB`, `LC_DYLD_INFO*`, `LC_FUNCTION_STARTS`,
`LC_DATA_IN_CODE`, `LC_DYLD_EXPORTS_TRIE`, `LC_DYLD_CHAINED_FIXUPS` and
`LC_CODE_SIGNATURE` offsets. It refuses anything it does not recognize. The
runner leaves room for the extra command: it is linked with
`-Wl,-headerpad,0x1000`.

Universal macOS binaries (`--target macos`): each architecture's runner gets
the payload, then `lipo -create`; or a single payload in both slices.

### Commands

```
$ tork build notes --target linux-x64 --kind exe --mode interpreted
built .build/linux-x64/release/notes/notes (interpreted, 14 modules, 731 KB)

$ tork build notes --target macos --kind exe --mode interpreted --sign "Developer ID Application: Me (TEAMID)"
built .build/macos/release/notes/notes (universal, interpreted, signed)

$ tork build notes --target windows-x64 --kind exe --mode interpreted
built .build/windows-x64/release/notes/notes.exe (interpreted, unsigned)
```

### Tests and gates

- Round trip: payload write → `tkh_appended` read, for ELF, Mach-O and PE runners.
- The Mach-O result passes `codesign --verify --strict` after ad hoc signing
  and runs on arm64 macOS.
- Corrupted payloads (bad offsets, truncated trailer) are refused with a
  message, never read out of bounds. This is a fuzz target in `tests/fuzz/`.
- **Gate:** start-up of the packaged executable to its first `print` is no
  slower than `tork run --bytecode` on the same bundle, which reads a file
  and loads a bundle too. Measured over 15 runs with the existing noise rules.
- **Gate:** the runner's size (no compiler) is reported per target; the
  libtork part stays within the existing budget (300 KB machine code).

---

## Ahead-of-time compilation of a whole product

`--mode native` compiles **every module of a product** to native
objects and links them with the kit into an executable, library or
framework. The packaging model is comparable to Dart's `compile exe`.

### Per-module objects

The unimplemented native design assumes an object-writer interface such as
`tk_codegen_writeobject(L, chunk, size, symbol, opt, write, ud)`. A product
build would call it once per module of the bundle:

```
for each file record 'f' in the product's bundle (dependency order):
    symbol = "tork_native_" + mangle(module path)       e.g. tork_native_Sources_notes_view
    objects/<n>.o = tk_codegen_writeobject(L, chunk, size, symbol, &opt, write, ud)
```

Library targets that merge several files keep one object per file. The
bundle's `'l'` (library) and `'a'` (alias) records still go into the small
residual bundle, so `tkL_loadbundle` keeps resolving library names and
aliases exactly as it does now.

### The generated product file

```c
/* generated by tork build: .build/<target>/<config>/<product>/product.c */
#include "tork_host.h"

extern const tk_CodegenObject tork_native_Sources_notes_main;
extern const tk_CodegenObject tork_native_Sources_notes_view;
extern const tk_CodegenObject tork_native_Sources_NotesCore_store;

static const tk_CodegenObject *const v0[] = { &tork_native_Sources_notes_main };
static const tk_CodegenObject *const v1[] = { &tork_native_Sources_notes_view };
static const tk_CodegenObject *const v2[] = { &tork_native_Sources_NotesCore_store };

static const tkh_Module modules[] = {
    { "Sources/notes/main", v0, 1 },
    { "Sources/notes/view", v1, 1 },
    { "Sources/NotesCore/store", v2, 1 },
};

static const unsigned char bundle[] = { 0x54, 0x4b, 0x42, 0x4e, /* … library and alias records only … */ };
static const unsigned char assets[] = { /* … TKAS … */ };
static const unsigned char constants[] = { /* … Application manifest, build constants and assets … */ };

static const tkh_Product product = {
    TKH_PRODUCT_VERSION, "notes", "Sources/notes/main", 0x9f3c0a5e11d2b744ull,
    bundle, sizeof bundle, modules, 3,
    assets, sizeof assets, constants, sizeof constants,
    TKH_BATTERY_FOUNDATION | TKH_BATTERY_SYSTEM
};

const tkh_Product *notes_product(void) { return &product; }

#ifdef TKH_PRODUCT_MAIN
int main(int argc, char **argv) { return tkh_main(&product, argc, argv); }
#endif
```

In this design, each object contains a copy of its chunk, so a module with an
object is **not** repeated in the bundle. This keeps native products from
doubling in size.

### Link step per kind

```
# exe (macOS example)
cc -DTKH_PRODUCT_MAIN -I$KIT/include -c product.c -o product.o
cc -o notes product.o objects/*.o \
   $KIT/lib/libtorkhost.a $KIT/lib/libtork_foundation.a $KIT/lib/libtork_system.a \
   $KIT/lib/libtork_codegen.a $KIT/lib/libtork.a -lm
codesign -f -s - notes                    # ad hoc; or --sign identity

# lib: one static archive containing everything, plus a header
libtool -static -o libnotes.a product.o objects/*.o $KIT/lib/*.a     (Apple)
ar rcs libnotes.a product.o objects/*.o + extracted kit objects      (others; see E5)

# shared
cc -shared -o libnotes.so product.o objects/*.o -Wl,--whole-archive $KIT/lib/*.a -Wl,--no-whole-archive -lm
```

Generated header `notes.h`:

```c
#include "tork_host.h"
const tkh_Product *notes_product(void);
```

### Hash seed

Objects bind only to a state with the seed they were built with. A product
build picks **one random seed per build** (`--seed hex` to reproduce),
writes it into every object and into `tkh_Product.hash_seed`. Consequence:
every running copy of that build uses the same string-hash seed, and the
seed can be read from the binary. Programs that hash attacker-chosen keys
should know this. **Illustrative:** document it in `docs/embedding/sandbox.md`,
and let `--mode interpreted` keep a random seed per run (the runner passes a
fresh seed when the product has no objects).

### CPU variants

The native fingerprint would include optional CPU features, such as FEAT_JSCVT on arm64,
and code may use them. For distribution:

| `--cpu` | Meaning |
|---|---|
| `baseline` (default for every non-`host` target) | no optional features (the code generator's `a64_nf` target on arm64; SSE4.1 baseline on x64) |
| `native` | the build machine's features; only valid when target = host |
| `baseline,jscvt` | two variants per module; the host binds the first that matches ([What `tkh_create` does, in order](#what-tkh_create-does-in-order) step 5) |

Example: iPhones before the A12 chip lack FEAT_JSCVT. An object built with it
would not bind on them (`TK_CODEGEN_MISMATCH`) and the module would silently
run interpreted. `baseline` avoids that.

### Commands

```
$ tork build notes --target host --mode native
built .build/macos-arm64/release/notes/notes (native: 14/14 modules, 1.9 MB)

$ tork build notes --target macos --kind lib --mode native
built .build/macos/release/notes/libnotes.a + notes.h

$ tork build notes --target linux-x64 --mode native      # needs Object formats and cross-compiling native code (ELF) and a linux toolchain
```

### Tests and gates

- Every conformance-suite file built as a one-module native product prints
  the same output as `tork run` (functional parity).
- A product with a module that fails to compile natively (a limit overflow)
  still links and runs that module interpreted, with a distinct result code
  reporting the fallback.
- **Gate:** native product execution time on the benchmark workloads is equal
  to `tork run --native` (same code). No slower within noise.
- **Gate:** product size = sum of objects + kit; no duplicate chunks
  (checked by counting chunk bytes in the output).

---

## Object formats and cross-compiling native code

write objects for targets other than the build machine: iOS
device and simulator (Mach-O with other platform tags), Linux and Android
(ELF), and Windows (COFF, with [Windows](#windows)).

### Target descriptor

A native backend would need an explicit object-target descriptor passed
from the build tool, including ISA, object format, platform version and
optional CPU features. A host-target descriptor could supply defaults:

```c
/* libtork/src/codegen (internal) */
typedef struct tkn_ObjTarget {
    const tkn_Target *isa;   /* illustrative arm64 or x64 backend variants */
    int format;              /* TKN_MACHO, TKN_ELF, TKN_COFF */
    int machoplatform;       /* LC_BUILD_VERSION platform: 1 macOS, 2 iOS, 7 iOS simulator */
    uint32_t minos;          /* e.g. 0x000F0000 for 15.0 */
    int jscvt;               /* optional feature on for this object */
} tkn_ObjTarget;
```

The public API gains one function in `tork_codegen.h` (codegen is the
optional library, not the runtime):

```c
typedef struct tk_CodegenTarget {
    const char *isa;        /* "a64", "a64_nf", "x64" */
    const char *format;     /* "macho", "elf", "coff" */
    const char *platform;   /* "macos", "ios", "iossim", "linux", "android", "windows" */
    const char *minos;      /* "15.0", or NULL for the format's default */
} tk_CodegenTarget;

/* tk_codegen_writeobject for an explicit target. Refuses (TK_CODEGEN_MISMATCH)
   when the target's code generator is not this build's or the layouts differ. */
TORK_API int tk_codegen_writeobjectfor(tk_State *L, const tk_CodegenTarget *t, const char *chunk,
                                       size_t size, const char *symbol, const tk_CodegenOptions *opt,
                                       int (*write)(void *, const void *, size_t), void *ud);
```

The generic writer could default to the host target; an explicit-target
writer would permit cross-compilation and non-host assembly listings. None
of these native interfaces or listing flags is implemented.

### ELF

`tkn_object.c` gains an ELF64 relocatable writer next to the Mach-O one:

| Item | Content |
|---|---|
| Header | `ET_REL`, `EM_AARCH64` or `EM_X86_64`, ELFCLASS64, little-endian |
| Sections | `.text` (code, `SHF_ALLOC|SHF_EXECINSTR`), `.eh_frame` (`SHF_ALLOC`), `.data.rel.ro` (the module head and records), `.rela.eh_frame`, `.rela.data.rel.ro`, `.symtab`, `.strtab`, `.shstrtab`, `.note.GNU-stack` (non-executable stack) |
| Symbols | one global `STT_OBJECT` symbol (the module head), section symbols |
| Relocations | pointers in the head/records: `R_AARCH64_ABS64` / `R_X86_64_64`; `.eh_frame` pc-relative fields: `R_AARCH64_PREL32` / `R_X86_64_PC32` |

The DWARF call-frame information is the same the Mach-O writer emits.

### Mach-O for iOS

A Mach-O writer would emit `LC_BUILD_VERSION` from the descriptor
using `platform`/`minos`: macOS (1), iOS (2), iOS simulator
(7). The code is the same arm64 code. **Apple and Android both reserve `x18`**:
verify the arm64 allocator never uses it, and add a test that scans the
emitted code for `x18`.

### Linking checks per target

| Target | Check |
|---|---|
| `ios-arm64` | `xcrun -sdk iphoneos clang -arch arm64` links a test executable with an object; `vtool -show` reports platform IOS |
| `iossim-arm64` | the simulator runs it (`xcrun simctl spawn booted …`) |
| `linux-x64` | runs natively on Linux CI or under a container |
| `linux-arm64`, `android-arm64` | runs on an arm64 Linux machine, or under `qemu-aarch64` (**Illustrative** for CI) |

### Tests and gates

- **Gate (identity):** for the host target, `tk_codegen_writeobjectfor(host)`
  output equals `tk_codegen_writeobject` output byte for byte.
- ELF objects link with `ld.lld` and GNU `ld`. The conformance suite runs as
  native products on `linux-x64` and `linux-arm64`.
- `readelf -wf` / `llvm-dwarfdump --eh-frame` parse the call-frame
  information, and a C++ exception or `backtrace()` walks through native frames.

---

## Windows

Windows in two steps. First interpreted, which needs no
code-generator work, then native.

### Interpreted Windows first

- Build libtork, batteries and `torkhost` with MSVC (`cl /std:c11`) or
  `clang-cl`. libtork is portable C99 but has never been built on Windows;
  any non-portable construct found is a **bug fix to report**, not a design
  change. A change to `libtork/src/vm` is outside this design
  under [1.1](#the-runtime-is-not-modified).
- Batteries using POSIX (System's process and file functions) get Windows
  implementations in their own `native/` folders. Until then they are not
  offered on Windows (`tork targets` says which).
- The runner (`tork-runner.exe`) and the `.tork` PE section ([Embedding the payload per executable format](#embedding-the-payload-per-executable-format)).

```
> tork build notes --target windows-x64 --kind exe --mode interpreted
built .build\windows-x64\release\notes\notes.exe (interpreted)
```

### Native code on Windows

This changes code generation for **new targets only**: `win-x64` and
`win-a64` lowerings. Existing targets stay byte-identical.

| Item | Work |
|---|---|
| Calling convention (x64) | arguments in `rcx, rdx, r8, r9`; 32-byte shadow space; callee-saved `rdi, rsi, xmm6–xmm15` in addition to System V's set; the gate saves/restores them |
| Calling convention (arm64) | AAPCS64 as on other OSes; `x18` reserved (TEB) |
| Unwind tables | `.pdata` (`RUNTIME_FUNCTION`) + `.xdata` (`UNWIND_INFO`) for the gate's frame. A native backend using a fixed `rbp` in the gate's frame could share one entry per block |
| COFF writer | `IMAGE_FILE_MACHINE_AMD64`/`ARM64`, `.text`, `.rdata`, `.pdata`, `.xdata`, relocations `IMAGE_REL_AMD64_ADDR64` / `IMAGE_REL_ARM64_ADDR64` |
| In-memory code (dev, `tork run --native` on Windows) | `VirtualAlloc`/`VirtualProtect` and `RtlAddFunctionTable` in the platform file (`tkn_platform.c`) |

**Gates:** the conformance suite passes as native products on `windows-x64`.
Benchmark parity: native vs interpreted speedups on Windows comparable to
Linux x64 (reported; R1 comparisons apply once the benchmark suite runs on
Windows).

---

## Application manifest, build constants and assets

the package manifest describes an app (identity, version,
platforms, permissions, icons, assets, constants) once, for every target.

### The `.application` product

`Package` keeps its arguments ([The manifest](../toolchain/packages.md#the-manifest)).
Products gain one case, whose third argument is a table, because its
settings are many:

```swift
// Package.tork
let package = Package(
    name: "notes",
    products: [
        .application(name: "Notes", targets: ["notes"], settings: [
            identifier: "dev.example.notes",
            version: "1.2.0",
            build: 7,
            displayName: "Notes",
            icon: "Assets/icon.png",
            assets: ["Assets"],
            batteries: ["Foundation", "Networking"],
            permissions: ["network"],
            defines: [BETA: true, API_URL: "https://api.example.dev"],
            platforms: [
                ios: [minimum: "15.0", orientations: ["portrait", "landscape"]],
                android: [minSdk: 26, targetSdk: 35],
                macos: [minimum: "12.0"],
                windows: [:],
                web: [element: "notes-app", title: "Notes"],
            ],
        ]),
        .executable(name: "notes-cli", targets: ["cli"]),
    ],
    dependencies: [],
    targets: [
        .executable(name: "notes", dependencies: ["NotesCore"]),
        .executable(name: "cli", dependencies: ["NotesCore"]),
        .library(name: "NotesCore"),
        .test(name: "NotesCoreTests", dependencies: ["NotesCore"]),
    ]
)
```

Settings, validated by the manifest loader (errors name the manifest and the key):

| Key | Type | Required | Meaning |
|---|---|---|---|
| `identifier` | String | yes | reverse-DNS id (bundle id, application id) |
| `version` | String | yes | `major.minor.patch` |
| `build` | Int | yes | monotonically increasing build number |
| `displayName` | String | no | defaults to the product name |
| `icon` | String | no | a square PNG, ≥ 1024 px; shells generate per-platform sizes |
| `assets` | [String] | no | folders copied into the assets archive |
| `batteries` | [String] | no | batteries opened (default: Foundation, Math, Concurrency, Logging) |
| `permissions` | [String] | no | from a fixed list: `network`, `camera`, `microphone`, `location`, `photos`, `notifications`, `files` (shells map them to Info.plist keys, Android permissions, browser prompts) |
| `defines` | [String: Bool/Number/String] | no | build constants ([Build constants without runtime cost](#build-constants-without-runtime-cost)) |
| `platforms` | [String: [String: Any]] | no | per-platform settings; a platform missing here is not a target of the app |

`.executable` products keep working with `--kind exe/lib/shared` and accept
the same `defines`/`batteries` through the command line.

### Manifest JSON (inside payloads and shells)

`tork build` normalizes the settings to JSON (`MNFS` section, and
`.build/<…>/manifest.json` for shells):

```json
{"name": "Notes", "identifier": "dev.example.notes", "version": "1.2.0", "build": 7,
 "displayName": "Notes", "icon": "Assets/icon.png", "permissions": ["network"],
 "platforms": {"ios": {"minimum": "15.0", "orientations": ["portrait", "landscape"]}, "web": {"element": "notes-app"}}}
```

### Build constants without runtime cost

A **Build** module available to every program:

| Member | Value |
|---|---|
| `Build.target` | `"ios-arm64"`, `"web-wasm32"`, … (`"host"` under `tork run`) |
| `Build.os` | `"macos"`, `"ios"`, `"linux"`, `"android"`, `"windows"`, `"web"` |
| `Build.arch` | `"arm64"`, `"x64"`, `"wasm32"` |
| `Build.debug` | `true` in debug configuration |
| `Build.version`, `Build.build`, `Build.identifier` | from the manifest |
| `Build.<NAME>` | each `-D NAME=value` and each `defines` entry |

Implementation with **no compiler change**:
- At compile time, `tork build` passes `knownlibs = {"Build", NULL}` and a
  `libconstant` callback giving each member's value
  ([tork_compile.h](../../libtork/include/tork_compile.h)). At `-O 2`,
  `if Build.debug { … }` is folded and dead branches disappear, as with any
  known-library constant.
- At run time, the host registers `Build` as a frozen table with the same
  values (from the `CNST` section). Code compiled at `-O 0/1`, or reached
  dynamically, reads the same values.

`CNST` encoding: `count:u32` then entries `name:string tag:u8 value`, with
tag 0 false, 1 true, 2 double (`f64`), 3 string.

```swift
import Build
if Build.debug { print("debug build for \(Build.target)") }
let api = Build.API_URL
```

`-D` on the command line overrides `defines`:
`tork build --target web -D API_URL=https://staging.example.dev`.

### Assets

Files under the manifest's `assets` folders are packed into a **TKAS**
archive:

```
archive := "TKAS" version:u8 reserved:u8[3] count:u32 entry{count} data
entry   := path:string offset:u64 size:u64 flags:u32     sorted by path (bytewise), offset from data
flags   := bit 0: compressed (reserved, not used in the first version)
```

The **Assets** module (implemented in `torkhost`, C):

```swift
import Assets
let logo: Buffer? = Assets.read("Assets/logo.png")   // nil when absent
let text: String? = Assets.text("Assets/strings/en.json")
let names: [String] = Assets.list("Assets/levels/")   // paths with that prefix, sorted
let exists = Assets.exists("Assets/icon.png")
```

Lookups are binary searches over the sorted entries. `read` copies into a
new `buffer`; reading the archive in place is a possible optimization.
Platforms with their own asset systems can still use them through the app
platform (Android `AAssetManager`, web `fetch`). This archive is the
portable default.

### Tests

- A manifest with a missing `identifier`, an unknown permission or an unknown
  platform is rejected, naming the key, with its catalog code
  ([4.3](#new-source-diagnostics-need-catalog-identities)) and the range of
  the offending key.
- At `-O 2`, a `Build.debug` branch is absent from `tork disasm` output.
- `Assets.list` returns paths in byte order.
- An assets folder with 10,000 files packs in under 1 s (reported).

### Checker definitions for the manifest and the new modules

Today `tork check` accepts a `Package.tork` that `tork build` then rejects
(for example an unknown product kind). The manifest is evaluated by the
package loader but not typed by the checker. With this design's many new
settings, errors should appear in the editor while typing.

- **Manifest definitions:** a definitions file in the type-definition
  syntax the checker already reads (as `toolchain/check/types.tork` does for
  the standard library) declares `Package`, the product and target cases
  (`.executable`, `.library`, `.application`, `.test`, `.native`) and the
  settings tables as shapes. `tork check` and the LSP type `Package.tork`
  with it. Validation that types cannot express (allowed permission names,
  platform keys, version formats) runs in the same pass and reports catalog
  codes ([4.3](#new-source-diagnostics-need-catalog-identities)).
- **One source of truth:** the package loader's validation and the checker's
  manifest rules come from one table in `toolchain/target/`, so the build
  and the editor cannot disagree.
- **Module definitions:** every module this design adds ships a
  definitions file next to its implementation, so `tork check`, the LSP,
  `tork doc` and the bindings generator know it:

  | Module | Definitions | Notes |
  |---|---|---|
  | `Build` | generated per check from the manifest's `defines`, the target set and the fixed members | value types from the defines; `Build.os` is a union of the declared platforms' names |
  | `Assets` | `hosts/types/assets.tork` | |
  | `Web` | `hosts/types/web.tork` | target-only: `web-wasm32` ([4.2](#target-aware-checking)) |
  | `Worker` | `hosts/types/worker.tork` | |
  | app platform modules (The app platform (a separate project)) | shipped by the platform project | registered with the checker like batteries |

- **Tests:** a manifest error appears through `tork check --json` with its
  code and range, and the LSP shows the same diagnostic. A use of `Web` outside
  a `Build.os == "web"` guard produces the target-only warning.

---

## iOS

an iOS library any Xcode project can use, and with the app
platform's shell, a complete iOS app from `tork build`.

### Kits

```
xcrun -sdk iphoneos        clang -arch arm64 -mios-version-min=15.0 …            # ios-arm64
xcrun -sdk iphonesimulator clang -target arm64-apple-ios15.0-simulator …          # iossim-arm64
```

`minimum` from `platforms.ios.minimum` (default **Illustrative** 15.0).

### The XCFramework (`--kind xcframework`)

```
$ tork build Notes --target ios
built .build/apple/release/Notes.xcframework (native: 14/14 modules)
```

Steps:
1. For `ios-arm64` and `iossim-arm64`: objects (Ahead-of-time compilation of a whole product with Mach-O platforms
   2 and 7, [Mach-O for iOS](#mach-o-for-ios)), `product.c` without `main`,
   `libtool -static -o libNotes.a` with the kit's archives.
2. `xcodebuild -create-xcframework \
     -library .build/ios-arm64/release/Notes/libNotes.a -headers .build/ios-arm64/release/Notes/include \
     -library .build/iossim-arm64/release/Notes/libNotes.a -headers .build/iossim-arm64/release/Notes/include \
     -output .build/apple/release/Notes.xcframework`

```
Notes.xcframework/
  Info.plist
  ios-arm64/libNotes.a  Headers/{Notes.h, tork.h, tork_host.h, tork_codegen.h, module.modulemap}
  ios-arm64-simulator/libNotes.a  Headers/…
```

`module.modulemap` lets Swift `import Notes`:

```
module Notes { header "Notes.h" export * }
```

Using it from any Swift app, with no app platform:

```swift
import Notes
import QuartzCore

final class TorkRunner {
    private var app: OpaquePointer?
    private var start = CACurrentMediaTime()
    init() {
        var cfg = tkh_Config()
        cfg.native = 1
        var err = [CChar](repeating: 0, count: 256)
        app = tkh_create(notes_product(), &cfg, &err, err.count)
        _ = tkh_start(app)
    }
    func step() -> Double { tkh_step(app, CACurrentMediaTime() - start, 0.004) }
}
```

### Rules that shape iOS output

- **No executable memory:** release uses AOT objects (native mode) or the
  interpreter; nothing is compiled on the device. Native mode needs no
  `allow-jit` entitlement because objects are linked, not mapped.
- **No downloaded code** that changes the app's behavior (App Store
  Review Guideline 2.5.2): release payloads contain everything, and the dev
  channel (Development loop: run on device, hot restart, hot reload) is compiled out of release kits (`TKH_NO_DEV`).
- **Bitcode is gone** (Xcode 14): plain arm64 Mach-O.
- **Privacy manifest:** Apple requires `PrivacyInfo.xcprivacy` for apps
  using certain APIs. The shell template includes one. The `tork` kit
  itself uses none of the "required reason" APIs except possibly file
  timestamps (to verify per battery).

### The app kind and shells

```
$ tork build Notes --target ios --kind app --shell <platform>/shells/ios
created ios/ (from the shell; yours to edit and commit)
built .build/ios/release/Notes.app

$ tork build Notes --target ios --kind app --archive
built .build/ios/release/Notes.xcarchive and .build/ios/release/ipa/Notes.ipa
```

What `tork` does:
1. Builds the XCFramework (I2) and writes `.build/apple/<config>/manifest.json`.
2. If `ios/` is missing, copies the shell, replacing placeholders from the
   manifest (`{{identifier}}`, `{{displayName}}`, `{{version}}`, `{{build}}`,
   `{{minimum}}`, `{{permissions.Info.plist}}`). It never overwrites an existing `ios/`.
3. Always regenerates `ios/Generated/` (icons, `Info.plist` fragments,
   `TorkProduct.xcconfig` pointing at the XCFramework). The rest of `ios/` is the user's.
4. Runs:
   ```
   xcodebuild -project ios/Notes.xcodeproj -scheme Notes -configuration Release \
              -sdk iphoneos -destination 'generic/platform=iOS' build
   # --archive:
   xcodebuild -project ios/Notes.xcodeproj -scheme Notes -configuration Release \
              -destination 'generic/platform=iOS' -archivePath .build/ios/release/Notes.xcarchive archive
   xcodebuild -exportArchive -archivePath .build/ios/release/Notes.xcarchive \
              -exportOptionsPlist ios/ExportOptions.plist -exportPath .build/ios/release/ipa
   ```
Signing stays in Xcode's hands (team, profiles, capabilities): `tork`
passes `DEVELOPMENT_TEAM` only when `--team` is given.

The shell (The app platform (a separate project)) holds the UIKit glue: `main.m`, the app delegate, a
`CADisplayLink`, touch/keyboard forwarding and lifecycle events into
`tkh_*` and platform modules.

### Tests

- The XCFramework links into a minimal Swift test app built by `xcodebuild`
  for the simulator, and the app prints the product's output (CI on macOS).
- `vtool -show` reports IOS / IOSSIMULATOR on the respective slices.

---

## Android

the same as iOS: a native library usable from any Android project,
and an app through the shell.

### Kits and objects

- Compiler: `aarch64-linux-android<api>-clang`, `x86_64-linux-android<api>-clang`
  from the NDK; `api` = `platforms.android.minSdk` (default **Illustrative** 26).
- Objects: ELF ([ELF](#elf)); `x18` reserved (shadow call stack).
- Flags: `-fPIC`, `-Wl,-z,max-page-size=16384` (Android 15 supports 16 KB pages;
  Google Play requires 16 KB-compatible native libraries for new apps).

### Shared library (`--kind shared`)

```
$ tork build Notes --target android
built .build/android/release/jniLibs/arm64-v8a/libnotes.so
built .build/android/release/jniLibs/x86_64/libnotes.so
```

`libnotes.so` = product + objects + kit, linked `-shared` with
`-Wl,-soname,libnotes.so` and exporting only `notes_product` and the `tkh_*`
functions (`-Wl,--version-script`). The JNI functions are in the shell, not in
the library, so the library stays usable from any Java/Kotlin code that
brings its own JNI glue.

### The app kind

```
$ tork build Notes --target android --kind app            # debug/release APK
$ tork build Notes --target android --kind app --bundle   # AAB for Google Play
```

1. Build `jniLibs/` (J2) and `manifest.json`.
2. If `android/` is missing, copy the shell (Gradle project with
   `AndroidManifest.xml`, a `NativeActivity` or `GameActivity`-style
   activity, the JNI glue in C, `build.gradle.kts` reading
   `../.build/android/<config>/jniLibs`). Placeholders as in I4.
3. Regenerate `android/generated/` (icons in mipmap densities, permissions,
   `versionCode`/`versionName`).
4. Run `./gradlew -p android assembleRelease` (or `bundleRelease`).

Signing uses Gradle's `signingConfigs` (the user's keystore), never `tork`.

### Tests

- An `android-x64` emulator runs the product's output test through
  `adb shell` (CI with an emulator, **Illustrative** optional).
- `llvm-readelf -l libnotes.so` shows 16 KB-aligned segments.

---

## The web: one file in any page

`tork build --target web` writes one JavaScript file. Adding it to
any HTML page with a `<script>` tag and an element runs the app. It works
from `file://`, from any static host, with no server configuration.

### What the page author writes

```html
<!doctype html>
<script src="notes.js"></script>
<notes-app style="width: 800px; height: 600px"></notes-app>
```

That is all. Several `<notes-app>` elements run several independent
instances.

### Output

```
$ tork build Notes --target web
built .build/web/release/notes.js (single file: runtime 412 KB + app 38 KB, gzip 171 KB)

$ tork build Notes --target web --split
built .build/web/release/notes.js, notes.wasm, notes.tkap

$ tork build Notes --target web --html
built .build/web/release/notes.js and index.html
```

(Sizes are illustrative; the real numbers are gates, [Tests and gates](#tests-and-gates).)

### Why a classic script with everything embedded

| Constraint | Consequence |
|---|---|
| Browsers refuse `fetch()` of local files on `file://` pages | the wasm runtime and the payload are embedded in the JS (base64), so nothing is fetched |
| ES module scripts (`type="module"`) are blocked on `file://` (cross-origin) | `notes.js` is a **classic** script that defines everything inside an IIFE |
| `WebAssembly.instantiateStreaming` requires the server to send `application/wasm` | single-file mode instantiates from bytes; `--split` mode uses streaming when hosted |
| Threads need `SharedArrayBuffer`, which needs COOP/COEP headers a page author may not control | the runtime is single-threaded, which matches the `task` model |
| Strict CSP pages forbid compiling WebAssembly without `'wasm-unsafe-eval'` | documented: such pages must allow `'wasm-unsafe-eval'` |

### The web runtime (kit)

The web kit builds one **generic** runtime per Tork version and battery set,
so building a web app needs **no C toolchain** unless the package has native
extensions (Native extensions):

```
emcc -std=c99 -O3 -DTORK_NO_COMPILER -fwasm-exceptions \
     -sSUPPORT_LONGJMP=wasm -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=16MB \
     -sSTANDALONE_WASM=0 -sENVIRONMENT=web -sFILESYSTEM=0 \
     -sEXPORTED_FUNCTIONS=_malloc,_free,_tkh_web_create,_tkh_web_start,_tkh_web_step,_tkh_web_call,_tkh_web_destroy \
     -sMODULARIZE=1 -sEXPORT_NAME=TorkRuntime \
     <libtork amalgamation> <batteries> hosts/src/tkh_*.c hosts/src/tkh_web.c \
     -o $KIT/wasm/tork-runtime.js
```

**Illustrative** alternative to measure: `wasi-sdk` with a hand-written minimal
import shim (no Emscripten JS). It could be smaller, at the cost of writing
the libc imports. This is an open decision.

The page-side JavaScript (`loader.js`, written from scratch, R4) is a
template the build fills in:

```js
(function () {
  "use strict";
  var WASM = "AGFzbQEAAAAB…";            /* base64 runtime, or null with --split */
  var PAYLOAD = "VEtBUAEA…";             /* base64 TKAP payload */
  var ELEMENT = "notes-app";
  var runtime = null;                    /* one compiled module per page */

  function bytes(b64) {
    var s = atob(b64), a = new Uint8Array(s.length);
    for (var i = 0; i < s.length; i++) a[i] = s.charCodeAt(i);
    return a;
  }
  function loadRuntime() {
    if (!runtime) runtime = TorkRuntimeFactory({ wasmBinary: bytes(WASM) });   /* Promise */
    return runtime;
  }
  /* … TorkRuntimeFactory (generated glue) … */

  class TorkApp extends HTMLElement {
    connectedCallback() { /* K5 */ }
    disconnectedCallback() { /* destroy the state */ }
    call(name) { /* K7: returns a Promise */ }
  }
  if (!customElements.get(ELEMENT)) customElements.define(ELEMENT, TorkApp);
})();
```

### The element's life

```
connectedCallback
  ├─ attachShadow({mode: "open"}); style ":host{display:block;contain:content}"
  │    and a <canvas> filling the host (the app platform draws into it; plain
  │    programs never touch it)
  ├─ await loadRuntime()
  ├─ copy the payload into wasm memory (_malloc)
  ├─ id = _tkh_web_create(ptr, size, heapLimit)     → tkh_create (heap limit from attribute memory="64MB")
  ├─ _tkh_web_start(id)                              → tkh_start
  └─ schedule(step)                                  (K6)
disconnectedCallback
  └─ stop scheduling; _tkh_web_destroy(id)
attributeChangedCallback (observed: "paused")
  └─ pause/resume scheduling
```

The custom element name comes from `platforms.web.element`. HTML requires a
hyphen in custom element names; the default is `tork-<product>` (lowercased),
and a name without a hyphen is rejected at build time.

### Event loop in the page

```js
function schedule(app) {
  var start = performance.now();
  function turn() {
    if (app.stopped) return;
    var next = mod._tkh_web_step(app.id, (performance.now() - start) / 1000, 0.008);  /* 8 ms budget */
    if (next === -2) return;                 /* TKH_DONE */
    if (next === -1) { app.idle = true; return; }   /* TKH_IDLE: woken by an event or JS call */
    if (next === 0) app.wantsFrame ? requestAnimationFrame(turn) : setTimeout(turn, 0);
    else setTimeout(turn, next * 1000);
  }
  app.wake = function () { if (app.idle) { app.idle = false; turn(); } };
  turn();
}
```

- The 8 ms budget keeps the page responsive; a long synchronous loop in Tork
  code still blocks it, as any JavaScript would.
- Hidden pages (`document.visibilitychange`) stop `requestAnimationFrame`
  turns; timers continue as the browser allows.
- Infinite loops: the element can stop a runaway instance with
  `tk_requestinterrupt` from a watchdog timer (`maxRunMs` attribute,
  **Illustrative** default 0 = off). This works because the interrupt flag is
  checked at back-edges ([sandbox.md](../embedding/sandbox.md)).

### JavaScript interoperability

**Page → Tork.** Tork exports functions through the **Web** module, and the
element calls them:

```swift
import Web
Web.export("addNote") { (title: String) -> Int in
    store.add(title)
    return store.count
}
Web.emit("ready", [count: store.count])
```

```js
const el = document.querySelector("notes-app");
el.addEventListener("ready", e => console.log(e.detail.count));
const count = await el.call("addNote", "Buy milk");
```

**Tork → page.** JavaScript values arrive as opaque handles (userdata) with
methods. Awaiting a promise suspends the current task (the existing
`tk_taskcurrent`/`tk_yield`/`tk_taskresume` pattern), so Tork code reads
straight through:

```swift
import Web
let response = await Web.global.get("fetch").call("https://api.example.dev/notes").await()
let json = await response.call("json").await()
print(json.get("total"))
```

Value conversion (copying, both ways):

| Tork | JavaScript |
|---|---|
| `nil` | `null` (and `undefined` → `nil`) |
| `Bool`, `Double`, `String` | `boolean`, `number`, `string` |
| array (dense, from 1) | `Array` (from 0) |
| map with string keys | plain object |
| `buffer` | `Uint8Array` (copied) |
| JS handle userdata | the original JS value |
| a Tork function passed to JS | a JS function that queues a task calling it; returns a Promise |
| any other JS value | a handle |

Handles live in a per-instance JS table; a finalizer on the userdata frees
the slot, so JS objects are collectable once Tork drops them.

The `Web` module exists only on `web-wasm32`. `Build.os == "web"` guards
portable code.

### Output and errors

- `print` → `console.log("[notes-app]", …)` and a `print` event on the element.
- Uncaught errors → `console.error` and an `error` event with `detail.message`
  and `detail.traceback`.

### Split mode and deferred parts

`--split` writes `notes.js` (loader, no embedded bytes), `notes.wasm` and
`notes.tkap`, located relative to `document.currentScript.src`:

```js
var base = new URL(".", document.currentScript.src);
WebAssembly.instantiateStreaming(fetch(new URL("notes.wasm", base)), imports);
```

Optional interface: `--defer Module` puts that module's chunks in
`notes.Module.tkb`, fetched on first `require` by a loader that calls the
unchanged `tkL_loadbundle` on the fetched bytes. This is the equivalent of
Dart's deferred loading units, and needs no runtime change.

### Tests and gates

- A headless browser test (Chrome via the DevTools protocol, driven by a
  Python script in `tests/web/`) opens a page from `file://`, waits for the
  `ready` event, checks `print` output and `el.call` results, and runs two
  instances on one page.
- **Gate:** interpreter speed in the web runtime equals the Playground
  build with the same compiler flags (same `tk_*` code, measured with the
  existing benchmark workloads run in the headless browser, 15 runs).
- **Gate:** sizes reported per build: runtime wasm, gzip of the single file.
  **Illustrative budget:** runtime without compiler ≤ 450 KB wasm, ≤ 180 KB gzip.
  The compiler adds code size; compare identical compiler configurations.
- **Gate:** instance start (connected → first `print`) ≤ 50 ms on the
  reference machine for the hello product (measured against this design budget).

---

## Development loop: run on device, hot restart, hot reload

edit, save, and see the change on a phone, a browser or a desktop
window in under a second, without restarting when possible. Release builds
contain none of it.

### Commands

```
$ tork devices
iPhone 16 (simulator)        iossim-arm64   booted   A1B2C3D4-…
Pixel 8                      android-arm64  usb      38211FDH2005XY
emulator-5554                android-x64    emulator
Chrome                       web-wasm32     browser
macOS (this Mac)             macos-arm64    host

$ tork run Notes --target ios --device "iPhone 16" --hot
building debug (interpreted) … installed, launched, connected
watching Sources/ Assets/   r: reload  R: restart  q: quit
Sources/notes/view.tork changed → reloaded 2 modules in 84 ms
```

### Launching per target

| Target | Install / launch |
|---|---|
| desktop | spawn the runner with `TORK_DEV=127.0.0.1:<port>` |
| iOS simulator | `xcrun simctl install booted <app>`; `xcrun simctl launch --console booted <id>` with `SIMCTL_CHILD_TORK_DEV` |
| iOS device | `xcrun devicectl device install app --device <id> <app>`; `xcrun devicectl device process launch …`; the device connects back over the USB network interface (dev port given in the payload) |
| Android | `adb install -r`; `adb reverse tcp:<port> tcp:<port>`; `adb shell am start -n <id>/.TorkActivity --es TORK_DEV 127.0.0.1:<port>` |
| web | `tork serve` (below) opens the default browser on `http://127.0.0.1:<port>/` |

### The dev host

The debug kit's `torkhost` is built with `TKH_DEV`. It adds the dev
channel. It does **not** include the compiler: the `tork` command compiles
and sends bytecode, so the device never parses source and release/debug
hosts share one runtime.

The channel is a TCP connection (WebSocket for web) carrying JSON lines,
each one object with exactly `type` and `data`:

| Direction | `type` | `data` |
|---|---|---|
| host → tork | `hello` | `{"product","target","bytecode","objabi","pid"}` |
| host → tork | `output` | `{"stream":"out"|"err","text"}` |
| host → tork | `error` | `{"message","traceback"}` |
| tork → host | `reload` | `{"id", "modules":[{"name","chunk":"<base64>"}], "entry":false}` |
| host → tork | `reload.result` | `{"id","replaced":["…"],"ms":12}`, or `{"id","error":{"reason":"rejected","message":"…"}}` (result or `error`, never both, [4.1](#shared-conventions)) |
| tork → host | `restart` | `{"payload":"<base64 TKAP>"}` |
| tork → host | `asset` | `{"path","bytes":"<base64>"}` (updates the in-memory assets archive) |

Malformed lines close the connection; the host keeps running. Release kits
compile the channel out (`TKH_NO_DEV`), and the payload's debug flag
([Payload format (`TKAP`)](#payload-format-tkap)) must also be set, so a release payload can
never open a channel.

### What `tork run --hot` does on save

1. File watcher (FSEvents on macOS, inotify on Linux,
   `ReadDirectoryChangesW` on Windows; polling as a fallback).
2. Recompile the changed files (`-O 0`, `debuginfo 2`). A compile error is
   printed and nothing is sent.
   In parallel, the changed files are checked through one retained checker
   session (`tork check --stdio`, kept for the whole `tork run --hot`), not a
   process per save. Checker findings are printed but do not block the
   reload: the type checker is optional and its annotations are erased, so a
   type error never changes what runs. A checker operation error
   (`analysis-budget`, `cancelled`, `checker-failure`) is reported once and
   never blocks the reload. **Illustrative** option `--hot-strict`: also refuse a
   reload while the changed files have checker errors.
3. Compute the affected modules: the changed modules plus every module that
   imports them, transitively, in dependency order.
4. If the entry module changed, or a change is not reloadable (L6), send
   `restart`. Otherwise send `reload`.

### Hot reload semantics

Implemented in the dev host with the **public C API only**. The semantics
follow Dart's documented model (late-bound methods, immutable functions,
retained state, atomic accept/reject), adapted to Tork's modules and type
tables:

1. **Atomic load.** Every chunk is `tk_load`ed first. Any failure rejects
   the whole reload; the program continues unchanged and `reload.result`
   says why.
2. **Safe point.** The reload runs between two `tkh_step` calls, so no Tork
   frame is on the main stack. Suspended tasks keep their frames.
3. **Run the new module chunks**, in dependency order, each producing a new
   module table `M′`.
4. **Retain module state by name.** Module-level variables are upvalues of
   the module's functions; with `debuginfo 2` they have names. For each
   upvalue name of the new module's functions that the old module also had,
   copy the old value into the new cell (`tk_getupvalue` on an old function,
   `tk_setupvalue` on a new one). New closures share their cells, so one copy
   per name suffices.
5. **Patch the old module table in place** so every importer sees the new
   code: `tk_setreadonly(M, 0)`; for each key of `M′`, functions and type
   tables replace the old value, and other values are kept when the old
   table had them (retained state); keys missing from `M′` are removed;
   `tk_setreadonly(M, 1)`.
6. **Patch types in place** so existing instances get new methods. For a
   class `T` (old type table) and `T′` (new), copy every method, static
   function and metamethod field of `T′` into `T` with `tk_rawset`, and
   remove method fields `T′` no longer has. Instances keep `T` as their
   metatable, so the next method call finds the new function: method lookup
   goes through the type table on each call. The type's own metatable
   `__call` (the constructor) is replaced with `T′`'s, and new instances are
   built with `T` as the metatable, because the constructor receives the type
   table as its first argument.
7. **Notify.** If the entry module exports `onReload`, it is called (the app
   platform uses this to redraw).

What happens to code that already captured something (the same answers as Dart):

| Situation | After reload |
|---|---|
| a method call on an existing instance | new method |
| a call through the module table (`View.render()`) | new function |
| a closure created before the reload | **old** code and its old cells, until it is dropped |
| a suspended task inside an old function | finishes the old function |
| a module-level `var` | keeps its value |
| a new stored property in a class | existing instances have it as `nil` until set; new instances get the default |

### Changes that force a restart

- The entry module changed (its top-level code is the program).
- A type changed kind (class ↔ enum), or a class's parent changed.
- A module's public name changed from a function/type to another kind of value.
- A native extension changed (Native extensions).

On restart the dev host destroys the state and creates a new one from the
received payload. This is fast because nothing is compiled on the device.

### `tork serve` for the web

```
$ tork serve Notes --hot
serving http://127.0.0.1:7341/  (index.html, notes.js; reload over /tork-dev)
```

It serves the generated debug files and a WebSocket endpoint at
`/tork-dev`. The debug loader connects back to it. Without `--hot` it is a
plain static server for checking `--split` builds.

### Remote debugging

The existing `tork debug --dap` runs the program inside the `tork` process.
On devices, a **debug agent** in the dev host serves breakpoints, stepping,
stacks, locals and evaluation with the existing debug API, and `tork`
bridges DAP to it over the dev channel. This is **required** with the dev
loop, not deferred. It is specified in [Debugging everywhere: apps, libraries, Xcode and release crashes](#debugging-everywhere-apps-libraries-xcode-and-release-crashes),
together with library attach, tests on devices, LLDB integration and release
symbolication.

### Tests and gates

- Reload: a class method change is visible on an existing instance; a
  module `var` keeps its value; a syntax error is rejected and the program
  keeps running; a closure keeps its old behavior.
- Restart on an entry change.
- **Gate:** save → `reload.result` ≤ 300 ms for a 20-module product on the
  reference machine with the simulator (measured against this design budget).
- **Gate:** release kits contain no dev-channel symbols (checked with
  `nm`), and their `libtorkhost.a` equals a build without `TKH_DEV`.

---

## Native extensions

packages can include C code (bindings to platform or third-party
libraries) that builds for every target, without build scripts.

### Declaring a native target

```swift
targets: [
    .native(name: "Sqlite", settings: [
        sources: ["sqlite3.c", "binding.c"],      // in Native/Sqlite/
        include: ["include"],
        defines: ["SQLITE_OMIT_LOAD_EXTENSION": "1", "SQLITE_THREADSAFE": "0"],
        cflags: ["-O2"],
        platforms: ["macos", "linux", "windows", "ios", "android", "web"],
        frameworks: [ios: ["Security"]],           // Apple frameworks to link
        libraries: [android: ["log"], linux: ["m"]],
    ]),
    .library(name: "Store", dependencies: ["Sqlite"]),
]
```

Folder: `Native/<name>/`. The extension's entry point is fixed:

```c
#include "tork.h"
#include "tork_lib.h"

/* Registers the module "Sqlite"; called by the host before the entry runs. */
int tork_open_Sqlite(tk_State *L)
{
    static const tkL_Reg fns[] = {
        { "open", sqlite_open },
        { "exec", sqlite_exec },
        { NULL, NULL }
    };
    tkL_register(L, "Sqlite", fns);
    return 0;
}
```

### Building

- For each target in the build, compile the sources with the target's
  toolchain and the kit's headers. Native targets are added to `product.c`'s
  open list and linked statically. iOS requires static linking, and static
  is simpler everywhere.
- Web: compiled with `emcc` and linked into a **per-app** runtime wasm
  instead of the generic one ([The web runtime (kit)](#the-web-runtime-kit)). This is the
  only case where building for the web needs a C toolchain.
- `tork run` on the host: builds the extension as a shared library under
  `.build/host/native/` and loads it into the `tork` process with
  `dlopen`/`LoadLibrary`, then calls `tork_open_<name>`. Only the tool does
  this; packaged products never load code dynamically.
- A target listed nowhere in `platforms` makes `import Sqlite` fail at
  build time for that target, naming the manifest (a catalog error at the
  `import`, [4.3](#new-source-diagnostics-need-catalog-identities)).

### Safety

The manifest stays data: no code runs at build time except the C compiler
on declared sources. Native code is trusted like any C linked into the app.

### Tests

- An extension with one function builds and runs on the host, on
  `iossim-arm64` and on `web-wasm32` (headless browser).
- Changing a C source forces a restart in the dev loop (L6).

---

## The app platform (a separate project)

what turns a product into a real app (windows, input, drawing,
lifecycle, permissions, platform services) lives in its **own project**. It
depends on Tork (kits, `torkhost`, the manifest), never the other way round,
and it is independent of the game engine.

### Layers

```
┌──────────────────────────────── app (Tork) ────────────────────────────────┐
│  import App, Window, Input, Storage, Net, …                                 │
├──────────────────────────── platform modules (C) ──────────────────────────┤
│  tkp_app.c  tkp_window.c  tkp_input.c  tkp_storage.c … (one per module)     │
├──────────────────────────── platform layer (C) ────────────────────────────┤
│  tkp_platform.h: one interface, one backend per OS:                         │
│  apple/ (UIKit, AppKit)  android/ (NDK, JNI)  web/ (DOM via the web host)   │
│  windows/ (Win32)  linux/ (Wayland/X11)                                     │
├──────────────────────────────── torkhost ──────────────────────────────────┤
│  tkh_create / tkh_step / opened callback  (The standard host library)                          │
└────────────────────────────────── libtork ─────────────────────────────────┘
```

### The platform interface (C)

```c
/* tkp_platform.h (app platform project) */
typedef enum tkp_EventKind {
    TKP_START, TKP_SUSPEND, TKP_RESUME, TKP_STOP, TKP_LOW_MEMORY,
    TKP_RESIZE, TKP_FRAME,
    TKP_POINTER_DOWN, TKP_POINTER_MOVE, TKP_POINTER_UP, TKP_POINTER_CANCEL, TKP_SCROLL,
    TKP_KEY_DOWN, TKP_KEY_UP, TKP_TEXT,
    TKP_OPEN_URL, TKP_FOCUS, TKP_BLUR
} tkp_EventKind;

typedef struct tkp_Event {
    tkp_EventKind kind;
    double time;                       /* seconds, the host's clock */
    union {
        struct { float width, height, scale; } resize;
        struct { int id; float x, y, pressure; int button; } pointer;
        struct { float dx, dy; } scroll;
        struct { int key; int modifiers; int repeat; } key;
        struct { const char *utf8; } text;
        struct { const char *url; } url;
    } u;
} tkp_Event;

typedef struct tkp_Platform {
    const char *name;                                    /* "ios", "web", … */
    void (*request_frame)(void *self);                   /* the next TKP_FRAME */
    void (*set_title)(void *self, const char *title);
    int  (*clipboard_get)(void *self, char **utf8);      /* malloc'd */
    void (*clipboard_set)(void *self, const char *utf8);
    const char *(*path)(void *self, int which);          /* documents, caches, temp */
    void (*open_url)(void *self, const char *url);
    int  (*permission)(void *self, const char *name, void (*done)(void *ud, int granted), void *ud);
    void *surface;                                       /* native window/view/canvas for graphics */
    void *self;
} tkp_Platform;

/* Called by each shell: forwards one event into the app (queues it for the
   App module and wakes the event loop). */
void tkp_dispatch(tkh_App *app, const tkp_Event *e);
```

Each shell creates the `tkp_Platform` for its OS, passes `opened` in
`tkh_Config` to register the platform modules, forwards events with
`tkp_dispatch`, and drives `tkh_step` as in [The event loop contract](#the-event-loop-contract).

### Illustrative Tork modules

```swift
import App
import Input

App.run(
    onStart: { print("started on \(Build.os)") },
    onFrame: { (dt: Double) in scene.update(dt) },
    onEvent: { (e: App.Event) in
        switch e {
        case .suspend: store.save()
        case .pointerDown(let p): scene.tap(p.x, p.y)
        default: break
        }
    },
)
```

Events reach Tork code as values in a queue drained during `tkh_step`.
Callbacks never run inside the platform's own callback, so the Tork stack is
always empty when the OS calls in.

### Shells

| Shell | Contents |
|---|---|
| `shells/ios` | Xcode project template: `main.m`, app delegate, a Metal-capable view, `CADisplayLink`, touch/keyboard forwarding, `PrivacyInfo.xcprivacy`, `ExportOptions.plist`; uses the XCFramework |
| `shells/android` | Gradle project template: activity, JNI glue (C), `Choreographer` frames, input forwarding; uses `jniLibs/` |
| `shells/macos`, `shells/windows`, `shells/linux` | a native window per OS, or one portable library (open decision) |
| `shells/web` | the canvas inside the custom element (The web: one file in any page) plus DOM event forwarding; `index.html` template |

Placeholders are filled from `manifest.json` ([Manifest JSON (inside payloads and shells)](#manifest-json-inside-payloads-and-shells)),
with the rules in [The app kind and shells](#the-app-kind-and-shells): copied once, `Generated/` always rewritten.

### Platform components

1. lifecycle, window/surface, frame timing, input (pointer, keys,
   text) on macOS + web: the basic app lifecycle.
2. iOS and Android shells (iOS and Android).
3. storage (paths, preferences, files in the app sandbox), clipboard, open URL.
4. networking (HTTP through the platform: `URLSession`, OkHttp/`HttpURLConnection` through JNI, `fetch`), surfaced as async functions on tasks.
5. audio.
6. graphics (open decision: one portable 2D/3D API vs a thin layer per graphics API).
7. UI (open decision: drawn by the app, native views, or no UI layer).
8. Windows and Linux shells.

Lifecycle, storage, networking, audio, graphics and UI require separate
contracts and size/startup measurements, while preserving the runtime boundary.

---

## Verification, test matrix and performance gates

### Principles

- Few, useful tests (R2): each test above catches a plausible bug (wrong
  offset, wrong platform tag, payload corruption, lost state on reload).
- Validation uses independently recorded evidence in a
  location for scripts (`tests/targets/`, **Illustrative**), with outputs under
  `build/`.

### The runtime-unchanged check

A script `tests/targets/unchanged.py` (**Illustrative**):

1. Builds `libtork` (`make -C libtork`) at the pre-part revision and at the
   candidate, with identical flags.
2. Compares the code and data sections of every object from `src/vm`,
   `src/lib` and `src/bytecode` (`llvm-objcopy --dump-section` or the object
   reader from [Layout table and ABI check](#layout-table-and-abi-check)). Any difference fails.
3. For codegen changes: compares `tork disasm --native=asm` of every benchmark
   workload and `tork build --native-object` output for the host target.

### Gates per part

| Part | Gate |
|---|---|
| A | none beyond tests |
| B | host kit's libtork objects identical to `make`'s with the same flags |
| C | packaged hello start ≤ `tork run --bytecode` start; torkhost ≤ 24 KB code (**Illustrative**) |
| D | start ≤ `tork run --bytecode`; payload fuzzing clean; runner size reported |
| E | native product speed = `tork run --native` within noise; no duplicate chunks |
| F | host-target objects byte-identical through the new path; ELF products pass the conformance suite |
| G | conformance suite passes on Windows (interpreted, then native) |
| H | `Build` constants fold at `-O 2` (no runtime lookup in disasm) |
| I/J | test apps build and run on simulator/emulator |
| K | wasm interpreter speed = Playground build; size and start budgets |
| L | reload latency budget; no dev code in release kits |
| M | extension runs on host, simulator and web |
| P | generated C call path ≤ hand-written `tk_*` path; type round trips; no deadlock or race under ThreadSanitizer |
| Q | no cost when unused (no allocation, no thread); no race under ThreadSanitizer; start time, latency, throughput and parallel speedup reported then gated |
| R | no agent in release kits or Release app builds; no slowdown with the agent present but detached; symbols/DWARF leave code bytes identical; step latency reported then gated |
| every part | runtime-unchanged check (O2); the full benchmark suite for each configuration (R1), run sequentially |

### Test matrix (CI, when CI exists; locally until then)

| Machine | Runs |
|---|---|
| macOS arm64 | A–F for macOS/iOS targets, I, K (headless Chrome), L (simulator) |
| Linux x64 | B–F for Linux targets, K, J (emulator, optional) |
| Linux arm64 or qemu | F (ELF arm64), J objects |
| Windows x64 | G |

---

## A shared library for native iOS and Android apps

write business logic once in Tork as a **library product**, and
use it from an existing Swift app and an existing Kotlin app as if it were
a native library. `tork build` generates typed Swift and Kotlin APIs (and a
C API), so nobody writes the C API, JNI or conversions by hand. No runtime
change: the bindings are generated code on top of the public C API and
`torkhost`.

### What the developer writes and gets

```swift
// Sources/Shared/pricing.tork
public func priceWithTax(_ price: Double, rate: Double) -> Double {
    price * (1 + rate)
}

public enum Currency { case usd, eur, brl }

public class Cart {
    var currency: Currency = .usd
    var _items: [Double] = []                  // '_' prefix: not exported (P4)
    func add(_ price: Double) { _items[#_items + 1] = price }
    func total() -> Double { var t = 0.0; for p in _items { t += p }; return t }
}

public async func fetchRates(_ base: String) throws -> [String: Double] {
    let data = try await Net.get("https://rates.example.dev/\(base)")   // illustrative battery calls
    return JSON.decode(data)
}
```

Members of a class are not marked `public`: `public` and `private` apply only
at module level ([diagnostic E1139](../toolchain/diagnostics.md)). The
class being public is what exports it.

```
$ tork build Shared --target ios --kind swiftpm
built .build/apple/release/SharedKit/   (Swift package: Shared.xcframework + Shared.swift)

$ tork build Shared --target android --kind gradle
built .build/android/release/shared/    (Gradle library module: Shared.kt + jniLibs/)
```

Swift app:

```swift
import Shared

let shared = try Shared()                       // one Tork state
let p = shared.priceWithTax(100, rate: 0.2)     // 120.0
let cart = shared.Cart()
cart.add(10); cart.add(5)
cart.currency = .eur
print(cart.total())                             // 15.0
let rates = try await shared.fetchRates("USD")  // [String: Double]
```

Kotlin app:

```kotlin
import dev.example.shared.Shared

val shared = Shared()
val p = shared.priceWithTax(100.0, rate = 0.2)
val cart = shared.Cart()
cart.add(10.0); cart.add(5.0)
cart.currency = Shared.Currency.EUR
println(cart.total())
val rates: Map<String, Double> = shared.fetchRates("USD")   // suspend fun
```

### Declaring the library

`.library` products take an optional third argument, a settings table, like
`.application` ([The `.application` product](#the-application-product)):

```swift
products: [
    .library(name: "Shared", targets: ["Shared"], settings: [
        batteries: ["Foundation", "Networking"],
        bindings: [
            swift: [module: "Shared"],
            kotlin: [package: "dev.example.shared", className: "Shared"],
            c: [prefix: "shared"],
        ],
        exported: "typed",          // "typed" (default) or "strict" (P4)
    ]),
],
```

The library's module (all public names of its target, merged as today,
[packages.md](../toolchain/packages.md#modules)) is the exported API.

### Output kinds

| Kind | Output | Needs |
|---|---|---|
| `swiftpm` | a local Swift package: `Package.swift`, `Shared.xcframework` (binary target `SharedCore`), `Sources/Shared/Shared.swift` (wrapper target) | Xcode tools (iOS) |
| `xcframework` | as Part I2, plus `Shared.h` (the C API) in its headers | Xcode tools |
| `gradle` | a Gradle library module: `build.gradle.kts`, `src/main/kotlin/…/Shared.kt`, `src/main/jniLibs/<abi>/libshared.so` (with the JNI glue inside) | NDK (Android) |
| `aar` | the same module compiled into an `.aar` by running Gradle | NDK + Gradle |
| `lib` / `shared` | the C API only (`Shared.h` + library) for C, C++ or other FFIs | the target's toolchain |

Using them:
- **Xcode:** File ▸ Add Package Dependencies ▸ Add Local… ▸ `SharedKit/`,
  or `.package(path: "../shared/.build/apple/release/SharedKit")` in a `Package.swift`.
- **Gradle:** `include(":shared")` + `project(":shared").projectDir = file("../shared/.build/android/release/shared")`,
  then `implementation(project(":shared"))`.

### What is exported

The generator reads the library module's declarations through the type
checker, which already resolves annotations and public names
([check.md](../toolchain/check.md)):

| Declaration | Exported as |
|---|---|
| `public func` with every parameter and the result annotated | a method on the root object (`shared.priceWithTax`) |
| `public async func` | Swift `async`, Kotlin `suspend` ([Async functions](#async-functions)) |
| `public func … throws` | Swift `throws`, Kotlin exception ([Errors](#errors)) |
| `public class` | a handle class ([Class instances are handles](#class-instances-are-handles)). Its `init` (or the generated memberwise initializer, with every parameter optional so defaults apply), and its methods and stored or computed properties with full annotations become initializer, methods and properties. Members whose name starts with `_` are not exported (**Illustrative** convention, with export visibility governed by the current language rules) |
| `public enum` whose cases have no associated values | Swift `enum: String`, Kotlin `enum class` (a case is its name at runtime, [types.md](../language/types.md)) |
| `public let` of an exportable type | a read-only property (read at each access) |
| an unannotated parameter or result, `Any`, a protocol, an enum with associated values, a function-typed property, a type function | **skipped**; listed by `tork bindings` and reported as a catalog warning at the declaration ([4.3](#new-source-diagnostics-need-catalog-identities)). With `exported: "strict"`, it is an error |

`tork bindings` prints the API before building:

```
$ tork bindings Shared
exported:
  func priceWithTax(_: Double, rate: Double) -> Double
  enum Currency { usd, eur, brl }
  class Cart { init(); var currency: Currency; func add(_: Double); func total() -> Double }
  async func fetchRates(_: String) throws -> [String: Double]
skipped:
  Sources/Shared/util.tork:12  func debugDump(_ x)   parameter 'x' has no type annotation
```

`--json` prints the same as one `bindings.response` document
([4.1](#shared-conventions)), and its `data` is the
binding description the generators read ([Generation pipeline](#generation-pipeline)).
The generator would use the checker's declarations through a retained
session. Its `async`/`throws` mapping must respect the analysis limits
([4.4](#analysis-prerequisites)). If the checker reports an
operation error (for example an analysis budget), bindings generation fails
with that error and writes nothing, never a partial API.

### Type mapping

| Tork | C (boundary) | Swift | Kotlin |
|---|---|---|---|
| `Bool` | `bool` | `Bool` | `Boolean` |
| `Double` | `double` | `Double` | `Double` |
| `Int` | `int64_t` | `Int64` | `Long` |
| `String` | `const char *` + `size_t` (UTF-8, not NUL-dependent) | `String` | `String` |
| `Buffer` | `const uint8_t *` + `size_t` | `Data` | `ByteArray` |
| `T?` | value + presence flag, or `NULL` | `T?` | `T?` |
| `[T]` | encoded value ([The boundary value encoding](#the-boundary-value-encoding)) | `[T]` | `List<T>` |
| `[String: T]` | encoded value | `[String: T]` | `Map<String, T>` |
| shape `{name: String, age: Int}` (annotation) | encoded value | a generated `struct` | a generated `data class` |
| exported enum | its case name as a string | `enum: String` | `enum class` |
| exported class | `uint64_t` handle | handle class | handle class |
| function type `(T) -> U` (parameter only) | callback + context ([Callbacks from Tork into the app](#callbacks-from-tork-into-the-app)) | closure | lambda |
| `Void` / no result | `void` | `Void` | `Unit` |

Arrays from Tork must be dense from index 1; anything else is a conversion
error ([Errors](#errors)). Numbers that should be `Int` but arrive as a
non-integral `Double` are an error too, never truncated silently.

### The boundary value encoding

Scalars cross directly as C arguments and results. Composite values (arrays,
maps, shapes, optionals of them) cross as **one encoded byte buffer**. That
is one allocation per call instead of one per element, and every language
can decode it without calling back into C. This is the same idea as Dart's
`Dart_CObject` (`runtime/include/dart_native_api.h`): values detached from
the managed heap.

```
value := tag:u8 payload
  0 nil
  1 false            2 true
  3 double:f64       4 int:i64
  5 string: len:u32 bytes
  6 buffer: len:u32 bytes
  7 array:  count:u32 value{count}
  8 map:    count:u32 (key:string value){count}       keys sorted bytewise
  9 handle: u64
 10 enumcase: len:u32 bytes
```

Little-endian. The C side encodes from a Tork value with `tk_*` reads
(`tk_rawiter`, `tk_tonumberx`, `tk_tolstring`, …) and decodes by pushing
values. The Swift and Kotlin sides have generated decoders for exactly the
types they expect (no generic reflection). Nesting depth is capped at 200
(**Illustrative**; deeper is a conversion error, not a crash). The encoder uses a
growable buffer owned by the instance and reused across calls.

### Class instances are handles

- A Tork instance crossing to Swift/Kotlin is stored in a per-state handle
  table (a Tork table in the registry: integer key → instance), and the
  native side gets the key as a `uint64_t`.
- The generated Swift/Kotlin class holds the handle. Swift releases it in
  `deinit`. Kotlin uses `java.lang.ref.Cleaner` plus an explicit
  `close()` (`AutoCloseable`). Release removes the table entry, so the
  instance becomes collectable.
- The same Tork instance crossing twice gets the **same** handle (the
  table also maps instance → key), so `===` in Swift and `===` in Kotlin
  hold for the wrapper objects (the wrappers are cached per handle).
- A handle used after `Shared` is closed raises a `SharedError.closed` /
  `IllegalStateException`.

### Async functions

Every exported function is called through a small generated **Tork shim
module**, compiled into the product. The shim does the task and error work
in Tork, so the C layer only makes plain calls:

```swift
// generated: .build/<…>/bindings/__bindings.tork  (illustrative)
import Shared

public func fetchRates(_ base: String, _ done: (Bool, Any) -> ()) {
    Task {
        do {
            let r = try await Shared.fetchRates(base)
            done(true, r)
        } catch {
            done(false, error)
        }
    }
}
```

- C: `uint64_t shared_fetchRates_start(SharedRef *s, const char *base, size_t len, shared_done done, void *ctx, SharedError *err);`
  returns a call id. `done(ctx, ok, value_or_error_encoded, size)` runs on the
  instance's executor ([Threads and the event loop](#threads-and-the-event-loop)) when the task finishes.
- `shared_cancel(SharedRef *s, uint64_t call)` cancels the task
  (`t.cancel()`); it then finishes with `CancellationError`.
- **Swift:** `func fetchRates(_ base: String) async throws -> [String: Double]`
  through `withTaskCancellationHandler` + `withCheckedThrowingContinuation`;
  Swift task cancellation calls `shared_cancel`.
- **Kotlin:** `suspend fun fetchRates(base: String): Map<String, Double>`
  through `suspendCancellableCoroutine`; `invokeOnCancellation` calls
  `shared_cancel`.

### Errors

Every call has an error out-parameter in C:

```c
typedef struct SharedError {
    int code;               /* 0 none; SHARED_E_TORK, SHARED_E_CONVERSION, SHARED_E_CLOSED, SHARED_E_MEMORY */
    const char *message;    /* UTF-8; valid until the next call on this instance */
    const char *traceback;  /* the Tork traceback, file:line per frame; in release too (R9) */
} SharedError;
```

| Source | Swift | Kotlin |
|---|---|---|
| a Tork `throw` / runtime error | `throw SharedError.tork(message:)` | `SharedException(message)` |
| a value that does not convert | `SharedError.conversion(message:)` | `IllegalArgumentException` |
| use after close | `SharedError.closed` | `IllegalStateException` |
| the state's memory limit | `SharedError.memory` | `OutOfMemoryError` is **not** used; `SharedException` with code |

Functions not marked `throws` can still fail at runtime: their Swift
wrappers are still `throws`. **Illustrative** alternative: non-`throws`
functions trap (`fatalError`) on a Tork error, as Swift would. This is an
open decision.

### Callbacks from Tork into the app

A parameter of function type receives a Swift closure or Kotlin lambda:

```swift
public func watch(_ onChange: (Double) -> ()) { listeners[#listeners + 1] = onChange }
```

```swift
shared.watch { total in print("total is \(total)") }
```

- The wrapper keeps the closure in a native-side table and passes
  `(callback, ctx)` to C. C pushes a C closure with the context as an
  upvalue; calling it from Tork encodes the arguments and calls back on the
  same thread.
- The C closure's context is released when Tork drops the function: it is
  wrapped in a userdata with a finalizer (the existing finalization of
  userdata), which calls the wrapper's release, so the Swift/Kotlin closure is freed.
  This plays the role of Dart's `NativeFinalizer` (`sdk/lib/ffi/native_finalizer.dart`).
- A callback that throws in Swift/Kotlin becomes a Tork error at the call
  site in Tork.

### Threads and the event loop

A `tk_State` is single-threaded ([task.md](../library/task.md)), while apps
call from any thread. **Illustrative model: one serial executor per instance.**

- Every call and every `tkh_step` run on the instance's executor: a serial
  `DispatchQueue` (Swift), a single-thread `ScheduledExecutorService` or a
  `HandlerThread` (Kotlin).
- Synchronous functions run with `queue.sync` / a blocking submit, so they
  look synchronous to the caller. A call made **from** the executor (a
  re-entrant call inside a callback) runs inline instead of dispatching, so
  it cannot deadlock.
- The executor drives the event loop: after each call, and whenever
  `tkh_step` returns a delay, it schedules the next step on itself. Timers
  (`Task.sleep`) and async functions progress without the app doing anything.
- Several `Shared()` instances are independent states, and can run in
  parallel on different executors. Values never cross between them except
  by copying through the app.
- The C layer adds a debug check: a call from a thread other than the one
  currently stepping the state aborts with a clear message.

Alternatives (open decision): confine the instance to the main thread (no
hop, but blocks UI on long calls), or a mutex instead of an executor (no
hop, but timers then need a separate driver).

### Generation pipeline

```
Sources/  ──tork check──►  binding description (JSON, P4)
                                │
            ┌───────────────────┼─────────────────────┬────────────────────────┐
            ▼                   ▼                     ▼                        ▼
   __bindings.tork       shared_c.c + Shared.h    Shared.swift           shared_jni.c + Shared.kt
   (Tork shims, P8)      (C API over tk_*/tkh_*)  (wrapper over C API)   (JNI over C API; Kotlin wrapper)
            │                   │                                          │
            └──── compiled into the product (Ahead-of-time compilation of a whole product) ──── linked into the library ┘
```

Generated C API, for the example:

```c
/* Shared.h — generated; do not edit */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct SharedRef SharedRef;
typedef struct SharedError SharedError;      /* P9 */
typedef void (*shared_done)(void *ctx, bool ok, const uint8_t *value, size_t size);

#define SHARED_API_HASH 0x6d2f8a91c03e5b17ull   /* hash of the binding description */

SharedRef *shared_open(size_t heap_limit, SharedError *err);
void       shared_close(SharedRef *s);
uint64_t   shared_api_hash(void);
double     shared_step(SharedRef *s, double now);          /* the executor calls it */

double     shared_priceWithTax(SharedRef *s, double price, double rate, SharedError *err);

uint64_t   shared_Cart_new(SharedRef *s, SharedError *err);
void       shared_Cart_add(SharedRef *s, uint64_t self, double price, SharedError *err);
double     shared_Cart_total(SharedRef *s, uint64_t self, SharedError *err);
const char*shared_Cart_get_currency(SharedRef *s, uint64_t self, size_t *len, SharedError *err);
void       shared_Cart_set_currency(SharedRef *s, uint64_t self, const char *v, size_t len, SharedError *err);

uint64_t   shared_fetchRates_start(SharedRef *s, const char *base, size_t len,
                                   shared_done done, void *ctx, SharedError *err);
void       shared_cancel(SharedRef *s, uint64_t call);
void       shared_release(SharedRef *s, uint64_t handle);
```

Generated JNI (excerpt):

```c
JNIEXPORT jdouble JNICALL
Java_dev_example_shared_Shared_nativePriceWithTax(JNIEnv *env, jclass cls, jlong ref,
                                                  jdouble price, jdouble rate)
{
    SharedError err = {0};
    double r = shared_priceWithTax((SharedRef *)(intptr_t)ref, price, rate, &err);
    if (err.code)
        shared_jni_throw(env, &err);
    return r;
}
```

Generated Swift (excerpt):

```swift
public final class Shared {
    let ref: OpaquePointer
    let queue = DispatchQueue(label: "Shared.tork")
    public init(heapLimit: Int = 0) throws {
        guard shared_api_hash() == SHARED_API_HASH else { throw SharedError.mismatch }
        var err = SharedError()
        guard let r = shared_open(heapLimit, &err) else { throw SharedError(err) }
        ref = r
        startStepping()
    }
    public func priceWithTax(_ price: Double, rate: Double) throws -> Double {
        try onQueue { err in shared_priceWithTax(ref, price, rate, &err) }
    }
}
```

The generators are part of `toolchain/target/` (C, JNI, Swift and Kotlin
emitters, each a small template writer). No Swift or Kotlin compiler runs
inside `tork`. Xcode and Gradle compile the wrappers.

### Versioning

- `SHARED_API_HASH` is the hash of the binding description. The wrapper
  checks it when opening, so a wrapper and a library from different builds
  fail clearly (`mismatch`) instead of calling wrong signatures.
- Rebuilding with an unchanged API keeps the hash, so app code and wrappers
  need no regeneration.

### Performance

- No runtime change. A scalar call costs: one executor dispatch (when the
  caller is on another thread), the C function, a `tk_call` of the shim,
  and the Tork function.
- **Gate:** the generated C path for a scalar function costs no more than a
  hand-written `tk_*` call sequence doing the same work (measured in C on the
  host, 15 runs).
- **Reported:** round-trip time per call from Swift and Kotlin (with and
  without a thread hop), and encode/decode throughput for a 1,000-element
  array and map. These numbers set the budgets.
- The shim adds one Tork call per exported call. If measurement shows it
  matters for synchronous functions, the C layer may call the library
  function directly and keep the shim only for async functions (decided by
  the gate, not up front).

### Tests

- Round trip of every type in [Type mapping](#type-mapping), including empty
  arrays/maps, `nil` optionals, non-ASCII strings and embedded NUL in strings.
- Conversion errors: a sparse array, a map with a non-string key, a fractional
  `Int`. Each raises the conversion error, never crashes.
- A handle crossing twice gives the same wrapper. Releasing it lets the
  instance be collected (checked with a finalizer in a test build).
- Async: completion, a Tork error, and cancellation from Swift and from
  Kotlin. A cancelled call never calls `done` twice.
- Callbacks: invoked with converted arguments; released when Tork drops them.
- Threads: two threads calling the same instance concurrently are
  serialized (run under ThreadSanitizer on the host C test). A re-entrant
  call from a callback does not deadlock.
- A stale wrapper with a changed API hash fails at `init`.
- iOS simulator and Android emulator smoke tests: the example in
  [What the developer writes and gets](#what-the-developer-writes-and-gets) prints the expected values.

---

## Worker states: using several cores

let a Tork app do heavy computation without blocking its main
thread, and use every core, while each `tk_State` stays single-threaded as
today. A worker is **another state on another thread**, running modules of
the same product; the two exchange **copied** values. This is the model
`task.md` already describes ("a host that wants several cores runs several
states and passes data between them by copying"), made into a small
standard API. It is the equivalent of Dart isolates and browser Web Workers.
No runtime change: workers live in `torkhost`, built on the public C API,
the task scheduler and the interrupt mechanism.

### Where work runs in an app

| Work | Where | How Tork code sees it |
|---|---|---|
| UI logic, app state, event handling | the main state, on the main thread | ordinary code, driven by `tkh_step` each frame |
| Waiting: network, files, database, permissions | native code on platform threads | `await` on a host operation; the task suspends, the thread stays free ([task.md](../library/task.md)) |
| Drawing | the render thread / GPU (app platform, The app platform (a separate project)) | platform modules |
| Heavy native work (decoding, crypto) | native code, background threads (Native extensions) | `await` on a host operation |
| **Heavy Tork computation** | **a worker state on its own thread** | `await worker.call(…)` |

### The Tork API

```swift
// Sources/app/main.tork — the main state
import Worker

let imaging = try Worker("./imaging", [name: "imaging", heapLimit: 64 << 20])

async func makeThumbnail(_ photo: Buffer) throws -> Buffer {
    try await imaging.call("resize", photo, 256)      // runs on the worker's thread
}

// Several workers, one per core, behind one object:
let pool = try WorkerPool("./search", [size: Worker.cores - 1])
let hits = try await pool.call("query", index, "tork")

// Streaming values back from a worker:
let progress = imaging.messages()                    // an AsyncStream (Concurrency battery)
while let m = progress.next() { print("progress \(m)") }

imaging.close()                                      // after the calls in flight finish
```

```swift
// Sources/app/imaging.tork — loaded in the worker state
import Worker

public func resize(_ image: Buffer, _ size: Int) -> Buffer {
    var out = Buffer(size * size * 4)
    for row in 0..<size {
        // … heavy loop …
        if row % 64 == 0 { Worker.post([done: row, of: size]) }   // to messages() on the main side
    }
    return out
}
```

| Member | Meaning |
|---|---|
| `Worker(module, options)` | starts a new state on a new thread and requires `module` there (path resolved like `import`, relative to the calling module). Options: `name`, `heapLimit` (bytes), `batteries` (default: the product's). Throws if the module is not in the product |
| `w.call(name, args...)` | async: calls the worker module's public function `name` with copied arguments, inside a task in the worker; returns its copied results, or throws its error ([Errors, cancellation and failure](#errors-cancellation-and-failure)) |
| `w.post(value)` | sends a copied value to the worker's `Worker.onMessage` handler, without waiting |
| `w.messages()` | an `AsyncStream` of values the worker sends with `Worker.post` |
| `w.close()`, `w.terminate()` | `close` lets calls in flight finish, then stops the worker; `terminate` interrupts it now ([Errors, cancellation and failure](#errors-cancellation-and-failure)); both are idempotent |
| `w.closed()` | async: waits until the worker has stopped |
| `w.isRunning`, `w.name` | |
| `WorkerPool(module, [size: n, …])` | `n` workers of the same module; `call` goes to the least-busy one; `close`/`terminate` apply to all |
| `Worker.cores` | the number of logical cores the platform reports (1 on the web without workers available) |
| **inside a worker:** `Worker.isWorker` | true |
| `Worker.post(value)` | sends to the owner's `messages()` |
| `Worker.onMessage(handler)` | sets the function called (as a task) for each `w.post` value |

The main state also has `Worker.isWorker == false`. Workers can create
workers (**Illustrative**: allowed, with a product-wide limit, default 64).

### What can cross

Every value crossing between states is **copied**, using the boundary
encoding of [The boundary value encoding](#the-boundary-value-encoding). It is implemented once in
`torkhost` and shared by sections P and Q.

| Value | Crosses as |
|---|---|
| `nil`, `Bool`, `Double`, `Int`, `String` | itself |
| `Buffer` | a copy of its bytes |
| a table without metatable (arrays, maps, nested) | a deep copy; array part and string/number/boolean keys |
| an enum case without values | its name (it is a string at runtime) |
| a function, thread, userdata, class instance, enum case with values, a table with a metatable | **error** (`WorkerError.unsendable`, naming the path inside the value, e.g. `args[2].owner`) |
| a cycle, or nesting deeper than 200 | **error** |

- A table reached twice inside one value is copied twice: identity is not
  preserved. **Illustrative:** keep it that way; preserving shared
  substructure is an open decision.
- Frozen tables arrive unfrozen.
- Class instances can cross once the app converts them to plain tables.
  A later `Sendable`-style protocol could automate that (out of scope here).

### How it works (torkhost)

```
 main thread                                        worker thread
 ┌──────────────────────────┐                       ┌──────────────────────────┐
 │ main tk_State            │   inbox (mutex+cond)  │ worker tk_State          │
 │ w.call → encode → post ──┼──────────────────────►│ loop: wait(inbox, next)  │
 │ task suspended           │                       │   decode → task: call f  │
 │                          │   outbox              │   encode results         │
 │ tkh_step: drain outbox ◄─┼───────────────────────┼── post + wake(owner)     │
 │   → tk_taskresume(task)  │                       │   tkh_step(now, 0)       │
 └──────────────────────────┘                       └──────────────────────────┘
```

- **Starting:** `Worker(…)` creates the thread. The new thread runs
  `tkh_create` for the same product with a flag marking it a worker (so the
  `opened` callback does not register UI/platform modules), then requires the
  module.
- **Worker loop:** wait on the inbox's condition variable with a timeout
  equal to `tkh_step`'s returned delay; decode each message; run calls as
  tasks; `tkh_step`. Calls that `await` interleave inside the worker;
  CPU-bound calls run one after another.
- **Results:** encoded into the owner's outbox, then the owner is woken.
  The owner drains its outbox at the start of its next `tkh_step` and
  resumes each waiting task with `tk_taskresume` (or `tk_taskfail`), the
  existing host-operation pattern.
- **Waking the owner** needs one addition to `tkh_Config`, callable from
  any thread:

  ```c
  typedef struct tkh_Config {
      /* … as in C1 … */
      void (*wake)(void *ud);   /* a worker posted a result: schedule a tkh_step soon.
                                   NULL: tkh_main's loop and the default drivers handle it */
  } tkh_Config;
  ```

  Shells implement it with `dispatch_async(main)` (Apple), `ALooper_wake` /
  `Handler.post` (Android) and `postMessage` (web). `tkh_main` replaces its
  sleep with a timed wait on a condition variable, so a result wakes it at
  once.
- **Threads and locks** are the host's only new platform code:
  `hosts/src/tkh_thread_posix.c` (pthreads) and `tkh_thread_win32.c`
  (`CreateThread`, `SRWLOCK`, `CONDITION_VARIABLE`). libtork stays free of
  threads ([Embedding rules](../embedding/README.md#rules)).
- **Native code:** each worker binds the product's AOT objects to its own
  prototypes. **To verify during Q:** that binding the same object in
  several states at the same time is safe (the records are relocated
  static data; shared contexts already exist for in-memory code,
  `tk_codegen_newshared`). If it is not, workers use the shared-context API
  or run interpreted until that is resolved.
- **Hash seed:** workers use the product's seed (required by its objects).
  Encoded messages never depend on hashes.

### Workers on the web

The browser has no shared-memory threads without COOP/COEP headers
([Why a classic script with everything embedded](#why-a-classic-script-with-everything-embedded)), but Web Workers
with `postMessage` need no special headers.

- Each Tork worker is a **Web Worker** running its own instance of the same
  wasm module. The compiled `WebAssembly.Module` is posted to it, so it is
  not compiled again. The payload bytes are posted once.
- Messages are the same encoded buffers, sent as transferable `ArrayBuffer`s
  (moved between the JavaScript realms, not copied a second time).
- In single-file mode, the worker script is created from a Blob URL holding
  the loader. **To verify:** Blob-URL workers on `file://` pages in Chrome,
  Safari and Firefox. Where refused, `Worker(…)` throws `WorkerError.unavailable`
  and `Worker.cores` reports 1, so apps can fall back to running inline.
- `--split` builds use a separate `notes.worker.js`.

### Errors, cancellation and failure

| Situation | Result in the owner |
|---|---|
| the called function throws | `call` throws `WorkerError.thrown` with the error copied: a string error stays a string, a table of sendable values is copied, anything else becomes its `tostring` text; the worker's traceback in `traceback` |
| an argument or result is not sendable | `WorkerError.unsendable` with the path; nothing is sent |
| the awaiting task is cancelled | the call's task in the worker is cancelled (it notices at its next suspension point or `Task.isCancelled()`); the owner gets `CancellationError` at once |
| `terminate()`, or a CPU-bound call must stop | `tk_requestinterrupt` on the worker's state, which is safe from another thread ([sandbox.md](../embedding/sandbox.md)); its interrupt handler raises, the calls in flight fail with `WorkerError.terminated`, the thread exits |
| the worker exceeds its heap limit or crashes in Tork | its pending calls fail with `WorkerError.failed(message)`; the worker stops; other workers and the main state are unaffected |
| the owner state is destroyed | its workers are terminated and joined (`tkh_destroy`) |

### Products and packaging

- A worker module must be in the product. Modules reached by `import` already
  are ([build.md](../toolchain/build.md#bundles)). A module used only as a
  worker is listed in the manifest:

  ```swift
  .application(name: "Notes", targets: ["notes"], settings: [
      workers: ["Sources/notes/imaging", "Sources/notes/search"],
      …
  ])
  ```

  `tork build` and `tork check` warn when a string literal passed to
  `Worker(…)` names a module that is not in the product (a catalog warning,
  [4.3](#new-source-diagnostics-need-catalog-identities)).
- Workers open the product's batteries. Platform modules (window, input,
  drawing) exist only in the main state.
- Bindings (A shared library for native iOS and Android apps): a library's own Tork code can use workers internally;
  the generated Swift/Kotlin API does not change. Exposing worker pools
  directly through bindings is an open decision.
- Dev loop (Development loop: run on device, hot restart, hot reload): a reload restarts every worker with the new code (their
  state is not carried over). A hot restart restarts them too.

### Costs

- **Memory:** each worker is a full state: a bare state is under 48 KB
  ([Embedding](../embedding/README.md#rules)), plus the modules it loads and
  its heap. AOT code is not duplicated: it is static in the binary.
- **Starting a worker:** state creation, libraries and batteries, requiring
  the module. Measured ([Tests and gates](#tests-and-gates)); apps should start
  workers once and reuse them (`WorkerPool`).
- **A call:** encode, one queue post, a wake, decode, plus the same for
  the result. Proportional to the size of the values; fine for "do a lot of
  work on this data", wasteful for many tiny calls.

### Tests and gates

- Round trip of every sendable type; each unsendable kind fails with the
  right path; a cycle fails without hanging.
- 1,000 concurrent calls across a pool of 4 all complete and match the
  serial results (run under ThreadSanitizer on the host).
- `terminate()` stops a worker in an infinite loop within 100 ms.
- A worker exceeding its heap limit fails only its own calls.
- Cancellation of an awaiting task cancels the worker's task.
- Web: a worker runs in headless Chrome from `file://` and from HTTP; the
  fallback path is taken when Blob workers are refused.
- **Gate:** the main state's speed and memory with workers unused are
  unchanged: `torkhost` without any `Worker` call allocates nothing for
  workers and starts no thread.
- **Reported, then gated:** worker start time; round-trip latency of a call
  with a small argument; encode/decode throughput (MB/s) for a 1 MB `Buffer`
  and a 10,000-entry map; speedup of an embarrassingly parallel workload on a
  pool of N workers vs 1 (expected near N up to the core count).

---

## Debugging everywhere: apps, libraries, Xcode and release crashes

a source-level debugging experience that is the same on every
target, for whole apps **and** for Tork libraries embedded in native apps
(A shared library for native iOS and Android apps). It works next to Xcode and Android Studio, and inside them where
their debugger allows. Release crashes stay readable. This part makes the
remote debugging that [Remote debugging](#remote-debugging) only outlined
**required**, and adds library attach, tests on devices, LLDB integration
and release symbolication. No runtime change: everything uses the existing
debug API (`tk_Callbacks` debug hooks, `tk_breakpoint`, `tk_singlestep`,
`tk_break`, `tk_getinfo`, `tk_getlocal`, `tk_getupvalue`, `tk_debugtrace`,
interrupts).

### Principles

1. **Tork has its own debugger.** Breakpoints, stepping, stacks, locals and
   evaluation are implemented with Tork's debug API, not with LLDB/DWARF.
   This avoids the "managed language inside a C debugger" experience.
   LLDB integration ([Inside Xcode and Android Studio (LLDB)](#inside-xcode-and-android-studio-lldb)) is an
   addition, not the base.
2. **Debug builds run bytecode** (`-O 0`, `debuginfo 2`): exact stepping,
   named locals, hot reload, nothing to symbolicate.
3. **One protocol to editors:** DAP, as `tork debug --dap` already speaks
   ([debug.md](../toolchain/debug.md#debug-adapter-protocol)). The `tork`
   command is the DAP server; the device runs only a small agent.
4. **Release builds contain no debugger:** the agent is compiled out
   (`TKH_NO_DEV`), never merely disabled.
5. **Release failures are readable:** Tork errors always carry file:line
   tracebacks (line information is always kept), and native crashes can be
   symbolicated to Tork functions and lines.

### Scenarios

| Scenario | How |
|---|---|
| a Tork app on a simulator, device, desktop or browser | `tork run --target … --debug` or "Tork: Launch" in VS Code ([Commands and editor configurations](#commands-and-editor-configurations)) |
| a Tork **library** inside a native app launched by Xcode/Android Studio | `tork attach` or "Tork: Attach" ([Debugging a library inside a native app](#debugging-a-library-inside-a-native-app)) |
| Swift/Kotlin and Tork at the same time | Xcode/Android Studio + VS Code on the same process ([Mixed sessions: Swift or Kotlin and Tork together](#mixed-sessions-swift-or-kotlin-and-tork-together)) |
| library tests on a simulator, emulator, device or browser | `tork test --target …` ([Tests on simulators, devices and browsers](#tests-on-simulators-devices-and-browsers)) |
| from Xcode's or Android Studio's LLDB console | `tork bt`, `tork locals`, `tork break` ([Inside Xcode and Android Studio (LLDB)](#inside-xcode-and-android-studio-lldb)) |
| a crash report or error from a release build | Tork tracebacks, local function symbols, `tork symbolize` ([Release diagnostics](#release-diagnostics)) |

### The debug agent

The agent is part of the **debug** `torkhost` (`hosts/src/tkh_agent.c`),
compiled only with `TKH_DEV`. It talks to `tork` over the dev channel
([The dev host](#the-dev-host)).

**What it does on the device:**

- **Hooks only when attached.** The agent sets the `debugbreak`,
  `debugstep`, `debuginterrupt` and `debugprotectederror` callbacks when a
  debugger attaches and clears them on detach. As today, a program pays
  nothing for the debugger until a breakpoint or a step needs it
  ([debug.md](../toolchain/debug.md)).
- **Breakpoints by source and line.** Module chunk names are package
  paths (`Sources/Shared/pricing.tork`), the same paths the editor shows.
  `torkhost` registers every module loader, so the agent applies pending
  breakpoints to a module right after it loads (`tk_breakpoint` on the module
  function), as `tork debug` does for `require`.
- **Stopping.** In the hook, the agent sends a `stopped` event and blocks
  that thread, serving requests (stack, scopes, variables, evaluate, set
  variable, continue, step) until told to continue. Only the thread running
  that state stops; the app's other threads keep running.
- **Pause.** `tk_requestinterrupt` (safe from the agent's network thread),
  then `tk_break` from the interrupt handler at the next back-edge or call,
  as `tork debug --dap` does.
- **Stepping:** `tk_singlestep` with the same `next`/`stepIn`/`stepOut`
  rules as `tork debug`, including coroutines and tasks.
- **Evaluate, conditions, logpoints.** Device kits have **no compiler**
  ([What a kit is](#what-a-kit-is)), so `tork` compiles. The agent reports the
  visible local and upvalue names of the frame. `tork` compiles the
  expression as a function whose parameters are those names and sends its
  bytecode. The agent loads it and calls it with the frame's values
  (read-only, as `print` in `tork debug`). `setVariable` evaluates the same way and
  stores with `tk_setlocal`/`tk_setupvalue`/a table write.
- **Workers** (Worker states: using several cores) appear as DAP threads, one per state, each with its
  own agent hooks. Stopping one worker does not stop the others.
- **Exceptions:** `uncaught` and `all` filters as in `tork debug`, through
  `debugprotectederror`.

**Messages on the dev channel** (JSON lines, `type` + `data`, alongside L3's):

| Direction | `type` | `data` |
|---|---|---|
| tork → agent | `debug.attach` / `debug.detach` | `{"exceptions":["uncaught"]}` |
| tork → agent | `debug.breakpoints` | `{"source","lines":[{"line","condition":"<base64 bytecode>"?,"hit"?,"log":[…]?}]}` |
| agent → tork | `debug.verified` | `{"source","lines":[{"requested","actual"}]}` |
| agent → tork | `debug.stopped` | `{"thread","reason":"breakpoint|step|pause|exception|entry","text"?}` |
| tork → agent | `debug.stack` | `{"thread","start","count"}` → reply `{"frames":[{"name","source","line"}]}` |
| tork → agent | `debug.scopes` / `debug.variables` | frame / variables reference → names, values as printed, child references for tables |
| tork → agent | `debug.names` | `{"frame"}` → visible local and upvalue names (for compiling evaluations) |
| tork → agent | `debug.evaluate` | `{"frame","chunk":"<base64>"}` → `{"result"}`, or `{"error":{"reason","message"}}` |
| tork → agent | `debug.continue` / `next` / `stepIn` / `stepOut` / `pause` | `{"thread"}` |

`tork` translates between DAP and these messages. The editor never talks to
the device directly.

### Commands and editor configurations

```
tork run [product] --target <id> [--device <id>] --debug [--wait] [--hot]
    Builds debug, launches, attaches the debugger. --wait stops on entry.

tork attach [product] --target <id> [--device <id>] [--port n] [--dap]
    Waits for a debug build of the product (app or library) to connect,
    then debugs it. --dap speaks DAP on stdin/stdout for editors.

tork debug --dap --attach
    The form VS Code launches; equivalent to tork attach --dap.
```

VS Code ([tork-lang/tork-vscode](https://github.com/tork-lang/tork-vscode) declares both request types for the `tork` debugger):

```json
{
  "version": "0.2.0",
  "configurations": [
    { "type": "tork", "request": "launch", "name": "Tork: iPhone simulator",
      "product": "Notes", "target": "iossim-arm64", "device": "iPhone 16", "hot": true },
    { "type": "tork", "request": "attach", "name": "Tork: attach to Shared (iOS sim)",
      "product": "Shared", "target": "iossim-arm64" },
    { "type": "tork", "request": "attach", "name": "Tork: attach to Shared (Android)",
      "product": "Shared", "target": "android-arm64", "device": "38211FDH2005XY" }
  ]
}
```

Hot reload ([Hot reload semantics](#hot-reload-semantics)) works during a debug session.
Breakpoints in reloaded modules are reapplied to the new functions.

### Debugging a library inside a native app

The native app is built and launched by Xcode or Android Studio as usual.
This is the equivalent of Flutter's "add-to-app" with `flutter attach`.

**1. A debug build of the library:**

```
tork build Shared --target ios --kind swiftpm --debug
tork build Shared --target android --kind gradle --debug
```

**2. Connecting.** When the app creates its first `Shared()` instance in a
debug build, the agent connects to `tork attach`:

| Target | Transport |
|---|---|
| iOS simulator, desktop | `127.0.0.1:<port>`: the simulator shares the Mac's network |
| Android emulator/device | `tork attach` runs `adb reverse tcp:<port> tcp:<port>`; the agent connects to `127.0.0.1:<port>` |
| iOS device | the agent connects to the Mac over the USB network interface used by `devicectl` (**to design**: address discovery; fallback: Wi-Fi with the Mac's address in the debug payload) |
| web | the debug loader's WebSocket to `tork serve` ([`tork serve` for the web](#tork-serve-for-the-web)) |

The port defaults to the one in the debug payload. An environment
variable `TORK_DEV=host:port`, set in the Xcode scheme or the Android run
configuration, overrides it. If nothing is listening, the agent retries in
the background with backoff and the app runs normally.

**3. One package, debug and release.** The app must never ship the agent
(App Store Review Guideline 2.5.2 forbids code that accepts downloaded
bytecode). The generated packages contain both variants, and the app's own
build configuration chooses:

- **Swift package:** the XCFramework's archive holds the release payload,
  the native objects, a debug payload and the agent as **separate archive
  members**. The generated `Shared.swift` references the debug members only
  under `#if DEBUG`. A static archive links only members that something
  references, so Release builds of the app contain neither the agent nor the
  debug payload. **Gate:** `nm` of a Release app shows no `tkh_agent` symbol.
- **Gradle module:** per-build-type sources: `src/debug/jniLibs/` (debug
  library with agent) and `src/release/jniLibs/` (release library), so
  `assembleRelease` never packages the agent.

**4. Using it:** run the app from Xcode/Android Studio, run "Tork: Attach"
in VS Code, set breakpoints in `Sources/Shared/*.tork`. A call from Swift
into `shared.priceWithTax(…)` stops at the Tork breakpoint. Saving a
`.tork` file reloads it in the running app.

### Mixed sessions: Swift or Kotlin and Tork together

- Xcode (LLDB) debugs Swift; VS Code debugs Tork; both attach to the same
  process. They do not conflict: LLDB controls native threads through the
  OS, the agent works inside the library.
- **What stops:** a Tork breakpoint stops only the thread running that
  state, the instance's executor ([Threads and the event loop](#threads-and-the-event-loop)).
  A Swift caller waiting with `queue.sync` waits with it. The UI freezes only
  if the call was made synchronously from the main thread.
- **Watchdogs:** iOS terminates apps whose main thread is blocked for long.
  Under Xcode's debugger the watchdog is relaxed. Without it, debugging Tork
  called synchronously from the main thread may trigger it. The bindings
  docs recommend async calls from the main thread.
- **LLDB pausing everything:** when Xcode pauses the process, the Tork agent's
  network thread pauses too. VS Code shows the session as unresponsive until
  Xcode continues (documented; nothing to fix).
- **Errors across the boundary** carry the Tork traceback ([Release diagnostics](#release-diagnostics)),
  so Xcode's console shows `pricing.tork:12` in the thrown `SharedError`.

### Tests on simulators, devices and browsers

```
tork test --target iossim-arm64 [--device "iPhone 16"] [--filter text] [--json]
tork test --target android-x64 [--device emulator-5554]
tork test --target web [--browser chrome]
tork test --target linux-arm64 --device ssh://pi@raspberrypi
```

- `tork build` makes a **test product**: the package's test targets plus the
  Testing battery, built for the target (debug).
- The kit includes a minimal **test-runner shell** per mobile target: an app
  with no UI that runs the payload and streams results over the dev channel
  in the format of `tork test --json`
  ([test.md](../toolchain/test.md#tork-test)). For the web it is a page
  opened in a headless browser by `tork serve`.
- `tork` installs it (simctl, adb, devicectl), runs it, prints results, and
  exits with `tork test`'s codes.
- `--debug` attaches the debugger to the test run (R3); VS Code's Test
  Explorer can run tests on a chosen target through `tork test --json --target`.

### Inside Xcode and Android Studio (LLDB)

Xcode has no public API for adding another language's debugger. Android
Studio debugs native code with LLDB too. Tork offers two tiers through LLDB;
a third is excluded.

**Debug API — LLDB commands that understand Tork (included).**
A Python script `tork_lldb.py` ships in every debug kit and generated
package. It is loaded with `command script import`: the generated Swift package and Xcode
scheme add it to the scheme's LLDB init file; for Android Studio it is
listed in the run configuration's LLDB startup commands.

```
(lldb) tork bt
#0 priceWithTax at Sources/Shared/pricing.tork:12
#1 Cart.total at Sources/Shared/pricing.tork:8
(lldb) tork locals
price = 100.0   rate = 0.2
(lldb) tork print price * (1 + rate)
120.0
(lldb) tork break Sources/Shared/pricing.tork:12
breakpoint set (pending until the module loads)
(lldb) tork pause
```

How it works without touching the runtime:

- **Safe points only.** Reading a state while another thread is in the
  middle of an instruction is unsafe, so commands that call into the state
  run only when the process is stopped **inside the agent's hook function**
  `tkh_agent_stopped(L)`. The state is consistent there. Elsewhere,
  `tork bt` explains this and offers `tork pause`.
- **Breakpoints:** `tork break` records the breakpoint in the agent through
  an LLDB expression (`tkh_agent_lldb_break(file, line)`), which applies it
  with `tk_breakpoint` now or when the module loads. The script sets one
  native LLDB breakpoint on `tkh_agent_stopped`, so a Tork breakpoint stops
  Xcode with the Tork location printed in the console.
- **`tork pause`:** calls `tkh_agent_lldb_pause()`, which requests an interrupt;
  the next `continue` stops at the next back-edge or call inside
  `tkh_agent_stopped`.
- **Reading values:** `tork bt`, `tork locals` and `tork print` call
  `tkh_agent_lldb_*` functions with LLDB's expression evaluator. They use
  `tk_getinfo`, `tk_getlocal` and the printer, and return a string. `tork print` needs
  the compiler and works only while `tork attach` is connected; otherwise
  it prints locals and table fields only.
- The VS Code agent session and the LLDB commands can be used together or
  separately.

Limitation: Xcode's source editor and Variables pane show the C hook
function, not the `.tork` file. Tork is debugged from the LLDB console. Newer
LLDB scripted extension points that could show Tork frames in the call-stack
view are **to investigate**, not promised.

**DWARF for native code (optional).**
For debugging release-like **native** builds in Xcode/Android Studio
directly, the object writer can emit DWARF:

| Section | Content |
|---|---|
| `.debug_line` / `__DWARF,__debug_line` | native code addresses → `.tork` file and line, from the bytecode's line information |
| `.debug_info`, `.debug_abbrev`, `.debug_str` | one subprogram per Tork function (name, file, line, address range); locals as `DW_OP_breg` locations relative to the register holding the frame base, typed as the runtime's value structure |
| LLDB formatter (in `tork_lldb.py`) | prints a Tork value from its tagged representation |

Then LLDB can stop on `.tork` lines, step by line and show the call stack
with Tork function names, in Xcode's editor. Apple's tools collect it into
the dSYM through the debug map, and Android keeps it in the unstripped `.so`.
Limitations: only natively compiled functions are covered (interpreted ones
appear as interpreter frames); locals may show stale values where the code
generator keeps a number in a machine register, as in optimized C.
**Gate:** emitting DWARF does not change a single byte of `__text`/`.text`.

**Tier 3 — full Xcode integration: excluded.** Syntax highlighting in
Xcode, gutter breakpoints wired to Tork's debugger, and a Tork variables pane
are not possible through supported Apple APIs; tools that install language
specifications into Xcode's internal folders break with Xcode updates.

### Release diagnostics

1. **Tracebacks in errors, always.** A Tork error that crosses into Swift or
   Kotlin (A shared library for native iOS and Android apps) carries the Tork traceback (`tk_debugtrace`) in release
   too, since line information is always in the bytecode. Errors reported by
   `tkh_*` (uncaught task errors, entry failures) include it as well. The
   cost is on the error path only. ([Errors](#errors) is updated accordingly.)
2. **Function symbols for native code.** Each AOT object gains one local
   (non-exported) symbol per Tork function in `__text`/`.text`:
   `tork.<module>.<function>:<line>`, e.g. `tork.Sources/Shared/pricing.priceWithTax:11`.
   Crash reports then name the Tork function instead of the nearest
   unrelated symbol. App Store builds strip local symbols from the binary,
   but the dSYM keeps them, so Apple's symbolication (Xcode Organizer,
   crash reporting services) shows them. Android keeps them in the
   unstripped `.so` for `ndk-stack` and the Play Console's native symbol upload.
   **Gate:** symbols do not change code bytes.
3. **Line maps and `tork symbolize`.** `tork build --mode native` writes
   `.build/<target>/<config>/<product>/<product>.tkmap`: per object, the code
   ranges of each function and its address → line table. `tork symbolize`
   rewrites a crash log's native Tork frames as `file:line`:

   ```
   $ tork symbolize Notes-2026-11-02.ips --map .build/ios-arm64/release/Notes/Notes.tkmap
   Thread 0 Crashed:
   0  Notes  tork.Sources/notes/view.render:41 + 312   →  Sources/notes/view.tork:47
   ```

   With DWARF integration DWARF, standard tools resolve lines too; the map remains for
   targets and services without DWARF.
4. **Interpreter frames.** A crash inside the interpreter while running Tork
   code is a runtime bug, not a Tork error. The report shows `tki_execute`.
   A debug-only option of `torkhost` (`TKH_CRASH_BREADCRUMB`) records the
   last Tork function and line entered at each call into a fixed buffer
   that crash reports include as a note. It is debug only, because it costs
   a hook on every call.

### Tests and gates

- **Functional:** set a breakpoint, step in/over/out, read locals and
  upvalues, evaluate, set a variable and pause, on: desktop, iOS simulator,
  Android emulator and headless Chrome. The same DAP test script
  (`tests/toolchain/dap.py`) runs against `tork debug --dap` and `tork attach --dap`.
- Library attach: a Swift test app and a Kotlin test app calling a debug
  library stop at a Tork breakpoint; their Release builds contain no agent
  symbols (`nm`).
- LLDB: `tork_lldb.py` commands on a stopped simulator process, scripted
  through `lldb --batch`.
- Release: a forced native crash is symbolicated by `tork symbolize` to the
  right line; a Tork error thrown into Swift in Release carries the
  traceback.
- **Gates:** release kits contain no agent code; with the agent present but
  no debugger attached, a debug build runs at the speed of the same build
  without the agent (no hooks set); emitting symbols or DWARF leaves code
  bytes identical; step latency on the simulator ≤ 50 ms (measured against this design budget).

---

## Design alternatives

These alternatives are unresolved; the examples above do not select them.

1. **Folder and project layout:** `hosts/` and `toolchain/target/` in this
   repo (illustrative); the app platform as a separate repository or a top-level
   folder.
2. **Release optimization level:** `-O 2` by default in release (enables
   `Build` constant folding) or use the current default, `-O 1`.
3. **Runners for other OSes:** build every kit locally only, or also publish
   prebuilt, signed runners per Tork release.
4. **Default `--cpu`:** `baseline` for every non-host target (illustrative), or
   ship `baseline,jscvt` variants by default for arm64.
5. **Hash seed policy:** one seed per build for native products (required
   by objects) and a random seed per run for interpreted ones (illustrative).
6. **Minimum OS versions:** iOS 15 / Android API 26 / macOS 12 (illustrative).
7. **Web toolchain:** Emscripten (as the Playground) or wasi-sdk with a
   hand-written shim. Decide after measuring size and speed.
8. **Web defaults:** single file (illustrative) vs split; element naming
   (`tork-<product>` default, illustrative); maximum run time watchdog.
9. **`Build`, `Assets` and `Web`:** standard modules provided by `torkhost`
   (illustrative), or batteries.
10. **Hot reload scope:** the semantics in [Hot reload semantics](#hot-reload-semantics), or
    hot restart only.
11. **Windows:** MSVC vs clang-cl as the
    supported compiler.
12. **App platform:** graphics approach, UI approach, desktop window
    backend (own per-OS code vs an established C library behind
    `tkp_platform.h`), permission list.
13. **Android activity type:** `NativeActivity`, a custom `Activity` with JNI,
    or a `GameActivity`-style one.
14. **Bindings threading:** one serial executor per instance (illustrative),
    main-thread confinement, or a mutex ([Threads and the event loop](#threads-and-the-event-loop)).
15. **Bindings export rules:** skip untyped declarations with a warning
    (illustrative) or fail; the `_` prefix to hide class members; whether
    enums with associated values are exported.
16. **Bindings errors:** every wrapper `throws` (illustrative), or only
    functions declared `throws`, with others trapping on a Tork error.
17. **Bindings async mapping:** Swift `async`/Kotlin `suspend` (illustrative),
    or completion callbacks for older app code; Kotlin `Flow` for callbacks
    called more than once.
18. **Bindings packaging:** source modules (SwiftPM package, Gradle module,
    illustrative) or compiled `.aar`/framework by default.
19. **Where `Worker` lives:** a standard module of `torkhost` (illustrative), a
    battery, or the app platform.
20. **Worker copy rules:** duplicate shared substructure (illustrative) or
    preserve identity inside one message; whether frozen tables stay frozen.
21. **Zero-copy buffers between states:** excluded (it needs runtime support);
    a shared-memory design would require a different runtime contract.
22. **Workers through bindings:** keep them internal to the library
    (illustrative), or expose pools in the Swift/Kotlin API.
23. **Nested workers:** allowed with a product-wide limit (illustrative: 64), or
    only the main state may create workers.
24. **Debug and release in one bindings package:** separate archive members
    selected by `#if DEBUG` and per-build-type `jniLibs` (illustrative), or
    separate debug and release packages.
25. **iOS device transport for the agent:** the USB network interface
    (to design) or Wi-Fi only.
26. **Release tracebacks through bindings:** always on (illustrative), or opt-in
    for apps that prefer not to expose file paths in error messages.
27. **LLDB DWARF integration (DWARF):** include or omit DWARF alongside debug API integration.
28. **Crash breadcrumb:** include the debug-only option (illustrative) or not.
29. **Target-aware checking:** manifest-driven (illustrative) or new
    `tork check --target/--define` flags, which change the agent-friendly
    checker's contract ([4.2](#target-aware-checking)).
30. **Check on save during hot reload:** advisory (illustrative), with an
    optional `--hot-strict` that blocks reloads on checker errors.
31. **Catalog allocations:** the severities in
    [4.3](#new-source-diagnostics-need-catalog-identities), confirmed
    before each finding is allocated.

---

## Excluded scope

- Any change to the VM, the standard library, the bytecode format or the
  public runtime headers ([1.1](#the-runtime-is-not-modified)).
- A JIT on devices that forbid executable memory, or code downloaded at run
  time in release builds.
- Compiling Tork directly to WebAssembly or JavaScript (a separate project
  if ever wanted). The web runs the interpreter.
- Whole-program type-flow optimization, tree shaking inside modules, or
  obfuscation.
- Package registries and dependency resolution (`dependencies` stays
  empty, [packages.md](../toolchain/packages.md#the-manifest)).
- Store submission automation beyond producing `.ipa`/`.aab` files.
- Shared memory or zero-copy object transfer between states; workers copy
  ([What can cross](#what-can-cross)).
- Full Xcode integration of Tork (syntax highlighting, editor breakpoints,
  variables pane) beyond LLDB commands ([Inside Xcode and Android Studio (LLDB)](#inside-xcode-and-android-studio-lldb)).
- Anything inside the game engine.
