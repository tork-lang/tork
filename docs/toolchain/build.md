# Bytecode

`tork build` compiles ahead of time: a single file to bytecode, or a package
to one bundle per product.

## Single files

`tork build --bytecode file.tork` writes the chunk `tk_load` takes, compiled
at optimization level 1 (or `-O level`) and named `@file.tork`. A host runs it
as it runs any chunk. It can import only what the host's `require` provides.

## Bundles

In a package, `tork build` writes `.build/<product>.tkb` for each product. A
bundle holds:

- every source file the product can reach (its targets and their dependency
  targets), compiled, under its path from the package root
  (`Sources/GreetCore/greeting.tork`);
- each library target's name and the files it merges;
- the root `.torkrc` aliases, as paths from the package root;
- the entry: an executable product's `main.tork`, or the library a library
  product names first.

Its format, with every integer a little-endian `u32` and every string a
`u32` length and its bytes:

```
"TKBN" version:u8 count:u32 record...       the entry record first
record: 'f' path:string size:u32 chunk[size]       a compiled file
        'F' id:string size:u32 chunk[size]         a stripped compiled file (opaque module id, no .tork suffix)
        'l' name:string n:u32 path:string × n      a library target
        'a' name:string path:string                an alias
        'e' kind:u8 name:string                    the entry: kind 'f' (a file), 'F' (a stripped file) or 'l' (a library)
```

In a stripped bundle (`--strip`), static relative (`./`, `../`), alias (`@alias/...`),
and internal library imports are resolved at build time to opaque module IDs
(`m0`, `m1`, ...), `'f'` records become `'F'` records (whose chunk names are
`"=m0"`, `"=m1"`, ...), and `'a'` alias records are omitted.

In a profiled/encrypted bundle (`--profile`, `--encrypt`), the 4-byte `"TKBN"`
magic is replaced by the profile's bundle magic, and version `2` adds a flags
byte (`0x01` encrypted, `0x02` profiled), optional 1-byte profile fingerprint,
and optional 12-byte ChaCha20 nonce protecting record headers and module IDs while
keeping individual chunks encrypted until lazily loaded.

## Loading a bundle

```c
int tkL_loadbundle(tk_State *L, const char *data, size_t size);
void tkL_openrequire(tk_State *L);
```

- `tkL_loadbundle` registers each file as a module named by its path without
  `.tork` and each library target by its name (`tkL_registermodule`), adds
  the aliases to the registry, and pushes the entry function: the main
  chunk, or for a library product a function returning the library's
  module. It returns `TK_OK`, or an error status with the message pushed, as
  `tk_load` does. Nothing is compiled; a host built with `TORK_NO_COMPILER`
  loads bundles.
- `tkL_openrequire` sets the global `require` to require-by-string over
  registered modules ([import and require](../language/modules.md#import-and-require)): a `./` or `../` path is resolved
  against the requiring chunk's name and found as `path` or `path/init`, an
  `@alias` path through the bundle's aliases, and any other path is a module
  name. It reads no files. A file module that declares public names gives a
  cyclic importer a locked placeholder, as the `tork` command's
  `require` does. The `tork` command uses this `require` for packages and its
  file-reading one for single files.
- A bundle loads in any host linked with the libtork of the same release:
  the chunks carry the bytecode version, which `tk_load` checks.

## C arrays

`--c-array` writes `.build/<product>.c` (or `file.c` for a single file):

```c
const unsigned char tork_<name>[] = { 0x54, 0x4b, ... };
const size_t tork_<name>_size = sizeof tork_<name>;
```

where `<name>` is the product or file name with each character other than a
letter or digit replaced by `_`.

## Release hardening

`tork build` accepts optional release-hardening flags for shipping bytecode to
players without AOT compilation:

| Flag | Effect |
|---|---|
| `--strip` | omits prototype names (keeping `TK_PF_NAMED` label lists), line tables, local/upvalue debug info, and bundle source paths; rewrites static package imports to opaque IDs (`m0`, `m1`, ...); stripped runtime errors report `<chunk>#<bcid>+<pc>` |
| `--symbol-map <file>` | writes an off-device symbol map (module IDs, prototype names, `pc -> line` tables, and mangled-name mappings) for crash symbolication |
| `--profile <seed\|auto>` | diversifies opcodes, constant tags, builtin IDs, `word 0` bit-lanes, and chunk/bundle magic bytes deterministically from a 64-bit hex seed (or a fresh random seed with `auto`) |
| `--profile-out <header>` | writes the matching pure-C99 `TORK_PROFILE_HEADER` file for building the host's `libtork` (default `.build/<product>_profile.h`) |
| `--encrypt` | encrypts entire chunk bodies (strings, constant pools, prototypes, code words, call labels) and bundle container metadata at rest with ChaCha20 (requires `--profile`) |
| `--mangle[=safe\|strict]` | runs whole-program checker analysis (`tkt_check`) to mangle internal classes, properties, methods, enum cases, module exports, and argument labels across the bundle; `safe` (default) pins members reachable across `Any` boundaries, `strict` fails on unpinned dynamic boundaries |
| `--keep-symbols <file>` | allowlist of symbol or `Type.member` names (one per line, `#` comments) that `--mangle` preserves for engine/host interop or serialization |

A host built for a profile defines `-DTORK_PROFILE_HEADER="path/to/profile.h"`
when compiling `libtork` (including the bootstrap `embed` tool or
`amalgamate.py --profile`).

### Symbolicating stripped traces

`tork symbolicate <map> [trace-file]` reads crash text from `trace-file` (or
stdin) and replaces stripped `<chunk>#<bcid>+<pc>` frames and mangled names
using the off-device `.map` file.

## Ahead-of-time compilation (`--aot`)

See [aot.md](aot.md) for the complete AOT guide (backend architecture,
automatic specialization, `struct` packed arrays, `@forbid(Alloc)` zero-GC
budgets, `--extern-header` automatic C host bindings, `--emit-header`,
multi-target kits, and hybrid hot reload).

`tork build --aot` is the umbrella Ahead-Of-Time compilation mode. It lowers a
single `.tork` file or a package's products through the shared `TIR` pipeline
and dispatches to the selected backend (default `--backend=c` / `tork2c`, the
portable ISO C99 backend linking against `libtork`, `libtork_aot`, and the
batteries):

```sh
tork build --aot [--backend=c] file.tork [-o out]
tork build --aot --cc=ftlc file.tork [-o out]
tork build --aot --emit-c build/out file.tork
tork build --aot --keep-c [file.tork] [-o out]
```

| Flag | Effect |
|---|---|
| `--aot` | enables Ahead-Of-Time compilation through `TIR` using the selected backend (default: `c` / `tork2c`) |
| `--backend <name>` | selects the AOT codegen backend (`c` / `tork2c` default; pluggable for future backends) |
| `--cc <cc\|ftlc\|path>` | with `--backend=c`, selects the host C compiler (`cc`, `ftlc` whole-program mode for standalone executables, or an explicit path; overrides `$TORK_AOT_CC` / `$CC`) |
| `--emit-c <dir>` | writes generated C99 module files (`mod_*.c`), cross-module leaf header (`tork_inlines.h` for packages), entry harness (`tork_aot_main.c`), and `tork_aot.h` into `<dir>` without invoking a C compiler |
| `--keep-c` | retains the intermediate generated C99 directory alongside the linked binary |
| `--interrupts=on\|off` | controls loop-back-edge interrupt polling (`on` by default, automatically elided in statically bounded `for` loops; `off` omits all loop interrupt checks for trusted game/release builds) |
| `--no-specialize` | disables type/effect unboxing and direct-call specialization, emitting uniform boxed `tk_Value` code |
| `--report=alloc` | prints `note[aot]` remarks for surviving heap allocations inside loops, escaped/boxed `struct` values (with exact escape line and reason), and large (`> 64 B`) `struct` copies inside loops |
| `--extern-header <path>` | `#include`s a C host header and automatically lowers matching standard C `snake_case` prototypes (`arena_set_wave(...)` → `Arena.setWave`, top-level `add_fast(...)` → `addFast`, or `TORK_HOST(Mod, member)` / `TORK_HOST_GLOBAL(member)`) to direct zero-marshal C99 calls (auto-detecting leading `tk_State *L` with zero Tork annotations) |
| `--kind exe\|lib\|shared\|xcframework\|web\|c-project` | selects output kind: executable (`exe`, default), static library (`lib`), shared library (`shared`), Apple XCFramework (`xcframework`), Emscripten WebAssembly (`web`), or zero-POSIX portable C99 project (`c-project`) |
| `--target <id>` | selects a target profile (`macos-arm64`, `macos-x64`, `macos`, `ios-arm64`, `iossim-arm64`, `ios`, `android-arm64`, `android-x64`, `android`, `linux-x64`, `linux-arm64`, `windows-x64`, `windows-arm64`, `web-wasm32`, `portable-c99`; defaults to the host target) |
| `--debug` / `--release` | selects dev (`--debug`, default; preserves `mode: .hybrid` VM modules) or locked ship (`--release`; compiles all targets to C99, links the `TORK_NO_COMPILER` kit, embeds zero `.tkb` bytecode, and omits `loadString`) |
| `--modding` | with `--release`, links the modding kit so sandboxed `loadString` remains available for user mods |
| `--emit-header <file.h>` | generates a self-contained C99/C11 host header with `typedef struct` layouts (`_Static_assert`-checked) for `public struct` types and direct typed C entrypoints for `public func`s |
| `--shards=auto\|<N>` | controls multi-module C99 shard partitioning (`auto`: 1 shard per module in dev, weighted up to `min(cores, 16)` in `-O 2`) |
| `--no-cache` | bypasses the content-addressed SHA-256 object cache under `.build/aot-cache/` |

`tork build --aot` caches compiled shard `.o` files under `.build/aot-cache/`
keyed on a SHA-256 digest of the target, configuration, compiler version, flags,
emitted shard C, and headers, compiling only cache misses in parallel. Run
`tork cache clean` to remove `.build/aot-cache/`.

`--aot` honors `-O 0|1|2` and `--strip`, and rejects bytecode-only flags
(`--c-array`, `--profile`, `--encrypt`). When linking locally, `tork` resolves
the static libraries from `$TORK_LIB_DIR`, the `tork` binary's build directory,
or a target kit under `$TORK_HOME/kits/`, which it builds when missing
([Where the runtime comes from](aot.md#where-the-runtime-comes-from)).

Flags that only affect AOT builds (`--release`, `--modding`, `--kind`, `--cc`,
`--backend`, `--extern-header`, `--no-specialize`, `--interrupts`, `--shards`,
`--no-cache`, `--keep-c`) are an error without `--aot`.

### Multi-target toolchains and kits

```sh
tork targets [--json]
tork doctor [--json] [--write]
tork kit build <target> [--debug|--release|--modding]
tork kit list [--json]
tork kit clean
```

- `tork targets` lists all supported target profiles, their supported `--kind`
  outputs, and the host default.
- `tork doctor` probes installed C99/SDK toolchains (Apple Clang/Xcode SDKs,
  Emscripten `emcc`, Android NDK, host `cc`/`ar`) and with `--write` persists
  `$TORK_HOME/toolchains.json`.
- `tork kit build` compiles `libtork` (with `-DTORK_NO_COMPILER` for
  `--release`), `libtork_aot.a`, `libtorkhost.a`, and the batteries for a
  target into a content-addressed kit under
  `$TORK_HOME/kits/<version>/<target>/<config>-<hash>/`.
- `--target portable-c99 --kind c-project` emits a self-contained, zero-POSIX
  C99 directory (`src/`, `include/`, `CMakeLists.txt`, `sources.json`) ready to
  drop into console SDKs (Switch, PS5, Xbox), Unreal, Godot, or custom C/C++
  build systems.
