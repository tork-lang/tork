# IO

The I/O battery ([docs/batteries/io.md](../../docs/batteries/io.md)): async-first and
synchronous file operations (`readText`, `writeText`, `readBytes`, `writeBytes`,
`readLines`, `copy`, `readAll`, `withFile`), `FileManager`, `FileHandle`, standard
streams, `MemoryStream`, `BufferedReader`, `BufferedWriter`, `BinaryReader`,
`BinaryWriter`, and stream combinators (`LimitReader`, `TeeReader`, `MultiWriter`).
Failures throw an `IOError`.

```swift
import IO
Task {
    let text = try await IO.readText("/etc/hosts")
    print(#text)
}
```

- **Host:** `tork_open_io(L)` registers the module, loaded on its first import.
  Drive async completions with `tork_io_poll(L, timeout_ms)` and check
  `tork_io_pending(L)`. On WebAssembly or custom engines, register an async
  host driver with `tork_io_setdriver(L, &driver)` and complete requests via
  `tork_io_complete_*`.
- **Effects:** Declares `effect IORead` and `effect IOWrite` in `types.tork` so
  `tork check` enforces `@forbid(IOWrite)` and `@effect(...)` boundaries.
- **Layout:** `io.tork`, `src/binary.tork`, `src/streams.tork`, `types.tork`,
  `native/tork_io.c`, `native/io_async.c`, `include/tork_io.h`, `tests/io.tork`.
- **Depends on:** libtork only. Accepts plain strings and caller-supplied
  `Foundation.Path` through `.string` extraction. Works on POSIX (macOS, Linux)
  and WebAssembly (Emscripten).
