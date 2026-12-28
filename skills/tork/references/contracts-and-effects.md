# Contracts, Safety Attributes & Host Effects Reference

All safety attributes, host effect tags, and contracts are checked statically by `tork check` and erased to zero bytes in bytecode. In `tork build --aot`, `@forbid(Alloc)` is additionally enforced as a hard post-specialization zero-GC compilation check. See [`../examples/contracts_effects.tork`](../examples/contracts_effects.tork) for a complete runnable example, and [`errors.md`](errors.md#effects-safety-attributes--contracts) for every diagnostic code (`E1158`–`E1182`).

## Built-in Structural Safety Attributes

- `@discardableResult` — suppresses `W1001` (`UnusedResult`) when callers ignore the return value.
- `@pure` — verifies (`E1177`) no writes outside fresh locals (no outer/captured/module/parameter/receiver mutation), no unhandled `throws`, no `async`, no host `@effect(...)` (other than fresh local `Alloc`), and only calls `@pure` functions.
- `@nothrow` — verifies (`E1162`/`E1163`) no unhandled errors escape.
- `@bounded` — verifies (`E1178`) no `while`/`repeat` loops, no direct or mutual recursion, and only calls `@bounded` functions. Finite `for ... in` and range loops are allowed.
- `@forbid(Alloc)` — verifies (`E1179` in `tork check`, and hard AOT compile error in `tork build --aot`) that the function and all callees perform zero GC heap allocations: no table/array literals, no `class` construction, no string concatenation (`..`, `..=`) or interpolation, no closures, no varargs, and no boxed `struct` escapes. Local `struct` construction, scalar arithmetic, and in-place `[MyStruct]` reads/writes allocate 0 bytes and are allowed.

```tork
struct Particle {
    var x: Double = 0.0
    var vx: Double = 1.0
}

@pure
@bounded
@forbid(Alloc)
func sumScores(_ scores: [Double]) -> Double {
    var total = 0.0
    for s in scores {
        total += s
    }
    return total
}

@forbid(Alloc)
func stepParticles(_ ps: [Particle], _ n: Double, _ dt: Double) {
    for i in 1...n {
        ps[i].x += ps[i].vx * dt
    }
}
```

## Built-in Global Effects & Host-Declared Effect Tags (`types.tork`)

Built-in global effects usable in `@forbid(...)` without any `import`:
`Alloc`, `Console`, `Clock`, `DynamicLoad`, `Debug`, `Task`, `Coroutine`.

Hosts declare domain-specific capabilities with contextual `effect Name`, attach `@effect(...)` to C APIs, and restrict callbacks with `@forbid(...)`:

```tork
// Engine/types.tork
effect AssetLoad
effect WorldWrite
effect Network

@effect(AssetLoad)
let loadTexture: (path: String) -> Any

@effect(WorldWrite)
let spawnEntity: (kind: String) -> ()

let registerRenderHook: (cb: @forbid(Alloc, AssetLoad, WorldWrite, Network) (Double) -> ()) -> ()
```

`tork check` propagates `@effect(...)` and inferred `Alloc` transitively across normal Tork helper functions and reports `E1179` with the call chain when a `@forbid(...)` boundary is violated. Unknown `effect` names report `E1176`. Under `--effects=strict`, calling an `Any` function inside `@pure`, `@nothrow`, or `@forbid(...)` reports `E1164`.

## Lightweight Erased Contracts (`@requires` / `@ensures`)

Decidable expressions supported:
- Nullability: `x != nil`, `x == nil`, `result != nil`
- Type checks: `x is T`, `result is T`
- Numeric bounds: `x > 0`, `x >= 0`, `x != 0`, `lo <= x`, `x <= hi`, `i >= 1`, `i <= xs.count()`
- Implication (in `@ensures`): `result == true => x != nil`, `result == true => x is T`
- Conjunction: `P && Q` or multiple stacked `@requires(...)` / `@ensures(...)` lines

```tork
@requires(dt > 0)
@ensures(result >= 0)
func stepTimer(_ remaining: Double, dt: Double) -> Double {
    let next = remaining - dt
    return next > 0 ? next : 0
}
```

Diagnostics:
- `E1175`: malformed attribute, unsupported contract expression, or invalid `struct` definition (non-scalar stored property, `override`, cycle)
- `E1179`: forbidden effect (including `Alloc`) reached from `@forbid(...)`
- `E1180`: `@requires` precondition not proven at call site
- `E1181`: `@ensures` postcondition not proven at `return`
- `E1182`: override or protocol conformance strengthens `@requires`, weakens `@ensures`, or adds forbidden effects

Pass `--check-contracts` to `tork run` or `tork test` to lower `@requires`/`@ensures` into runtime assertions during testing.
