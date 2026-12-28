# Tork Standard Library & Batteries Quick Reference

Detailed module inventory complementing the compact signature sheet in [`../SKILL.md`](../SKILL.md). For runnable examples, see [`../examples/collections_strings.tork`](../examples/collections_strings.tork), [`../examples/buffers_bits.tork`](../examples/buffers_bits.tork), [`../examples/concurrency_tasks.tork`](../examples/concurrency_tasks.tork), [`../examples/io_json.tork`](../examples/io_json.tork), and [`../examples/testing_example_test.tork`](../examples/testing_example_test.tork).

## Core Standard Library (`tk_openlibs`, no `import` needed)

| Area | Key APIs |
|---|---|
| Base globals | `assert`, `error`, `getMetatable`, `setMetatable`, `next`, `pairs`, `pcall`, `xpcall`, `print` (`@effect(Console)`), `rawCount`, `rawEqual`, `rawGet`, `rawSet`, `select`, `type(of:)`, `typeName(of:)`, `_G`, `_VERSION` |
| Type initializers | `Int(x)`, `Int(exactly: x)`, `Int(s, radix: r)`, `Int.min`, `Int.max`, `Double(x)`, `String(x)`, `String(format:)`, `String(repeating:count:separator:)`, `String(bytes:)`, `Buffer(count:)`, `Buffer(s)`, `Buffer(packing:)`, `Array(repeating:count:)` |
| String methods | `count()`, `bytes(from:to:)`, `substring(from:to:)`, `uppercased()`, `lowercased()`, `reversed()`, `split(separator:)`, `firstRange(of:from:)`, `firstMatch(of:from:)`, `rangeOfFirstMatch(of:from:)`, `matches(of:)`, `replacingMatches(of:with:limit:)`, `unicodeScalars()` (`@pure @bounded`) |
| Array / Table methods | `append`, `appendContents`, `contains`, `containsWhere`, `contentsEqual`, `copy`, `count`, `dropFirst`, `dropLast`, `enumerated`, `filter`, `filterEntries`, `first`, `firstIndex`, `firstIndexWhere`, `firstWhere`, `flatMap`, `compactMap`, `insert`, `isEmpty`, `joined` (accepts `String`, `Double`, `Int`), `keys`, `last`, `lastIndexWhere`, `lastWhere`, `map`, `mapValues`, `merge`, `reduce`, `remove`, `removeAll`, `removeFirst`, `removeLast`, `removeValue`, `reversed`, `sort`, `sorted`, `allSatisfy`, `unpack`, `updateValue`, `values` |
| Buffer methods | `count()`, `copy(from:at:sourceOffset:count:)`, `fill(_:at:count:)`, `readInt8/16/32/64`, `readUInt8/16/32`, `readFloat32/64`, `writeInt8/16/32/64`, `writeUInt8/16/32`, `writeFloat32/64`, `unpacked(format:)` |
| `Vector` (float3) | `Vector(x, y, z)` (`z` defaults to `0`), `Vector.zero`, `one`, `xAxis`, `yAxis`, `zAxis`, `dot`, `cross`, `magnitude`, `magnitudeSquared`, `distance`, `distanceSquared`, `normalized`, `lerp`, `angle`, `projected`, `reflected`, `abs`, `ceil`, `floor`, `clamped`, `min`, `max`, `sign` (all `@pure @bounded`) |
| `Bit32` / `Int` | `bitAnd`, `bitOr`, `bitXor`, `bitNot`, `shiftedLeft`, `shiftedRight`, `arithmeticShiftedRight`, `rotatedLeft`, `rotatedRight`, `bits(of:at:count:)`, `replacingBits(of:with:at:count:)`, `leadingZeroBitCount`, `trailingZeroBitCount`, `nonzeroBitCount`, `byteSwapped`, `hasCommonBits`, `Int.clamped` (all `@pure @bounded`) |
| Concurrency | `Task { () async in ... }`, `Task.sleep`, `Task.delay`, `Task.spawn`, `Task.yield`, `Task.isCancelled`, `CancellationError`, `Coroutine.create`, `resume`, `yield`, `wrap`, `status`, `running`, `close`, `isYieldable` (`@effect(Task)` / `@effect(Coroutine)`) |
| `OS` / `Debug` | `OS.clock()`, `OS.time(...)`, `OS.date(format:time:)` (`@effect(Clock)`), `Debug.info`, `Debug.traceback` (`@effect(Debug)`) |

## Global Capability Effects

`Alloc`, `Console`, `Clock`, `DynamicLoad`, `Debug`, `Task`, `Coroutine` are built-in global effects usable with `@forbid(...)` without any `import`.

## Optional Batteries (require `import`)

- **`Math`** (`effect Random`): `@pure @bounded` scalars (`sqrt`, `cbrt`, `hypot`, `log2`, `trunc`, `sin`, `cos`, `tan`, `atan2`, `floor`, `ceil`, `abs`, `clamped`, `isApproximatelyEqual`, `infinity`, `pi`, `nan`), `noise`, `Vector4` (`magnitude`/`magnitudeSquared`), `Quaternion` (`magnitude`, `slerp`), `Matrix` (`Matrix.identity`, `toArray()`), `Easing.*`, plus `@effect(Random)` global RNG (`random`, `seedRandom`, `shuffle`, `shuffled`, `randomElement`) and isolated deterministic `RandomGenerator`. (Use `^` for exponentiation; there is no `Math.pow`.)
- **`Concurrency`**: async `TaskGroup<Element>`, `withTaskGroup`, `Channel<Element>` (`Channel.unbounded()`, `ChannelError`, `count()`, `capacity()`, async `send`/`receive`), `Timer` (`scheduled`, `after`, `every`), `AsyncStream<Element>`, `withTimeout`, `TimeoutError`, `checkCancellation`.
- **`Foundation`**: `JSON` (`encode`/`decode` `throws`, `null`, `JSONError`), 0-based `Data` (`toString()`, `toBuffer()`, `subdata(from:count:)`, `removeAll()`, `Buffer` interop), `Date(_:)` (`@pure @bounded`, `.timeIntervalSince1970`) + `Date.now()` (`@effect(Clock)`), `Duration`, `UUID()` (`@effect(Random)`) + `UUID.fromString`/`UUID.parse` (`UUIDError`), `@pure @bounded` `Path`, `Result` (`isFailure`, `value`, `error`, `flatMapError`, `getOrElse`), generic `Set<Element>`, `Deque<Element>` (`init(_:)`, `toArray()`), `OrderedDictionary<Key, Value>` (`contains(key:)`, `removeAll()`), validated formatters (`DateFormatter`, `ISO8601DateFormatter`, `NumberFormatter`, `ByteCountFormatter`).
- **`IO`** (`effect IORead`, `effect IOWrite`): async-first and sync file I/O (`readText`, `writeText`, `appendText`, `readBytes`, `writeBytes`, `readLines`, `copy`, `readAll`, `withFile`, `withFileForReading`, `withFileForWriting`, `withFileSync`), `FileManager`, `FileHandle`, standard streams, `MemoryStream`, `BufferedReader` (`peekAsync`)/`Writer`, `BinaryReader`/`Writer`, `LimitReader`/`TeeReader`/`MultiWriter`, `IOError`.
- **`System`** (`effect ProcessSpawn`, `effect EnvRead`, `effect EnvWrite`, `effect ProcessExit`): `Environment`, `CommandLine`, `processIdentifier()`, `Pipe() throws`, `Process` (`p.run() throws`, `Process.launch`, async `Process.output`, `waitUntilExitAsync`), `exit`.
- **`Testing`**: `suite`, `test`, `beforeEach`, `afterEach`, `benchmark`, `expect`, `expectEqual`, `expectNotEqual`, `expectNil`, `expectNotNil`, `expectApproximatelyEqual`, `expectThrows`, `expectThrowsAsync`, `expectNoThrow`, `fail`, `skip`.
- **`Logging`** (`effect Log`): `enum LogLevel` (`.trace`..`.critical`, `LogLevel.parse`, `LogLevel.rank`), typed `Logger`, `LoggingSystem`, `StreamLogHandler` (`@effect(Console, Clock)`), `MultiplexLogHandler`, `NoOpLogHandler` (`@pure @bounded`).
- **`Inspect`**: `describe` (`@nothrow @bounded`, exact sparse/mixed table display, `Math.infinity`), `dump` (`@discardableResult @effect(Console)`).

## Standard Hybrid Host (`hosts/torkhost/include/tork_host.h`, pure C99)

- **Hybrid lifecycle:** `tkh_open_product(L, &prod)` registers AOT C modules, hot-reloadable VM modules, libraries, and aliases in one `tk_State`; `tkh_run_entry(L, &prod, argc, argv)` runs the entry and drives tasks; `tkh_reload_module(L, &prod, name)` / `tkh_reload_source(L, name, chunk, src, len)` transactionally hot-reload a `.hybrid` module while preserving AOT core state.
- **Dev-mode frame GC profiler:** `tkh_frame_profiler_attach(L, &prof, budget_bytes, warn_fn, ud)`, `tkh_frame_begin(&prof)`, `tkh_frame_end(L, &prof)`, `tkh_frame_profiler_detach(L, &prof)`. Measures per-frame bytes/allocs broken down by `table`, `string`, `closure`, `userdata`, and `other`, computes `hot_type`, and warns when `bytes > budget_bytes`.

## Coordinates Cheat Sheet

- **1-based:** arrays, string byte/character positions (inclusive ranges; negative counts from end), `Foundation.Deque`.
- **0-based:** `Buffer` byte/bit offsets, `Bit32`/`Int` bit offsets, `Foundation.Data`, `IO.FileHandle` / `IO.MemoryStream` / `IO.BinaryReader` offsets.
