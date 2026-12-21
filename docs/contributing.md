# Contributing

How Tork is built, tested and measured, and the rules every change follows.

## Rules

1. **Never worse than the compared languages.** Tork is small, fast and
   economical. No benchmark of the benchmark suite may show Tork worse than a
   language it compares on any metric (time, memory, GC, compiler, loader,
   state, size); see [Performance](#performance). Performance is built in
   from the start: there is no "optimize later".
2. **Few, useful tests.** Every test must be able to catch a plausible, real
   bug. No tests of trivial functions, getters or private helpers, no
   one-test-per-opcode or per-function, no snapshot tests of large outputs.
   Extend an existing conformance script before adding a file.
3. **The docs come first.** These pages describe Tork as it is built. A
   change to the language, the runtime, the C API or a tool is agreed with
   the project owner and written into the relevant page before the code
   changes. Git history keeps the reasons.
4. **Original code only.** Tork is written from zero. No other
   implementation's source, identifiers, comments, opcode sets, encodings,
   file formats or constant tables are copied or translated, and none is
   compiled or linked into Tork.
5. **Generated files go under `build/`.** Builds, tests, benchmarks and tools
   write only under the root `build/` folder (`build/make/<layer>`,
   `build/cmake`, `build/dist`, `build/bench`, ...). Deleting `build/`
   removes all of it.

The core is pure C99 with the C standard library only: no platform calls,
threads, new I/O, mutable static state, or compiler extension without an
`#ifdef` and a portable fallback. The existing output exceptions are the
standard `print` function, which writes to stdout, and the default task and
finalizer error handlers, which write to stderr. An unprotected error calls
the host's panic callback if present and calls `abort()` if there is no
callback or it returns.
These exceptions do not grant filesystem, process, environment-variable or
network APIs. The core must work fully under WebAssembly (wasm32): 32-bit
pointers, no executable memory, no threads. Protected errors use
`setjmp`/`longjmp`, which wasm builds compile to WebAssembly exception handling.

## Platforms

Tork is built and tested in GitHub Actions CI on **macOS** (arm64 and x64
cross-compile with Clang), **Linux** (x64, arm64 with GCC), and **Windows**
(x64 with MSVC). Every part builds warning-free with
`-std=c99 -Wall -Wextra -pedantic -Werror` (and `/W4 /WX` on MSVC). The core
stays portable C99 and runs under WebAssembly (wasm32), exercised by the
Playground at [tork-lang.org](https://tork-lang.org).

## Building

```
make                                  # every layer, output in build/make/
cmake -S . -B build/cmake && cmake --build build/cmake
make dist                             # the amalgamation: build/dist/tork.c and tork.h
```

## Testing

```
make test                             # everything below
make fuzz                             # fuzz the compiler front end
```

`make test` runs, under AddressSanitizer and UBSan:

- the C unit tests (`tests/libtork`): the allocator, strings, tables, the
  collector, coroutines and the C API;
- checker discovery/JSONL and completed-result fault tests
  (`tests/toolchain/check.py`, `check_session.c`), including cache edits,
  configuration, cancellation, resource limits and transport failure;
- the conformance suite (`tests/conformance`): one `.tork` script per
  language feature or library, at both optimization levels and in both GC
  stress modes; and again through the Testing battery;
- the `tork` command's tests (`tests/toolchain`): a package run, tested,
  benchmarked and built, its bundle in a host without the compiler, a
  scripted REPL session, the formatter, linter, checker, doc and debugger
  sets;
- the batteries' tests, through `tork test`;
- every configuration of the amalgamation, each checked to build and to
  shrink when a part is left out;
- the examples (`make examples`).

## Website and companion repositories

The website and WebAssembly Playground live at [tork-lang.org](https://tork-lang.org)
in the companion repository [tork-lang/tork.github.io](https://github.com/tork-lang/tork.github.io).
The VS Code extension lives in [tork-lang/tork-vscode](https://github.com/tork-lang/tork-vscode).

## Performance

The companion benchmark suite,
[tork-lang/tork-benchmarks](https://github.com/tork-lang/tork-benchmarks),
measures Tork against other languages on workloads that each run for at least
100 ms (fib, loops, method calls, object allocation, arrays, maps, strings,
binary-trees, n-body, spectral-norm, fannkuch, JSON, coroutines, tasks, the
batteries) and on the C round trip, the front end, the type checker and the
language server. Each metric is the median of at least 15 runs with its
run-to-run noise; a change that makes any gated metric worse than a compared
language beyond the noise fails. The suite stands on its own: it finds Tork
through `TORK_ROOT`, and nothing in Tork reads from it.

A change must also preserve or improve Tork's own performance against the
previous revision. Keep equivalent programs and build settings, alternate
the old and new measurements, and apply the same sample counts and noise
rules. Deterministic footprint increases are regressions. Passing against
Luau does not replace this comparison, and diagnostic improvements do not
replace the official gates.

## Repository layout

```
tork/
├── README.md
├── LICENSE, NOTICE             Apache License 2.0
├── AGENTS.md                   agent rules for the whole repository
├── CMakeLists.txt, Makefile    build everything; each layer also builds alone
│
├── libtork/                    the drop-in core (pure C99)
│   ├── include/                tork.h, tork_lib.h, tork_compile.h, torkconf.h
│   └── src/
│       ├── bytecode/           tk_opcodes.h: the instruction set, shared by vm and compiler
│       ├── vm/                 runtime: values, allocator, GC, strings, tables, interpreter, calls, loader, C API (tk_*)
│       ├── lib/                standard library and the task scheduler (tklib_*)
│       └── compiler/           lexer, parser, resolver, code generator, writer (tkc_*)
│           └── tools/          formatter, linter, checker, doc generator (tkt_*), built into tork only
│
├── batteries/                  optional libraries, one folder each
│   ├── io/  system/  testing/  foundation/  math/  concurrency/  logging/  inspect/
│   └── tools/                  embeds each battery's Tork sources as bytecode
│
├── toolchain/                  the tork command
│   ├── cli/                    run, build, test, bench, disasm, require
│   ├── repl/  fmt/  lint/  doc/  debug/  check/  lsp/  package/
│
├── tests/
│   ├── conformance/            one .tork file per language feature or library
│   ├── libtork/                C unit tests
│   ├── batteries/              shared fixtures (each battery keeps its own tests)
│   ├── toolchain/              CLI, REPL, build and formatter tests
│   └── fuzz/                   compiler front-end fuzzer
│
├── examples/                   embed-c, embed-game, embed-game-engine, cli-tool
├── skills/tork/                bundled coding-agent skill
├── scripts/                    CLI installer scripts (install.sh, install.ps1)
├── docs/                       this documentation
└── build/                      every generated file (untracked)
```

### Dependency rules

| Folder | May depend on | Must not depend on |
|---|---|---|
| `libtork/src/bytecode` | nothing (definitions only) | anything else |
| `libtork/src/vm` | the C standard library, `bytecode` | anything else |
| `libtork/src/lib` | `vm` through internal headers | the compiler |
| `libtork/src/compiler` | the public runtime API (to report errors as values), `bytecode` | `vm`, `lib`, batteries, toolchain |
| `batteries/*` | libtork's public headers only | runtime internals, other batteries unless declared, toolchain |
| `toolchain/*` | libtork, batteries | external repos |

These rules are checked by the build: each layer compiles on its own with only
the include paths it is allowed.

### Build products

| Product | Built from |
|---|---|
| `libtork.a` | `libtork/` |
| `build/dist/tork.c`, `build/dist/tork.h` | `libtork/` amalgamation |
| `libtork_<battery>.a` | each battery's `native/` code plus its Tork sources compiled to embedded bytecode |
| `tork` | `toolchain/` statically linked with libtork and all batteries |
