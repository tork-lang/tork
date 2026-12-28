---
name: tork
description: Write, type-check, lint, test, format, AOT-compile (`--aot --backend c` / `tork2c` / `--cc ftlc`), profile, embed, and release-harden Tork programs accurately. Use when editing `.tork`, `Package.tork`, `types.tork`, `.torkrc`, or C host headers (`--extern-header`), running `tork` CLI tools (`check`, `lint`, `fmt`, `test`, `build --aot`, `disasm --tir`, `targets`, `doctor`, `kit`, `cache`, `symbolicate`), or embedding `libtork` / `torkhost` in C/C++.
---

# Tork Development Skill

Tork is a small, fast, embeddable language with Swift-inspired syntax, a pure-C99 core (`libtork`), and an ahead-of-time native compiler (`tork build --aot`, default `--backend c` via `tork2c`). Type annotations, safety attributes, and contracts are checked statically by `tork check`, erased in bytecode, and used automatically by `tork build --aot` to emit unboxed C99, stack/packed `struct`s, and direct C host calls without AOT-only annotations.

## Write This, Not That

| Write this | Not this | Why |
|---|---|---|
| `struct Point { var x = 0.0; var y = 0.0 }` | `@value class Point` | Value types use `struct`; `@value` does not exist |
| `--extern-header host.h` (`arena_heal` -> `Arena.heal`) | `@extern("arena_heal")` | Direct C bindings are discovered automatically from C headers |
| `var xs = [1, 2]; xs.append(3)` | `let xs = [1, 2]; xs.append(3)` | `let` table/array literals are read-only (`E1168`) |
| `xs[1]`, `s.substring(from: 1, to: 3)` | `xs[0]`, `s.substring(from: 0, ...)` | Arrays and strings are **1-based** (`Buffer`/`Bit32`/files are **0-based**) |
| `String(x)`, `Double(s)`, `Int(x)`, `Buffer(count: n)` | `tostring(x)`, `tonumber(s)`, `string.*`, `table.*` | Conversions are type initializers; operations are methods |
| `for (i, x) in xs.enumerated()` | `for i, x in ipairs(xs)` | No `ipairs` global; `enumerated()` yields 1-based `(i, x)` |
| `let n: Int = 42i; n + 1i` | `42i + 1` | `Int` (`i` suffix) and `Double` do not mix (`E1014`) |
| `if let v = dict[k] { ... }` or `dict[k] ?? 0` | `dict[k] + 1` | Dictionary subscript returns `V?` (`E1001`) |
| `"hi " .. name` or `"hi \(name)"` | `"hi " + name` or `"hi " .. 1i` | Concat is `..` on strings (`E1016`); interpolate with `\(expr)` |
| `a ^ b`, `a ~/ b` | `Math.pow(a, b)`, `a // b` | `^` is power; `~/` is floor division (`E1062` on lone `~`) |
| `a != b`, `a && b`, `a || b`, `!ok` | `a ~= b`, `a and b`, `a or b`, `not ok` | Logical and inequality operators are C/Swift-style |
| `type(of: x)`, `typeName(of: x)` | `typeof(x)` | `type(of:)` gives primitive tag; `typeName(of:)` gives a userdata's name (a class or struct instance is `"table"`: use `x is T`) |
| `public func f()` at module top level | `public func m()` inside a `class`/`struct` | Type members are public by default; only `private` is valid on members (`E1139`) |
| `import Math` / `import Foundation.{ JSON, Path }` | `Math.sqrt(9)` without `import` | Batteries are optional modules, not globals (`W1002`) |
| `do { try f() } catch let e { ... }` | `pcall(f)` in typed/@nothrow code | Structured `throws`/`try`/`catch` is checked statically (`E1006`/`E1163`) |
| `struct` (`<= 64 B`) in hot loops | `class` / literals / closures in hot loops | `struct` + `[MyStruct]` allocate 0 B; check with `W1032` & `--report=alloc` |
| `guard let x = opt else { return }` | `guard let x = opt else { print("no") }` | `guard else` must exit via `return`/`throw`/`break`/`continue` (`E1151`) |

## Everyday Stdlib & Batteries Signatures

**Core globals** (no `import` needed): `assert`, `error`, `pairs`, `next`, `pcall`, `xpcall`, `print`, `rawCount`, `rawEqual`, `rawGet`, `rawSet`, `select`, `type(of:)`, `typeName(of:)`, `getMetatable`, `setMetatable`, `_G`, `_VERSION`.

- **Constructors**: `Int(x)`, `Int(exactly: x)`, `Int(s, radix: r)`, `Int.min`, `Int.max`, `Double(x)`, `String(x)`, `String(format: fmt, ...)`, `String(repeating: s, count: n, separator: sep)`, `String(bytes: ...)`, `Buffer(count: n)`, `Buffer(s)`, `Buffer(packing: fmt, ...)`, `Array(repeating: v, count: n)`.
- **`String`** (1-based; `#s` = UTF-8 bytes, `s.count()` = characters): `count()`, `bytes(from:to:)`, `substring(from:to:)`, `uppercased()`, `lowercased()`, `reversed()`, `split(separator:)`, `firstRange(of:from:)`, `firstMatch(of:from:)`, `rangeOfFirstMatch(of:from:)`, `matches(of:)`, `replacingMatches(of:with:limit:)`, `unicodeScalars()`.
- **`Array` / `Table`** (1-based arrays): `append(_:)`, `appendContents(_:)`, `insert(_:_:)`, `remove(_:)`, `removeFirst()`, `removeLast()`, `removeAll()`, `count()`, `isEmpty()`, `first()`, `last()`, `contains(_:)`, `containsWhere(_:)`, `firstIndex(_:)`, `firstIndexWhere(_:)`, `firstWhere(_:)`, `lastIndexWhere(_:)`, `lastWhere(_:)`, `enumerated()`, `map(_:)`, `compactMap(_:)`, `flatMap(_:)`, `filter(_:)`, `reduce(_:_:)`, `allSatisfy(_:)`, `sort(_:)`, `sorted(_:)`, `reversed()`, `joined(_:)`, `dropFirst(_:)`, `dropLast(_:)`, `copy()`, `unpack(_:_:)`; dictionary helpers: `keys()`, `values()`, `updateValue(_:_:)`, `removeValue(_:)`, `merge(_:_:)`, `mapValues(_:)`, `filterEntries(_:)`, `contentsEqual(_:)`.
- **`Buffer`** (0-based offsets): `count()`, `copy(from:at:sourceOffset:count:)`, `fill(_:at:count:)`, `readInt8/16/32/64(at:)`, `readUInt8/16/32(at:)`, `readFloat32/64(at:)`, `writeInt8/16/32/64(_:at:)`, `writeUInt8/16/32(_:at:)`, `writeFloat32/64(_:at:)`, `unpacked(format:)`.
- **`Int` / `Bit32`** (0-based bit offsets): `bitAnd`, `bitOr`, `bitXor`, `bitNot`, `shiftedLeft`, `shiftedRight`, `arithmeticShiftedRight`, `rotatedLeft`, `rotatedRight`, `bits(of:at:count:)`, `replacingBits(of:with:at:count:)`, `leadingZeroBitCount`, `trailingZeroBitCount`, `nonzeroBitCount`, `byteSwapped`, `hasCommonBits`, `Int.clamped`.
- **`Vector`** (float3, static functions on `Vector`): `Vector(x, y, z)` (`z` defaults to `0`), `Vector.zero`/`one`/`xAxis`/`yAxis`/`zAxis`, `Vector.dot(a, b)`, `Vector.cross(a, b)`, `Vector.magnitude(v)`, `Vector.magnitudeSquared(v)`, `Vector.distance(a, b)`, `Vector.distanceSquared(a, b)`, `Vector.normalized(v)`, `Vector.lerp(a, b, t)`, `Vector.angle`, `Vector.projected`, `Vector.reflected`, `Vector.abs`, `Vector.ceil`, `Vector.floor`, `Vector.clamped`, `Vector.min`, `Vector.max`, `Vector.sign`.
- **Concurrency & OS**: `Task { () async in ... }`, `Task.sleep`, `Task.delay`, `Task.spawn`, `Task.yield`, `Task.isCancelled`, `CancellationError`, `Coroutine.create`/`resume`/`yield`/`wrap`/`status`/`running`/`close`/`isYieldable`, `OS.clock()`, `OS.time(...)`, `OS.date(format:time:)`, `Debug.info`/`traceback`.
- **Batteries (`import <Name>`)**:
  - `Math`: `sqrt`, `cbrt`, `hypot`, `log2`, `trunc`, `sin`, `cos`, `tan`, `atan2`, `floor`, `ceil`, `abs`, `clamped`, `isApproximatelyEqual`, `pi`, `infinity`, `nan`, `noise`, `Vector4`, `Quaternion`, `Matrix`, `Easing.*`, `random`/`seedRandom`/`shuffle`/`shuffled`/`randomElement`, `RandomGenerator`.
  - `Foundation`: `JSON.encode`/`decode`/`null`/`JSONError`, 0-based `Data`, `Date`/`Date.now()`, `Duration`, `UUID`, `Path`, `Result`, `Set`, `Deque` (1-based), `OrderedDictionary`, `DateFormatter`/`ISO8601DateFormatter`/`NumberFormatter`/`ByteCountFormatter`.
  - `Concurrency`: `TaskGroup`, `withTaskGroup`, `Channel`/`Channel.unbounded()`/`ChannelError`, `Timer`, `AsyncStream`, `withTimeout`/`TimeoutError`, `checkCancellation`.
  - `IO`: `readText`/`writeText`/`appendText`/`readBytes`/`writeBytes`/`readLines`/`copy`, `withFile`/`withFileForReading`/`withFileForWriting`/`withFileSync`, `FileManager`, `FileHandle`, `MemoryStream`, `BufferedReader`/`Writer`, `BinaryReader`/`Writer`, `LimitReader`/`TeeReader`/`MultiWriter`, `IOError`.
  - `System`: `Environment`, `CommandLine`, `processIdentifier()`, `Pipe`, `Process`, `exit`.
  - `Testing`: `suite`, `test`, `beforeEach`, `afterEach`, `benchmark`, `expect`, `expectEqual`, `expectNotEqual`, `expectNil`, `expectNotNil`, `expectApproximatelyEqual`, `expectThrows`, `expectThrowsAsync`, `expectNoThrow`, `fail`, `skip`.
  - `Logging`: `LogLevel`, `Logger`, `LoggingSystem`, `StreamLogHandler`, `MultiplexLogHandler`, `NoOpLogHandler`.
  - `Inspect`: `describe`, `dump`.

## Inner Loop vs Finish Gate

**Inner loop** (fastest edit-check-test cycle):
1. Check types, contracts, effects, and lint: `tork check --json --effects=strict` (or keep a warm session with `tork check --stdio --effects=strict`).
2. Explain any diagnostic or inferred type at a cursor: `tork check --explain FILE:LINE:COL --json`.
3. Run targeted tests with runtime contract checks: `tork test --check-contracts --filter <name> --json`.

**Finish gate** (before handing off code):
1. `tork lint --fix` then `tork fmt --check` (zero formatting diffs).
2. `tork check --effects=strict` (zero errors/warnings).
3. `tork test --check-contracts` (all tests pass).
4. For native or hot-loop code: `tork build --aot -O 2 --report=alloc <entry.tork> -o <out>` (confirm 0 unintended loop heap allocations, boxed `struct` escapes, or `> 64 B` loop copies).

## CLI Command Matrix

| Question / Task | Command |
|---|---|
| Run a script or package executable | `tork run [--check-contracts] [file.tork] [args...]` |
| Run or list tests (JSON output) | `tork test [paths...] [--filter text] [--check-contracts] [--json [--list]]` |
| Static check + lint (strict effects) | `tork check --json --effects=strict [paths...]` |
| Explain type, error, writes, or contracts | `tork check --explain FILE:LINE:COL --json` |
| Verify a candidate patch in memory | `tork check --verify candidate.patch --json [paths...]` |
| Persistent JSONL checker session | `tork check --stdio --effects=strict` |
| Format or check formatting | `tork fmt [--check] [paths...]` |
| Lint and apply safe fixes | `tork lint [--fix] [paths...]` |
| Compile native AOT executable (`tork2c`) | `tork build --aot [--backend c] [--cc cc\|ftlc] -O 2 main.tork -o app` |
| Audit loop allocations & struct escapes | `tork build --aot -O 2 --report=alloc main.tork -o app` |
| Inspect specialized TIR / fast-ABI | `tork disasm --tir [--extern-header host.h] main.tork` |
| Emit C header + static library for FFI | `tork build --aot -O 2 --kind lib --emit-header sim.h sim.tork -o libsim.a` |
| Release-hardened bytecode/AOT build | `tork build --aot --release [--modding] [--strip] [--mangle=strict] [--symbol-map map]` |
| Inspect targets, backends & C toolchains | `tork targets [--json]` and `tork doctor [--json]` |
| Manage target runtime kits / shard cache | `tork kit build <target>` / `tork kit list` / `tork cache clean` |
| Decode stripped crash stack traces | `tork symbolicate <map> [trace-file]` |

## Where to Read Next

| Need | File |
|---|---|
| Idiomatic syntax, "Prefer -> Avoid", types, modules, `Package.tork`, C embedding | [references/language.md](references/language.md) |
| Exact `E1001`–`E1185` & `W1001`–`W1032` diagnostic lookup and fixes | [references/errors.md](references/errors.md) |
| Common syntax, runtime, allocation, and AOT/FTLC pitfalls | [references/traps.md](references/traps.md) |
| AOT (`--backend c` / `tork2c`, `--cc ftlc`), `struct`, auto-opts, C FFI, kits | [references/aot-and-performance.md](references/aot-and-performance.md) |
| `@pure`, `@bounded`, `@nothrow`, `@forbid`, `@requires`/`@ensures`, custom `effect` | [references/contracts-and-effects.md](references/contracts-and-effects.md) |
| Full stdlib, batteries, hybrid host (`tork_host.h`), and coordinates guide | [references/stdlib-and-batteries.md](references/stdlib-and-batteries.md) |
| Runnable, CI-verified `.tork` examples (tour, idioms, AOT, contracts, IO, tasks, pkg) | [examples/](examples/) |
