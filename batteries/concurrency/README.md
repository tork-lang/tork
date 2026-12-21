# Concurrency

A pure battery; use `import Concurrency`. See [the reference](../../docs/batteries/concurrency.md).

- **Host:** link `libtork_concurrency.a` and call `tork_open_concurrency(L)` to register its loader.
- **Cost:** implementation and embedded bytecode load only on import.
- **Depends on:** libtork, with Base, table methods and Task open.
