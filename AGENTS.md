# Tork: agent instructions

Tork is a small, fast, embeddable, dynamically typed language with a Swift-like syntax, built on tables, metatables, closures and coroutines, with its own core written from zero in pure C99. The documentation is in `docs/`, and it describes Tork as it is built.

## Repository map

| Folder | What it is | Instructions |
|---|---|---|
| `libtork/` | the drop-in core: runtime, standard library, `task`, compiler | `libtork/AGENTS.md` |
| `batteries/` | optional libraries (Foundation, IO, System, Math, Concurrency, Testing, Logging, Inspect) | `batteries/AGENTS.md` |
| `toolchain/` | the `tork` command and its tools | `toolchain/AGENTS.md` |
| `tests/` | conformance, unit, toolchain and fuzz suites | `tests/AGENTS.md` |
| `examples/` | small complete programs and hosts | `examples/AGENTS.md` |
| `skills/` | repository-bundled coding-agent skill (`skills/tork/SKILL.md`) | — |
| `scripts/` | cross-platform CLI installer scripts (`install.sh`, `install.ps1`) | — |
| `docs/` | the documentation: language, library, embedding, toolchain, batteries, internals, contributing | — |
| `build/` | every generated file (not tracked) | — |

Companion repositories live outside this repo: benchmarks (`https://github.com/tork-lang/tork-benchmarks`), VS Code extension (`https://github.com/tork-lang/tork-vscode`), and website/Playground (`https://tork-lang.org`, `https://github.com/tork-lang/tork.github.io`).

Read the AGENTS.md of the folder you work in before changing it.

## Rules (docs/contributing.md)

- **R1. Never worse than the compared languages.** No benchmark of the companion benchmark suite (`https://github.com/tork-lang/tork-benchmarks`) may show Tork worse than a language it compares on any metric (time, memory, GC, compiler, loader, state, size). Performance is built in from the start.
- **R2. Few, useful tests.** Every test must be able to catch a plausible, real bug. No tests for trivial code.
- **R3. The docs come first.** `docs/` describes Tork as it is built. Work that needs to differ from it stops and asks the owner. Only the owner confirms a design choice; write it into the relevant `docs/` page before changing code, and never present an unconfirmed choice as decided.
- **R4. Original code only.** Nothing from another language's implementation is copied, translated, compiled or linked into Tork.
- **R5. Generated files go under `build/`.** Builds, tests and tools write only under the root `build/` folder (`build/make/<layer>`, `build/cmake`, `build/dist`, ...). Nothing generated is written next to sources. `make clean` (or deleting `build/`) removes all of it.

Keep every change under `libtork/` surgical: make only the edits required by
the agreed task, without unrelated refactoring or reorganization. Preserve
core internals unless there is no other way to fulfill the agreed contract.

## Building

```
make                                  # every layer, output in build/make/
cmake -S . -B build/cmake && cmake --build build/cmake
make test                             # unit tests (AddressSanitizer, UBSan), in build/make/tests/, the tork command's tests (a package, a bundle in a host without the compiler, a scripted REPL session, the formatter (and `tork fmt --check` of every Tork file), linter (and the lint gate of Tork's own code and agent skill snippets), checker, doc and debugger sets, and `tork check` of the conformance suite and the batteries), the batteries' tests through `tork test`, the conformance suite through Testing, every configuration of the amalgamation, and the examples (`make examples`)
make dist                             # the amalgamation: build/dist/tork.c and tork.h
build/make/toolchain/tork run file.tork
build/make/toolchain/tork             # the REPL; `tork new`, `tork test`, `tork bench`, `tork build`, `tork disasm`: docs/toolchain/
build/make/toolchain/tork fmt | lint | doc | debug   # developer tools: docs/toolchain/
make fuzz                             # fuzz the compiler front end (FUZZ_RUNS=n)
```
