# Tork documentation

Tork is a small, fast, embeddable, dynamically typed scripting language with
Swift-inspired syntax. It works in two worlds:

- **Hosted.** An application (a game engine, an editor, a server) embeds Tork
  to run scripts — interpreted, bytecode, or ahead-of-time compiled to C99 —
  and decides what they can touch.
- **Standalone.** Developers write complete programs, libraries, and
  command-line tools in Tork, run them with `tork run`, or compile them ahead
  of time with `tork build --aot` for desktop, mobile, WebAssembly, or
  portable C99 targets.

Three layers serve both. Each depends only on the layers below it:

```
┌───────────────────────────────────────────────────────────────────┐
│ toolchain   the tork command: run, REPL, build (--bytecode/--aot),│
│             targets, doctor, kit, test, bench, disasm, fmt, lint, │
│             check, doc, debug, lsp, packages                      │
├───────────────────────────────────────────────────────────────────┤
│ batteries   optional libraries: Math, Concurrency, Foundation,   │
│ & hosts     IO, System, Testing, Logging, Inspect; torkhost       │
├───────────────────────────────────────────────────────────────────┤
│ libtork     the core: runtime, standard library, task scheduler,  │
│             compiler (pure C99, no dependencies)                  │
└───────────────────────────────────────────────────────────────────┘
```

## Principles

1. **A small dynamic core, Swift's spelling.** Tagged values, tables as the
   only data structure, metatables, closures, coroutines, an incremental
   generational collector, sandboxing and interrupts. Swift-inspired syntax
   changes only how programs are written.
2. **Zero-cost syntax.** The code a construct compiles to does no more
   runtime work and no more allocation than the same task written directly
   with tables, closures and calls. The compiler resolves every distinction
   at compile time; the runtime never pays for syntax.
3. **Its own design.** Tork's runtime, bytecode, instruction set and file
   format are its own, written from zero.
4. **Pure C99.** The core builds with any C99 compiler. Compiler extensions
   (computed goto, branch hints) are optional and guarded by `#ifdef`.

## Security and safety

- **Host-controlled sandbox.** `tk_sandbox` freezes shared globals and type metatables, `tk_sandboxthread` isolates per-script writable environments, and `heap_limit` / `tk_requestinterrupt` enforce memory and execution bounds ([Sandbox](embedding/sandbox.md)).
- **Static safety, effects and contracts.** `tork check` verifies `@pure`, `@nothrow`, `@bounded`, host-declared `effect` / `@effect` / `@forbid` boundaries, and erased `@requires` / `@ensures` contracts (with opt-in `--check-contracts` runtime checks) ([Attributes, effects and contracts](language/attributes-effects-contracts.md), [Type checker](toolchain/check.md)).
- **Release bytecode hardening.** `tork build` supports `--strip`, `--symbol-map` / `tork symbolicate`, whole-program `--mangle`, per-build `--profile` diversification, and `--encrypt` ChaCha20 encryption at rest ([Building](toolchain/build.md#release-hardening)).

## Installing

Prebuilt `tork` binaries for macOS (arm64, x64), Linux (x64, arm64), and Windows (x64) are published on [GitHub Releases](https://github.com/tork-lang/tork/releases) alongside `SHA256SUMS.txt` and the `libtork` amalgamation (`tork.c` + `tork.h`):

- **macOS & Linux:** `curl -fsSL https://raw.githubusercontent.com/tork-lang/tork/main/scripts/install.sh | sh`
- **Windows (PowerShell):** `irm https://raw.githubusercontent.com/tork-lang/tork/main/scripts/install.ps1 | iex`

Website & Playground: [tork-lang.org](https://tork-lang.org). VS Code extension: [tork-lang/tork-vscode](https://github.com/tork-lang/tork-vscode).

## Contents

| Section | Contents |
|---|---|
| [The language](language/README.md) | syntax, semantics and cost of every construct |
| [Standard library](library/README.md) | the libraries every state can open, and the Task scheduler |
| [Embedding Tork](embedding/README.md) | libtork, the C API, the sandbox |
| [The tork command](toolchain/README.md) | REPL, packages, builds, tests, developer tools |
| [Ahead-of-time C99 compiler](toolchain/aot.md) | `tork build --aot`, `struct` packed arrays, C host bindings, multi-target kits & hybrid hot reload |
| [Batteries](batteries/README.md) | Math, Concurrency, Foundation, IO, System, Testing, Logging, Inspect |
| [Runtime design](internals/README.md) | how the runtime and the compiler work |
| [The repository](internals/repository.md) | core constraints, platforms, testing, source layout |

## File types

| Extension | Meaning |
|---|---|
| `.tork` | source file |
| `.torkrc` | configuration (aliases, globals, lint rules) |
| `Package.tork` | package manifest |
| `.tkb` | compiled bytecode |
