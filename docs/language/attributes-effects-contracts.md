# Attributes, effects and contracts

Functions, methods, initializers, protocol requirements, function types and
host definition-file signatures can carry checker-enforced safety attributes,
host-declared domain effects, and lightweight contracts. All of them are
checked statically by [`tork check`](../toolchain/check.md) and add zero cost
at run time by default.

```swift
@pure
@bounded
@requires(lo <= hi)
@ensures(result >= lo)
@ensures(result <= hi)
func clamp(_ v: Double, _ lo: Double, _ hi: Double) -> Double {
    if v < lo { return lo }
    if v > hi { return hi }
    return v
}

print(clamp(15, 0, 10))
print(clamp(-3, 0, 10))
```

Attributes sit before the declaration (and before `public`, `static`, `override`
or `async`). `@requires`, `@ensures`, `@effect` and `@forbid` may be stacked;
repeating `@discardableResult`, `@pure`, `@nothrow` or `@bounded` is an error
(`E1159`). Misplaced or unknown attributes report `E1158` / `E1175`.

## Structural safety attributes

### Purity with `@pure`

`@pure` verifies (`E1177`) that a function or closure has no side effects:

- writes no outer, captured, module or parameter/receiver paths;
- neither throws unhandled errors nor suspends (`async`);
- performs no host `@effect(...)`;
- calls only `@pure` functions.

```swift
@pure
func lerp(_ a: Double, _ b: Double, _ t: Double) -> Double {
    return a + (b - a) * t
}

@pure
func midpoint(_ a: Double, _ b: Double) -> Double {
    return lerp(a, b, 0.5)
}

print(midpoint(10, 20))
```

### Error safety with `@nothrow`

`@nothrow` verifies (`E1162` / `E1163`) that no unhandled error escapes the
function. Throwing calls must be handled inside `do`/`catch` or turned into an
optional with `try?`.

```swift
func parsePositive(_ text: String) throws -> Double {
    let n = Double(text)
    if n == nil || n <= 0 {
        throw "invalid positive number"
    }
    return n
}

@nothrow
func parseOrDefault(_ text: String, _ fallback: Double) -> Double {
    do {
        return try parsePositive(text)
    } catch {
        return fallback
    }
}

print(parseOrDefault("42", 1))
print(parseOrDefault("-5", 1))
```

### Bounded loops with `@bounded`

`@bounded` verifies (`E1178`) that a function has finite control flow:

- no `while` or `repeat` loops;
- no direct or mutual recursion;
- calls only `@bounded` functions.

Finite `for ... in` and range loops (`1...#xs`) are allowed:

```swift
@pure
@bounded
func weightedSum(_ xs: [Double]) -> Double {
    var total = 0.0
    for i in 1...#xs {
        total += (xs[i] ?? 0) * i
    }
    return total
}

print(weightedSum([10, 20, 30]))
```

## Host-declared domain effects

A host definition file (`types.tork`) or Tork module can declare domain effect
tags with the contextual declaration `effect Name`, mark operations with
`@effect(Name, ...)`, and reject unwanted effects transitively across call
graphs with `@forbid(Name, ...)` (`E1176`, `E1179`). `effect` is contextual, so
it stays usable as an ordinary variable or field name.

```swift
effect WorldWrite
effect AssetLoad

var heroX = 0.0

@effect(WorldWrite)
func moveHero(_ dx: Double) {
    heroX += dx
}

@forbid(AssetLoad)
func stepFrame(_ dt: Double) {
    moveHero(dt * 10)
}

typealias StepHook = @forbid(AssetLoad) (Double) -> ()

func runHook(_ hook: StepHook, _ dt: Double) {
    hook(dt)
}

runHook(stepFrame, 0.5)
print(heroX)
```

- Calling a `@forbid(AssetLoad)` function that calls `AssetLoad` directly or
  through helpers fails `tork check` with `E1179` and related-span evidence.
- Function types accept `@pure`, `@nothrow`, `@bounded`, `@effect(...)` and
  `@forbid(...)`, e.g. `@pure (Double) -> Double`. Closures passed to an
  attributed parameter are checked contextually against its constraints.
- Pass `--effects=strict` to `tork check` to flag calls with unknown effects
  (`E1164`) inside non-`async`, non-`throws`, or `@pure`/`@nothrow`/`@forbid`
  functions.

### Standard library and battery effects

The standard library declares seven global effects in its checker definitions
(`toolchain/check/types.tork`), available in every file without an import, and
batteries declare their own domain effects:

| Effect | Declared in | Operations |
|---|---|---|
| `Console` | stdlib (global) | `print`, `Inspect.dump`, `Logging.StreamLogHandler` |
| `Clock` | stdlib (global) | `OS.clock`, `OS.time`, `OS.date`, `Foundation.Date.now`, `Foundation.Duration.measure`, `Concurrency.Timer` |
| `DynamicLoad` | stdlib (global) | `require`, `loadString` |
| `Debug` | stdlib (global) | `Debug.info`, `Debug.traceback` |
| `Task` | stdlib (global) | `Task`, `Task.spawn`, `Task.delay`, `Task.sleep`, `Task.yield`, `Task.await`, `Task.isCancelled`, `TaskHandle.cancel`, `Concurrency.TaskGroup`, `Concurrency.withTimeout` |
| `Coroutine` | stdlib (global) | `Coroutine.*` |
| `Alloc` | stdlib (global) | Heap allocations: table/array literals, `class` construction (excluding `struct`), string concatenation/interpolation, closures, and allocating stdlib/buffer operations (`Buffer(...)`, `table.append`, `table.insert`, `table.concat`, `table.clone`, `String(...)`, `string.sub`, etc.) |
| `Random` | `Math` | Global RNG (`Math.random`, `Math.seedRandom`, `Math.shuffle`, `Math.shuffled`, `Math.randomElement`) and `Foundation.UUID()`; isolated seeded `Math.RandomGenerator` instances do not carry `Random` |
| `IORead` | `IO` | Reading files, listing directories, querying attributes, reading handles |
| `IOWrite` | `IO` | Writing, creating, removing, moving or copying files/directories, writing/flushing handles |
| `ProcessSpawn` | `System` | `Process`, `Pipe` |
| `EnvRead` | `System` | `Environment[name]`, `System.environment()`, `CommandLine.arguments`, `System.processIdentifier()` |
| `EnvWrite` | `System` | `Environment[name] = value` |
| `ProcessExit` | `System` | `System.exit` |
| `Log` | `Logging` | `Logger.{trace, debug, info, notice, warning, error, critical, log}` |

Pure standard-library and `Math` operations (`Int.*`, `Bit32.*`, `Vector.*`,
`String` methods, read-only `Buffer`/`Table` methods, scalar `Math.*`,
`Math.Vector4`, `Math.Quaternion`, `Math.Matrix`, `Math.Easing`,
`Foundation.Path`) are annotated `@pure @bounded`, so deterministic game or
simulation code can combine them freely under `@pure`, `@bounded`, and
`@forbid(Clock, Random, IOWrite)`:

```swift
import Math

@pure
@bounded
func dampedSpeed(_ current: Double, _ target: Double, _ dt: Double) -> Double {
    let t = Math.clamped(dt * 4, 0, 1)
    return Math.lerp(current, target, Math.Easing.outCubic(t))
}

print(dampedSpeed(0, 10, 0.25))
```

## Zero-GC budgets (`@forbid(Alloc)`)

Because `Alloc` is a built-in global effect, any hot-path function can declare
`@forbid(Alloc)` to prohibit GC heap allocations across its entire call graph:

```swift
struct Particle {
    var x: Double = 0.0
    var vx: Double = 1.0
}

@pure
@bounded
@forbid(Alloc)
func advance(_ p: Particle, _ dt: Double) -> Double {
    return p.x + p.vx * dt
}

let p = Particle(x: 2.0, vx: 4.0)
print(advance(p, 0.5))   // 4
```

Both `tork check` (`E1179`) and `tork build --aot` verify that no table/array
literal, boxed `class` allocation, string concatenation, closure capture, or
allocating helper is reachable from a `@forbid(Alloc)` function.

## Contracts (`@requires` and `@ensures`)

`@requires(expr)` states a precondition proved at every call site (`E1180`) and
assumed on function entry. `@ensures(expr)` states a postcondition proved at
every `return` (`E1181`) and propagated into the caller's flow state.

Contracts use a decidable subset (`E1175`):

- nil checks (`x != nil`, `x == nil`) and type predicates (`x is T`);
- numeric comparisons (`<`, `<=`, `>`, `>=`, `==`, `!=`) and bounds including
  `.count()` (`i >= 1 && i <= xs.count()`);
- conjunction `&&`;
- return-conditional implication `result == true => expr` in `@ensures`.

```swift
@pure
@bounded
@requires(i >= 1 && i <= xs.count())
func itemAt(_ xs: [Double], _ i: Double) -> Double {
    return xs[i] ?? 0
}

let scores = [10.0, 25.0, 40.0]
var sum = 0.0
for i in 1...scores.count() {
    sum += itemAt(scores, i)
}
print(sum)
```

When an `@ensures(result == true => target != nil)` predicate is checked in a
branch, the caller's flow state narrows automatically (and `tork check
--explain` records `contract` provenance):

```swift
class Player {
    var hp: Double
}

@pure
@bounded
@ensures(result == true => target != nil)
func isAlive(_ target: Player?) -> Bool {
    return target != nil && target.hp > 0
}

let hero: Player? = Player(hp: 50)
if isAlive(hero) {
    hero.hp -= 15
    print(hero.hp)
}
```

### Opt-in runtime assertions (`--check-contracts`)

By default, `@requires` and `@ensures` are erased during compilation and emit
no bytecode. For testing or debug builds, enable runtime assertions at entry
and return:

```shell
tork run --check-contracts game.tork
tork test --check-contracts
```

Embedding hosts can enable the same lowering with `tkc_Options.check_contracts = 1`
([C API](../embedding/c-api.md)).

## Overrides and protocols

Class overrides and protocol conformances must satisfy behavioral subtyping
(`E1182`): they may weaken preconditions or strengthen postconditions, but may
not strengthen `@requires`, weaken `@ensures`, or introduce `@effect`s
forbidden by the superclass or protocol requirement.

```swift
protocol DamageModel {
    @pure
    @bounded
    @requires(raw >= 0)
    @ensures(result >= 0)
    func apply(_ raw: Double) -> Double
}

class HalfArmor: DamageModel {
    @pure
    @bounded
    @requires(raw >= 0)
    @ensures(result >= 0)
    func apply(_ raw: Double) -> Double {
        return raw * 0.5
    }
}

let model: DamageModel = HalfArmor()
print(model.apply(30))
```

## Value types (`struct`) and zero-GC budgets (`@forbid(Alloc)`)

Declaring a `struct` defines a flat, fixed-layout value type whose stored
properties are limited to scalar value types (`Double`, `Int`, `Bool`,
`Vector`, or nested `struct` types), with no superclass, no `deinit`, and no
`subscript`:

```swift
struct Bullet {
    var x: Double = 0.0
    var y: Double = 0.0
    var vx: Double = 0.0
    var vy: Double = 0.0
}

@bounded
@forbid(Alloc)
func stepBullets(_ bullets: [Bullet], _ count: Double, _ dt: Double) {
    for i in 1...count {
        bullets[i].x += bullets[i].vx * dt
        bullets[i].y += bullets[i].vy * dt
    }
}
```

- In VM mode (`tork run`), `struct` values copy their fields (including nested
  `struct` fields) on assignment and argument passing, preserving value
  semantics without modifying the VM.
- In AOT mode (`tork build --aot`), `struct` locals lower to stack C99 structs
  (zero heap allocation), typed `[Bullet]` arrays lower to contiguous packed
  C99 buffers with in-place field mutation, and `public struct` layouts can be
  exported to C/C++/Swift/Rust hosts via `--emit-header`.
- `@forbid(Alloc)` is verified statically by `tork check` (`E1179`) and
  re-verified after lowering in `tork build --aot` so a zero-GC frame loop
  cannot silently retain any heap allocation. Because `@pure` checks
  referential transparency rather than memory allocation, `@pure` functions may
  still allocate local values unless they also declare `@forbid(Alloc)`.

## Under the hood

| Construct | Compiles to | Cost |
|---|---|---|
| `@discardableResult` | nothing: only the checker reads it | zero |
| `@pure`, `@nothrow`, `@bounded`, `effect`, `@effect`, `@forbid` | nothing: checked statically, erased from bytecode (purely optional safety checks; `--aot` infers unboxed fast paths and bounded `for` loops automatically) | zero |
| `@requires`, `@ensures` (default) | nothing: erased like type annotations | zero |
| `@requires`, `@ensures` (`--check-contracts`) | runtime checks at function entry and `return` | opt-in |
