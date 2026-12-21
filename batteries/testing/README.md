# Testing

A pure battery ([docs/batteries/testing.md](../../docs/batteries/testing.md)): `test`, `suite`, `beforeEach`,
`afterEach`, `benchmark`, `expect`, `expectEqual`, `expectThrows`, `fail`,
`skip` and `Testing.run`, used by `tork test`.

```swift
import Testing
Testing.test("adds") { Testing.expectEqual(1 + 1, 2) }
Testing.run()
```

`tork test` ([docs/toolchain/test.md](../../docs/toolchain/test.md)) runs test files with the names of
`Testing.environment()` as globals, so files use them directly.

- **Host:** `tork_open_testing(L)` registers the module.
- **Layout:** `testing.tork`, `native/tork_testing.c` (registration only),
  `include/tork_testing.h`, `tests/testing.tork`.
- **Depends on:** libtork and Math (benchmark calibration). Register Math
  before importing Testing.
