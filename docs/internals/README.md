# Runtime design

How libtork works inside: the runtime library that embeds into a host, and
the compiler library that produces its bytecode. These pages are for people working on Tork itself; embedders
need only [Embedding Tork](../embedding/README.md).

| Page | Contents |
|---|---|
| [Values and memory](values.md) | value layout, type tags, object header, allocator, accounting |
| [Strings](strings.md) | interning, hashing |
| [Tables](tables.md) | layout, hash part, array part, field caches, metatables, read-only tables |
| [Functions and the instruction set](instructions.md) | prototypes, closures, encoding, instructions, interpreter, builtin calls, protected regions |
| [Garbage collector](gc.md) | algorithm, pacing, barriers, weak tables, finalization, generational mode |
| [Threads, calls and errors](threads.md) | stacks and frames, coroutines, errors |
| [Bytecode file format](bytecode-format.md) | the `.tkb` format |
| [Compiler](compiler.md) | the pipeline from source to bytecode |
| [The repository](repository.md) | core constraints, platforms, testing, source layout, dependency rules |

## Goals and budgets

| Area | Budget |
|---|---|
| Language | Pure C99. Optional `#ifdef` paths for computed-goto dispatch and branch hints. |
| Core size | Runtime library (no compiler) under 20K lines including the standard library; under 300 KB of machine code on arm64 at `-O2`. |
| Bare state | `tk_newstate` + libraries opened: about 48 KB of live heap, and about 96 KB taken from the host, because the allocator asks for whole pages. |
| GC pauses | No single GC step longer than the host's requested budget; the atomic phase scales with live threads and weak tables only. |
| Load | Bytecode load linear in size, no verification pass. |

The runtime can be built without the compiler. A host that ships precompiled
bytecode links only the runtime.

Benchmark results and cross-language comparisons are maintained in the companion
benchmark repository, [tork-lang/tork-benchmarks](https://github.com/tork-lang/tork-benchmarks).

## Libraries and layout

```
libtork/
  include/tork.h          public runtime API
  include/tork_lib.h      library helpers
  include/tork_compile.h  public compiler API
  src/bytecode/           the instruction set, shared by runtime and compiler
  src/vm/                 runtime: tk_*.c
  src/lib/                standard library: tklib_*.c
  src/compiler/           compiler: tkc_*.c
```

The full layout is in [Repository layout](repository.md#repository-layout).

| Target | Contents |
|---|---|
| runtime | values, memory, GC, strings, tables, functions, interpreter, calls and errors, coroutines, loader, C API, standard library |
| compiler | lexer, parser, AST, resolver, code generator, bytecode writer |

All public symbols use the `tk_` prefix (runtime), `tkL_` (library helpers),
or `tkc_` (compiler). Internal symbols use `tki_` and are hidden in shared
builds.
