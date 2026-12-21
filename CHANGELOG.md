# Changelog

All notable changes to Tork are recorded here, newest first. Each entry
describes what changed for someone writing Tork code, embedding `libtork` or
using the `tork` command. The documentation in `docs/` is the specification;
entries link to it.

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
