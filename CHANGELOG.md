# Changelog

All notable changes to Tork are recorded here, newest first. Each entry
describes what changed for someone writing Tork code, embedding `libtork` or
using the `tork` command. The documentation in `docs/` is the specification;
entries link to it.

## 0.3.0

Ahead-of-time native compilation (`tork build --aot`), value-type `struct`s,
allocation visibility, multi-target cross-compilation, hybrid hot reload, and
upgraded coding-agent skills.

### Ahead-of-time compiler (`tork build --aot` / `tork2c`)

- **Pluggable AOT architecture** ([AOT compilation](docs/toolchain/aot.md)):
  `--aot` serves as the umbrella ahead-of-time mode backed by the default
  `tork2c` portable ISO C99 backend (`--backend c` / `--backend tork2c`,
  `toolchain/aot/backends/tork2c/` + shared `toolchain/aot/` & `libtork_aot.a`).
- **Whole-program C compiler support (`--cc ftlc`)**: select the platform C99
  compiler (`--cc cc`, default) or `--cc ftlc` for whole-program native
  executables, with automatic probing in `tork doctor`.
- **Automatic specialization with zero AOT-only annotations**:
  - Dual-ABI gradual typing (`pN_fast` unboxed C99 fast paths + `pN_boxed` VM
    fallback) for `Double`, `Int`, `Bool`, `Vector`, and `struct` values.
  - Flat closed `class` lowering with direct typed C field slots.
  - Contiguous packed arrays (`[Double]`, `[Int]`, `[String]`, `[MyStruct]`,
    and synthesized homogeneous record arrays) with specialized in-place
    `.sort(by:)`.
  - Compile-time `String(format:)` lowering, loop `StrBuf` string-builder
    coalescing, specialized local `NumMap`/`StrMap` hash tables, guarded 53-bit
    integer loop accumulators, direct `<math.h>` lowering, and automatic
    interrupt-poll elision for finite numeric `for` loops.
  - Recursion on whole numbers runs on checked integers.
  - Error messages and `Debug.traceback` have the same `file:line` as in the VM.
  - A function that waits in a call (`Coroutine.yield`, `await`) keeps its
    unboxed locals, however deep the call.
  - `.hybrid` programs get their arguments and sleep without using the CPU;
    libraries and C projects with `.hybrid` targets define
    `tork_product_desc()`, in release builds too.
  - Typed arrays, specialized hash tables and string builders count towards
    `heap_limit`, like every other allocation.
  - Exported C functions are named `tork_<mod>_<func>`; they were `tork_<func>`.
  - A C `int` in `--extern-header` is a number unless `types.tork` declares it.
  - A read past the end of a packed array gives nil where the code tests it.
  - `@forbid(Alloc)` rejects appends by index, also in functions it calls.
  - Packed arrays may grow while a loop or a path uses them, and a store far
    past the end is an error instead of a crash.
  - Direct C99 host bindings via `--extern-header <host.h>` (standard C
    `snake_case` -> `Module.camelCase` auto-discovery plus optional `TORK_HOST`
    / `TORK_HOST_GLOBAL` macros) and C/C++/Swift/Rust FFI header emission via
    `--emit-header <file.h>`.
- **Multi-target cross-compilation, kits, shard caching & hybrid host**
  ([Deployment](docs/embedding/deployment.md)):
  - 15 canonical target profiles (`tork targets`) spanning macOS universal,
    iOS XCFramework, Android multi-ABI, Linux, WebAssembly (`emcc`), and
    zero-POSIX `portable-c99` projects for consoles/engines. The two Windows
    targets are listed but cannot be built yet.
  - Fixed wrong results in typed functions: the value of a `Math` call such as
    `let side = Math.floor(root)` could be dropped when its register had held
    something else before.
  - Fixed sandboxed AOT code that dropped the result of a `Math` call used as
    another call's last argument, as in `String.format("%.3f", Math.sqrt(x))`.
  - An installed `tork` builds AOT programs with only a C compiler: it carries
    the runtime's sources and unpacks them to `$TORK_HOME/src` on first use.
  - Flags that only affect AOT builds, such as `--release`, are an error
    without `--aot`.
  - `tork doctor`, `tork kit build|list|clean`, and automatic header-hashed
    shard caching under `.build/aot-cache` (`tork cache clean`).
  - Standard pure-C99 hybrid host (`hosts/torkhost/include/tork_host.h`) with
    transactional `.hybrid` VM hot reload alongside AOT core modules and a
    dev-mode per-frame GC profiler (`tkh_FrameProfiler`).

### Language, static analysis & allocation visibility

- **Value-type `struct`s** ([Types](docs/language/types.md)): fixed-layout
  scalar/nested-`struct` value types with automatic memberwise initializers,
  stack allocation in AOT, and contiguous packed `[MyStruct]` arrays.
  - A struct is copied whenever it gets a new home, whether or not its type is
    known, the same in the VM and AOT; a path (`bullets[i].x += 1`) changes the
    original.
  - `let` structs, parameters and `for` variables are constant (`E1183`), and
    methods that change `self` are marked `mutating` (`E1184`, `E1185`), also in
    a `protocol`. In one, `self = value` replaces every property.
  - `==` compares properties, and a struct cannot be a table key or gain
    properties.
  - A property's default may be any expression, in AOT too.
- **Fixed: a failed `try? f()` whose result is dropped wrote past the stack.**
  Version 0.2.0 has this bug too.
- **Fixed: `tork check` crashed** on a type with an `init` and a static property
  of its own type, such as `static let shared = Player("Ada")`.
- **Fixed: a syntax error in a file with a long path lost the file's name.** The
  path was cut after 63 characters; it is now whole, so editors can open it.
- **Four-layer allocation & copy visibility**:
  - `tork lsp` emits `"struct"` semantic tokens, `SymbolKind.Struct`, byte-size
    hover (flagging `> 64 B` structs and scalar-only classes), and inferred
    `Alloc` status.
  - Opt-in lint rule `AllocInLoop` (`W1032`) flags heap allocations inside
    loops (excluding `struct`s).
  - `tork build --aot --report=alloc` reports surviving loop heap allocations,
    boxed `struct` escapes with exact escape sites, and large (`> 64 B`)
    `struct` copies in loops.
  - `@forbid(Alloc)` enforced statically by `tork check` and as a hard
    post-specialization zero-GC gate in `tork build --aot`.
- **TIR inspection**: `tork disasm --tir [--no-specialize] [--extern-header h]`
  prints specialized TIR for any `.tork` module.

### Coding-agent skill & examples

- **New `examples/embed-game-engine`**: 12,000 cubes ask a Tork `place(i, n, t)`
  where to go, every frame. Edit the script while it runs, switch six shapes to
  native code, and build it for SDL3, for the web or without a window.
- **Upgraded `skills/tork/`**: scannable "Write This, Not That" reference,
  complete stdlib/batteries signature sheet, dedicated `language.md`,
  `errors.md` (`E1001`–`E1185`, `W1001`–`W1032`), `traps.md`, and refreshed
  `aot-and-performance.md`, backed by 10 runnable examples + a minimal
  `cli_pkg` verified automatically in `make test` (`tests/toolchain/skill_examples.py`).

## 0.2.0

First standalone release of Tork at [github.com/tork-lang/tork](https://github.com/tork-lang/tork)
and [tork-lang.org](https://tork-lang.org), focused on the core language,
`libtork`, optional batteries, and the `tork` toolchain (with the website,
VS Code extension, and benchmark suite split into companion repositories).

### Core language and runtime (`libtork`)

- **Pure-C99 core and amalgamation** ([Embedding](docs/embedding/README.md)):
  self-contained VM, incremental generational GC, interned strings, hybrid
  array/hash tables, closures, coroutines, cooperative `Task` scheduler,
  sandbox (`tk_sandbox`, `tk_sandboxthread`, `heap_limit`, interrupts), and
  compiler, deliverable as `libtork/` or the two-file `tork.c` + `tork.h`
  amalgamation (`make dist`).
- **Zero-cost Swift-inspired syntax** ([Language](docs/language/README.md)):
  classes, enums with associated values, `switch`, optionals, string
  interpolation, labeled arguments, `throws`/`try`/`catch`, and `async`/`await`
  compiled directly to tables, closures, and calls.
- **Release bytecode hardening** ([Building](docs/toolchain/build.md#release-hardening),
  [Bytecode file format](docs/internals/bytecode-format.md)):
  `tork build` supports `--strip`, `--symbol-map` / `tork symbolicate`,
  whole-program `--mangle[=safe|strict]` with `--keep-symbols`, per-build
  VM diversification (`--profile <seed|auto>` + `--profile-out <header>` /
  `TORK_PROFILE_HEADER`), and ChaCha20 encryption at rest (`--encrypt`,
  `tk_Config.bytecode_key`).

### Standard library and batteries

- **Standard library** ([Standard library](docs/library/README.md)):
  core builtins, `Int`, `Double`, `String`, `Buffer`, `Vector`, `Bit32`,
  `Table`, `OS`, `Coroutine`, `Task`, and `Debug`, annotated with global
  capability effects (`Console`, `Clock`, `DynamicLoad`, `Debug`, `Task`,
  `Coroutine`) and `@pure`/`@bounded`/`@nothrow`/`@requires`/`@ensures`.
- **Eight optional batteries** ([Batteries](docs/batteries/README.md)):
  - `Math` ([docs/batteries/math.md](docs/batteries/math.md))
  - `Concurrency` ([docs/batteries/concurrency.md](docs/batteries/concurrency.md))
  - `Foundation` ([docs/batteries/foundation.md](docs/batteries/foundation.md))
  - `IO` — async-first file, stream, and binary I/O with a pluggable host/WASM
    driver (`tork_IODriver`) and `IORead`/`IOWrite` effects ([docs/batteries/io.md](docs/batteries/io.md))
  - `System` — processes, pipes, environment, command line ([docs/batteries/system.md](docs/batteries/system.md))
  - `Testing` — test runner, expectations, fixtures, benchmarks ([docs/batteries/testing.md](docs/batteries/testing.md))
  - `Logging` ([docs/batteries/logging.md](docs/batteries/logging.md))
  - `Inspect` ([docs/batteries/inspect.md](docs/batteries/inspect.md))

### Static safety, effects, contracts, and toolchain

- **Attributes, effects, and erased contracts**
  ([Attributes, effects and contracts](docs/language/attributes-effects-contracts.md),
  [Type checker](docs/toolchain/check.md)):
  `@pure`, `@nothrow`, `@bounded`, host-declared `effect`/`@effect`/`@forbid`
  tags (`--effects=strict`), and erased `@requires`/`@ensures` contracts with
  opt-in runtime checks (`--check-contracts` / `tkc_Options.check_contracts`).
- **Complete `tork` toolchain** ([Toolchain](docs/toolchain/README.md)):
  `run`, `repl` (including `--json`), `build`, `symbolicate`, `test`, `bench`,
  `disasm`, `new`, `fmt`, `lint`, `check` (`--json`, `--explain`, `--verify`,
  `--stdio`, `--schema`), `lsp`, `doc`, and `debug` (`--dap`).
- **Bundled coding-agent skill**: `skills/tork/SKILL.md` and references,
  validated by `tests/toolchain/lint_repo.py`.

### Platforms, CI, and releases

- **Cross-platform CI and releases**: builds and tests on macOS (arm64, x64
  cross), Linux (x64, arm64), and Windows (x64 MSVC) via GitHub Actions;
  publishes prebuilt CLI archives, `SHA256SUMS.txt`, and the `libtork`
  amalgamation with `scripts/install.sh` and `scripts/install.ps1`.
