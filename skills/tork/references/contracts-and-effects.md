# Contracts, Safety Attributes & Host Effects Reference

All safety attributes, host effect tags, and contracts are checked statically by `tork check` and erased to zero bytes in release builds (`tork build`).

## Built-in Structural Safety Attributes

- `@discardableResult` — suppresses `W1001` (`UnusedResult`) when callers ignore the return value.
- `@pure` — verifies (`E1177`) no writes outside fresh locals (no outer/captured/module/parameter/receiver mutation), no unhandled `throws`, no `async`, no host `@effect(...)`, and only calls `@pure` functions.
- `@nothrow` — verifies (`E1162`/`E1163`) no unhandled errors escape.
- `@bounded` — verifies (`E1178`) no `while`/`repeat` loops, no direct or mutual recursion, and only calls `@bounded` functions. Finite `for ... in` and range loops are allowed.

```swift
@pure
@bounded
func sumScores(_ scores: [Double]) -> Double {
    var total = 0.0
    for s in scores {
        total += s
    }
    return total
}
```

## Host-Declared Effect Tags (`types.tork`)

Hosts declare domain-specific capabilities with contextual `effect Name`, attach `@effect(...)` to C APIs, and restrict callbacks with `@forbid(...)`:

```swift
// Engine/types.tork
effect AssetLoad
effect WorldWrite
effect Network

@effect(AssetLoad)
let loadTexture: (path: String) -> Any

@effect(WorldWrite)
let spawnEntity: (kind: String) -> ()

let registerRenderHook: (cb: @forbid(AssetLoad, WorldWrite, Network) (Double) -> ()) -> ()
```

`tork check` propagates `@effect(...)` transitively across normal Tork helper functions and reports `E1179` with the call chain when a `@forbid(...)` boundary is violated. Unknown `effect` names report `E1176`. Under `--effects=strict`, calling an `Any` function inside `@pure`, `@nothrow`, or `@forbid(...)` reports `E1164`.

## Lightweight Erased Contracts (`@requires` / `@ensures`)

Decidable expressions supported:
- Nullability: `x != nil`, `x == nil`, `result != nil`
- Type checks: `x is T`, `result is T`
- Numeric bounds: `x > 0`, `x >= 0`, `x != 0`, `lo <= x`, `x <= hi`, `i >= 1`, `i <= xs.count()`
- Implication (in `@ensures`): `result == true => x != nil`, `result == true => x is T`
- Conjunction: `P && Q` or multiple stacked `@requires(...)` / `@ensures(...)` lines

```swift
@requires(dt > 0)
@ensures(result >= 0)
func stepTimer(_ remaining: Double, dt: Double) -> Double {
    let next = remaining - dt
    return next > 0 ? next : 0
}
```

Diagnostics:
- `E1175`: malformed attribute or unsupported contract expression
- `E1180`: `@requires` precondition not proven at call site
- `E1181`: `@ensures` postcondition not proven at `return`
- `E1182`: override or protocol conformance strengthens `@requires`, weakens `@ensures`, or adds forbidden effects

Pass `--check-contracts` to `tork run` or `tork test` to lower `@requires`/`@ensures` into runtime assertions during testing.
