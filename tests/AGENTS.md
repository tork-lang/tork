# tests: agent instructions

Shared tests. Rule R2 is the law here.

## Rules for all work (docs/contributing.md)

- **R1. Never worse than the compared languages.** No benchmark of the companion benchmark suite (`https://github.com/tork-lang/tork-benchmarks`) may show Tork worse than a language it compares on any metric (time, memory, GC, compiler, loader, state, size). A change that makes any gated benchmark worse is not done. Performance is built in from the start; there is no "optimize later".
- **R2. Few, useful tests.** Every test must be able to catch a plausible, real bug. No tests for trivial code, no one-test-per-function, no snapshot tests. Extend an existing test before adding a file.
- **R3. The docs come first.** `docs/` describes Tork as it is built. A change to the language, the runtime, the C API or a tool is confirmed by the owner and written into the relevant `docs/` page before the code changes. Never treat an unconfirmed choice as decided.
- **R4. Original code only.** Nothing from another language's implementation is copied, translated, compiled or linked into Tork.
- **R5. Generated files go under the root `build/`.** Builds, tests and tools never write next to sources.

## Where tests go

| Folder | Contents |
|---|---|
| `conformance/` | one `.tork` script per language feature or library, covering behaviour and edge cases together (it checks itself with `assert`); `.cases` files for the front end and for code generation |
| `libtork/` | C unit tests only for tricky invariants: allocator, strings, tables, GC, coroutines, C API |
| `batteries/` | shared fixtures only; each battery keeps its own tests. `runner.tork` runs the conformance suite through the Testing battery; battery test files run with `tork test` |
| `toolchain/` | CLI tests: `modules/` (require), `package/` (a package run, tested, benchmarked and built, its bundle run by `bundle_host.c`, a host without the compiler), `repl.in` and `repl.out` (a scripted REPL session), `repl.json.in` and `repl.json.out` (the same for editors, `tork repl --json`), `fmt/` (input and expected output) and `samples.py` (the samples in docs/language/ are formatted), `lint/` (every rule, with `.torkrc` settings, and `lint.out`), `doc.md` (the package's documentation), `debug/` (a scripted debugger session), `dap.py` (the same program over the Debug Adapter Protocol, and `spin.tork` paused while it runs), `lsp.py` (the language server on `lsp/`), `harden.py` (release stripping, mangling, profiles, encryption and symbolication), and `contracts/` (erased and runtime contract checks); `lint/multiline.tork` is the one lint input left unformatted, as its rule needs |
| `fuzz/` | fuzzers for outside input: source text (with the language server's outline and folding) and bytecode |

Performance is measured by the companion benchmark suite (`https://github.com/tork-lang/tork-benchmarks`, R1), outside this repository. `make test` runs everything here (docs/contributing.md).

## Forbidden

- Copying or translating other languages' tests.
- Tests of trivial code, one test per opcode or function, snapshot tests of large outputs.
- Weakening or deleting a test or a gate to make a change pass.

Docs: docs/contributing.md.
