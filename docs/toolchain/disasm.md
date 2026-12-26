# tork disasm

`tork disasm file.tork` compiles the file (level 1, or `-O 0`/`-O 2`) and
prints the listing of its main function and every nested function, one
instruction per line, with line numbers. It uses
`tk_disasm(L, idx)` (tork.h), which pushes the listing of the Tork function
at `idx` and raises an error for any other value. The format is for people
and may change between releases. Several files are listed one after the
other.

Pass `--tir` to dump the lowered `TIR` intermediate representation (basic
blocks, successors, active `TRY` handlers, per-instruction GC/throw/yield
flags, inferred scalar types, `[pure]`/`[bounded]`/`[fast-abi]` summaries,
direct intra-module call targets, auto-discovered C host bindings
(`--extern-header`), `struct` value layouts, `[packed]` arrays,
`[forbid-alloc]` budgets, and devirtualized leaf methods) used by
`tork build --aot`. Pass `--no-specialize` alongside `--tir` to inspect
the unspecialized boxed `TIR`.
