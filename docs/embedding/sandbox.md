# Sandbox and interrupts

A script can use the standard libraries the host opens and any additional
capabilities it supplies.

- **Authority.** The runtime exposes no filesystem, process,
  environment-variable or network APIs. `os` provides `clock`, `time` and
  `date`; these can observe the host's clock, and local date formatting uses
  the host's timezone and locale.
- **Output.** The standard `print` writes to stdout. The default task and
  finalizer error handlers write to stderr. A host can replace `print` before
  freezing the globals and can install handlers with `tk_settaskerror` and
  `tk_setfinalizererror`. `tk_sandbox` does not disable these outputs.
- **Loading code.** The runtime's script library has no
  `loadString`: the host loads code with `tk_load`. The `tork` CLI registers a
  `loadString` global built on the compiler, and any host
  that links the compiler can do the same.
- **`tk_sandbox(L)`** freezes the globals table, each table directly stored
  in it, the metatable of each such table that has one, every shared type
  metatable (including `String` and `Buffer`) along with its `__index` method
  table, and the table methods, and marks the environment safe. This is not a
  recursive freeze of arbitrary user tables: nested tables and other mutable
  values a host adds can still be changed unless the host protects them
  separately.
  **`tk_sandboxthread(T)`** gives a thread its own
  writable environment whose `__index` is the frozen globals, so each script
  can create globals without affecting others, while builtin caching stays on.
- **Speed.** Frozen globals let the interpreter call builtins directly, so
  code that calls `Buffer`, `Vector` or `Math` functions often runs faster in a
  sandbox; other code runs at the same speed. `tork run` and executables from
  `tork build --aot` do not freeze their globals. AOT modules loaded into a
  sandboxed state have [two limits](../toolchain/aot.md#aot-modules-in-a-sandboxed-state).
- **Environments.** Scripts have no access to environments: only the host
  reads and sets them (`tk_getfenv`, `tk_setfenv`). `Debug.info(level, "f")`
  reaches the functions of callers, so a host that calls a script from its
  own Tork code should keep nothing in them that the script must not reach.
- **Interrupts.** `tk_setinterrupt(L, fn)` installs a callback. The host sets
  the flag with `tk_requestinterrupt(L)`, which is safe from another thread or
  a signal handler (a single atomic/volatile bitmask flag records host and
  finalizer requests). At the next loop back-edge, call or long string
  operation, the interpreter calls `fn`, which may raise an error to stop the
  script or yield the coroutine. A raised error can be caught by the script it
  stops; `tk_abort(L)` cannot ([Errors](../internals/threads.md#errors)).
  There are no step counters. The collector raises
  a distinct bit in the same flag when finalizers are due
  ([Finalization](../internals/gc.md#finalization)), so `fn` runs only for host
  requests.
- **Memory limits.** Per-state cap and per-category accounting
  ([Allocator](../internals/values.md#allocator)). Note that `tk_loadstring`
  and `tk_dostring` compile with the default C allocator; a host capping memory
  during compilation of untrusted source should call `tkc_compile` with a
  bounded `tkc_Options.alloc` and pass the bytecode to `tk_load`.
- **Hardening checklist for untrusted scripts.** Before running untrusted
  source: supply a random `tk_Config.hash_seed` (0 is deterministic), set a
  `tk_Config.heap_limit` and a bounded `tkc_Options.alloc`, call
  `tk_setpointerencodekey` so `String(x)` and `tk_heapdump` do not reveal raw
  addresses, replace `print` and install task/finalizer error handlers if
  stdout/stderr must be isolated, omit `Debug` and `os` if not needed, call
  `tk_sandbox(L)`, and run each untrusted script on a `tk_sandboxthread(T)`
  with an interrupt watchdog (`tk_setinterrupt` + `tk_abort`).
- **Bytecode trust.** Loading bytecode is as trusted as running native code.
  The loader checks the header, version and bounds, but does not prove type or
  stack safety. Hosts that accept code from users must compile source
  themselves. The `tork` command runs a bytecode file or bundle only with
  `tork run --bytecode` ([Toolchain](../toolchain/README.md)).
