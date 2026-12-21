# Logging

A pure battery ([docs/batteries/logging.md](../../docs/batteries/logging.md)), after swift-log: `Logger`, levels
from `trace` to `critical`, metadata, lazy messages and handlers made by
`LoggingSystem.bootstrap`.

```swift
import Logging
let log = Logging.Logger("app.net")
log.logLevel = .debug
log.info("connected", [host: "example.org"])
```

- **Cost:** a call at a disabled level is a call of an empty function;
  the default handler prints one line through `print`.
- **Host:** `tork_open_logging(L)` registers the module.
- **Layout:** `logging.tork`, `native/logging.c` (registration),
  `include/tork_logging.h`, `tests/logging.tork`.
- **Depends on:** libtork only.
