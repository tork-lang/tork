# batteries: agent instructions

Batteries are optional libraries (docs/batteries/README.md): Math, Concurrency, Foundation, Testing, Logging, Inspect (pure), and IO and System (system). A Networking battery is not built yet.

## Rules for all work (docs/contributing.md)

- **R1. Never worse than the compared languages.** No benchmark of the companion benchmark suite (`https://github.com/tork-lang/tork-benchmarks`) may show Tork worse than a language it compares on any metric (time, memory, GC, compiler, loader, state, size). A change that makes any gated benchmark worse is not done. Performance is built in from the start; there is no "optimize later".
- **R2. Few, useful tests.** Every test must be able to catch a plausible, real bug. No tests for trivial code, no one-test-per-function, no snapshot tests. Extend an existing test before adding a file.
- **R3. The docs come first.** `docs/` describes Tork as it is built. A change to the language, the runtime, the C API or a tool is confirmed by the owner and written into the relevant `docs/` page before the code changes. Never treat an unconfirmed choice as decided.
- **R4. Original code only.** Nothing from another language's implementation is copied, translated, compiled or linked into Tork.
- **R5. Generated files go under the root `build/`.** Builds, tests and tools never write next to sources.

## Focus

- Use only libtork's public headers (`tork.h`, `tork_lib.h`, `tork_compile.h`).
- Write in Tork first; use C only for hot paths and system calls .
- Follow the battery anatomy in docs/batteries/README.md: `<name>.tork`, `src/`, `native/`, `include/tork_<name>.h`, `tests/`, `README.md`. One host entry point: `tork_open_<name>(tk_State *)`.
- Swift-style API names over the core's semantics. Raw tables are canonical arrays and dictionaries; Foundation retains Set, Deque and OrderedDictionary for their distinct guarantees.
- A battery costs nothing to programs that do not import it.
- Pure batteries do not independently acquire filesystem, process, environment-variable or network access. They can still have effects through standard functions such as `print`, clocks, or host-supplied callbacks; system batteries expose the additional system capabilities.
- Each battery keeps its own tests in `tests/`, run by `tork test`, under rule R2.
- Hot battery APIs are benchmarked against the equivalent code on raw tables and the standard library.

## Forbidden

- Including or relying on runtime internals (`src/vm`, `src/lib`).
- Depending on another battery unless declared in its README, or on the toolchain.
- System calls in a pure battery.
- APIs not described in docs/batteries/ without the owner's approval.

Docs: docs/batteries/, docs/language/, docs/embedding/c-api.md.
