# System

The system battery ([docs/batteries/system.md](../../docs/batteries/system.md)): `Process`,
`Pipe`, `Environment`, `CommandLine.arguments` and `exit`. File system operations,
`FileHandle` and standard streams live in the [IO battery](../io/README.md).
Failures throw a `SystemError`.

```swift
import System
let p = try System.Process.run("true", [])
p.waitUntilExit()
print(p.terminationStatus)
```

- **Host:** `tork_open_system(L)` registers the module, loaded on its first
  import; `tork_system_setarguments(L, argc, argv)` sets the arguments. Only
  hosts that grant process and environment access should open it.
- **Layout:** `system.tork` (types over the native table),
  `native/tork_system.c` (POSIX calls), `include/tork_system.h`,
  `tests/system.tork`.
- **Depends on:** libtork and the `IO` battery (`tork_io_pushhandle` / `tork_io_checkfd`
  for `Pipe` and `Process` stream handles). No Foundation dependency; accepts plain strings
  and caller-supplied Foundation.Path through `.string` extraction. POSIX (macOS, Linux).
