# Inspect

A pure battery ([docs/batteries/inspect.md](../../docs/batteries/inspect.md)): readable values and
display-only summaries, the text the REPL, the debugger and the editor show.

```swift
import Inspect
let p = Inspect.dump([name: "ann", pos: [x: 1, y: 2]])   // prints [name: "ann", pos: [x: 1, y: 2]]
let text = Inspect.describe(42i, Vector(1, 2, 3))  // "42i, Vector(1, 2, 3)"
```

- **Cost:** nothing until a call; the writer is C, bounded to 10,000
  entries per call.
- **Host:** `tork_open_inspect(L)` registers the module;
  `tork_inspect_describe` gives C the same text.
- **Layout:** `inspect.tork`, `native/inspect.c` (the writer and
  registration), `include/tork_inspect.h`, `tests/inspect.tork`.
- **Depends on:** libtork only.
