# toolchain: agent instructions

The toolchain is the `tork` command and its tools (docs/toolchain/), built on libtork and the batteries.

## Rules for all work (docs/contributing.md)

- **R1. Never worse than the compared languages.** No benchmark of the companion benchmark suite (`https://github.com/tork-lang/tork-benchmarks`) may show Tork worse than a language it compares on any metric (time, memory, GC, compiler, loader, state, size). A change that makes any gated benchmark worse is not done. Performance is built in from the start; there is no "optimize later".
- **R2. Few, useful tests.** Every test must be able to catch a plausible, real bug. No tests for trivial code, no one-test-per-function, no snapshot tests. Extend an existing test before adding a file.
- **R3. The docs come first.** `docs/` describes Tork as it is built. A change to the language, the runtime, the C API or a tool is confirmed by the owner and written into the relevant `docs/` page before the code changes. Never treat an unconfirmed choice as decided.
- **R4. Original code only.** Nothing from another language's implementation is copied, translated, compiled or linked into Tork.
- **R5. Generated files go under the root `build/`.** Builds, tests and tools never write next to sources.

## Focus

- Commands and behaviour exactly as in docs/toolchain/. Ahead-Of-Time compilation lives under `aot/` (shared TIR pipeline + `AotBackend` registry + `runtime/`) with backends under `aot/backends/` (currently `tork2c` for `--backend=c`).
- One lexer and parser, the one in `libtork/src/compiler`. The formatter, linter, checker, doc generator and LSP all use it; the formatter, linter, doc generator, type checker and language server through `libtork/src/compiler/tools/` (`tkt_tools.h`), which is built into this command only.
- Tools start fast and use little memory. `tork run` and the REPL are never slower than a compared language's command at the same task (R1).
- Portable C99 per tool folder; platform code (terminal, files, processes) stays in clearly named platform files.
- Lint rules come only from `.torkrc`. The manifest is `Package.tork`, run in a sandbox with no batteries.

## Forbidden

- Reaching into runtime internals; use libtork's public API.
- A second parser, tokenizer or grammar of any kind.
- External dependencies (line-editing libraries, JSON libraries, and so on).
- Language behaviour that differs from docs/language/.

Docs: docs/toolchain/, docs/language/.
