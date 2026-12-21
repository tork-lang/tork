# libtork: agent instructions

libtork is the drop-in core: runtime, standard library, `task` scheduler and compiler, in pure C99. It must be small, fast and portable.

## Rules for all work (docs/contributing.md)

- **R1. Never worse than the compared languages.** No benchmark of the companion benchmark suite (`https://github.com/tork-lang/tork-benchmarks`) may show Tork worse than a language it compares on any metric (time, memory, GC, compiler, loader, state, size). A change that makes any gated benchmark worse is not done. Performance is built in from the start; there is no "optimize later".
- **R2. Few, useful tests.** Every test must be able to catch a plausible, real bug. No tests for trivial code, no one-test-per-function, no snapshot tests. Extend an existing test before adding a file.
- **R3. The docs come first.** `docs/` describes Tork as it is built. A change to the language, the runtime, the C API or a tool is confirmed by the owner and written into the relevant `docs/` page before the code changes. Never treat an unconfirmed choice as decided.
- **R4. Original code only.** Nothing from another language's implementation is copied, translated, compiled or linked into Tork.
- **R5. Generated files go under the root `build/`.** Builds, tests and tools never write next to sources.

## Focus

- Implement exactly what docs/ describes: the semantics of docs/language/ and docs/library/, the design of docs/internals/, the API of docs/embedding/. Indexing is 1-based.
- Pure C99 and the C standard library only. Builds warning-free with `-std=c99 -Wall -Wextra -pedantic` on Clang; Tork is built and tested on macOS, but nothing may block other compilers and platforms.
- Must work fully under WebAssembly (wasm32): check every design against it (32-bit pointers, no executable memory, no threads, C features that compile well to wasm).
- All state lives in `tk_State` and the global state it points to.
- Size budgets (docs/internals/README.md): runtime plus standard library under 20K lines and 300 KB of arm64 code at `-O2`; a bare state with libraries under 48 KB of live heap.
- Naming: public `tk_` (runtime), `tkL_` (library helpers), `tkc_` (compiler); internal `tki_`. Layout in docs/contributing.md.
- Measure every change with the companion benchmark suite (`tork-lang/tork-benchmarks`) before calling it done.

## Forbidden

- Platform calls, threads, new I/O, or `printf`/`exit` in the core. Existing exceptions are standard `print` to stdout, the default task and finalizer error handlers to stderr, and `abort()` after an unprotected error if there is no panic callback or it returns. They do not authorize new output or system capabilities.
- Mutable global or static state.
- `src/vm` including headers from `src/lib` or `src/compiler`; `src/compiler` using anything but the public runtime API and `src/bytecode/tk_opcodes.h` (docs/contributing.md).
- Allocation without a memory category, or that bypasses `tk_mem.c` (the paged allocator for objects and for small non-GC blocks, the accounted host path for larger blocks; docs/internals/values.md).
- C recursion for Tork-to-Tork calls.
- Compiler extensions without an `#ifdef` and a portable fallback.
- Benchmark-specific fast paths or instruction fusions that only help one workload.

Docs: docs/internals/, docs/language/, docs/library/, docs/embedding/.
