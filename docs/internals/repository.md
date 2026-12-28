# The repository

What the core may use, where it runs, how it is tested, and how the source is laid
out. The [README](../../README.md#build-and-run) says how to build it.

## Core constraints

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

## Testing

```
make test                             # everything in the list below
make test-aot                         # the ahead-of-time compiler against the VM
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
├── hosts/
│   └── torkhost/               host library that combines AOT modules and reloadable VM modules
│
├── toolchain/                  the tork command
│   ├── cli/                    run, build, test, bench, disasm, require
│   ├── repl/  fmt/  lint/  doc/  debug/  check/  lsp/  package/
│   ├── aot/                    ahead-of-time compiler: typed IR, backends/, runtime/
│   └── target/                 target profiles, kits and packaging
│
├── tests/
│   ├── conformance/            one .tork file per language feature or library
│   ├── libtork/                C unit tests
│   ├── batteries/              shared fixtures (each battery keeps its own tests)
│   ├── toolchain/              CLI, REPL, build and formatter tests
│   └── fuzz/                   compiler front-end fuzzer
│
├── examples/                   embed-c, embed-game, embed-game-engine, embed-gear-swarm, embed-obby, cli-tool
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
