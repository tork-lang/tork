# Foundation

A pure battery ([docs/batteries/foundation.md](../../docs/batteries/foundation.md)): `Set`, `Deque`, `OrderedDictionary`, `Data`, `Date`,
`Duration`, `UUID`, `Path`, `JSON`, formatters and `Result`.

```swift
import Foundation.JSON
let doc = JSON.decode("{}")
print(("  hi  ").trimmed().hasPrefix("h"))
```

- **Cost:** each part loads the first time one of its names is read (`native/foundation.c`), so a
  program pays only for what it uses.
- **Host:** `tork_open_foundation(L)` registers the module.
- **Layout:** `foundation.tork`, `src/*.tork` (collections, data, json
  types, result, dates and formatters, uuid, lexical paths), `native/` (JSON, base64 and hex, UUID formatting), `include/tork_foundation.h`,
  `tests/` (strings, collections, json, dates, values).
- **Depends on:** libtork and Math. Register Math before importing Foundation;
  the loader captures the canonical imported module for UUID generation.
