# Tork Language & Idioms Reference

Concise syntax, type system, module, and embedding reference for writing idiomatic Tork. Every runnable snippet in this guide passes `tork fmt --check` and `tork check`. For runnable complete programs, see [`../examples/tour.tork`](../examples/tour.tork) and [`../examples/idioms.tork`](../examples/idioms.tork).

## Prefer -> Avoid

| Prefer | Avoid | Why |
|---|---|---|
| `struct` for flat numeric/vector value records (`<= 64 B`) | `class` for small numeric records in hot loops | `struct` copies by value, packs into `[MyStruct]`, and allocates 0 B in AOT |
| `var xs = [1, 2]` when mutating | `let xs = [1, 2]` then `xs.append(3)` | `let` tables/arrays are immutable (`E1168`) |
| `if let v = dict[k]` or `dict[k] ?? fallback` | Treating `dict[k]` as non-nil | Dictionary lookups are `V?` (`E1001`) |
| `guard let x = opt else { return }` | Deeply nested `if x != nil { ... }` | Keeps happy path flat and narrows `x` in the rest of the scope |
| `for x in xs` and `for (i, x) in xs.enumerated()` | Manual `for i in 1...#xs { let x = xs[i] }` | Cleaner, avoids `W1031` (`PreferForIn`) |
| `"\(name): \(score)"` or `String(format: "%d", n)` | Chained `"a" .. String(b) .. "c"` | Readable, avoids `E1016`, and `String(format:)` specializes in AOT |
| `enum` with associated values + exhaustive `switch` | String tags + `if`/`else if` chains | Compiler checks exhaustiveness (`E1003`) and validates payloads (`E1110`) |
| Typed `throws` + `do { try ... } catch` | `pcall(...)` in application code | Static unhandled-error checking (`E1006`, `E1163`, `@nothrow`) |
| `async`/`await`, `async let`, `Concurrency.TaskGroup` | Raw `Coroutine.create`/`resume` | Structured cancellation and static `E1005`/`E1160` checks |
| Named module imports (`import Foundation.{ JSON, Path }`) | Reaching into `_G` or mutating globals | Explicit dependencies, clean `tork check` and AOT visibility |

## Bindings, Primitives & Operators

- **`let` vs `var`:** `let` is an immutable binding; for arrays/dictionaries, `let` also marks the table read-only (`E1168`). Use `var` for mutable bindings or mutable tables.
- **Numbers:**
  - `Double` (IEEE 754 64-bit float) is the default numeric literal (`1`, `3.14`, `1e6`).
  - `Int` (64-bit signed wrapping integer) uses the `i` suffix (`0i`, `42i`, `0xFFi`). `Int` and `Double` never mix implicitly (`E1014`); convert explicitly with `Int(x)` / `Double(i)`.
- **Strings:** Double-quoted `"hello"`, multi-line `"""..."""` (opening content and closing `"""` on their own lines; indentation stripped to closing delimiter), interpolation `"n=\(n)"`, concatenation `..` (strings only), byte length `#s`, character count `s.count()`.
- **Operators:** Arithmetic `+`, `-`, `*`, `/`, `~/` (floor division), `%`, `^` (power); comparison `==`, `!=`, `<`, `<=`, `>`, `>=` (cannot be chained, `E1077`); logic `&&`, `||`, `!`; nil coalescing `??`; ternary `cond ? a : b`; compound assignments `+=`, `-=`, `*=`, `/=`, `~/=`, `%=`, `..=`.

## Functions, Labels, Closures & Optionals

```tork
func clampValue(_ x: Double, min lo: Double = 0.0, max hi: Double = 1.0) -> Double {
    if x < lo { return lo }
    if x > hi { return hi }
    return x
}

func firstNonEmpty(_ items: [String?]) -> String {
    for item in items {
        guard let text = item else { continue }
        if #text > 0 { return text }
    }
    return "fallback"
}

let scaled = [1, 2, 3].map { $0 * 10 }.filter { $0 >= 20 }
let clamped = clampValue(1.5, min: 0.0, max: 1.0)
assert(clamped == 1.0 && #scaled == 2 && firstNonEmpty([nil, "", "ok"]) == "ok")
```

- **Parameter labels:** Parameters with a label (`min lo: Double`) require `min:` at call sites (`E1024`) and must appear in declaration order (`E1171`). Prefix with `_` for unlabeled positional arguments. Parameters with default values may be omitted.
- **Closures:** `{ (x, y) in x + y }` or shorthand `{ $0 + $1 }` (do not mix explicit params and `$0`, `E1101`). Trailing closures bind to the final parameter.
- **Optionals (`T?`):** Checked statically (`E1001`). Narrow with `if let`, `guard let`, `x != nil`, `??`, or optional chaining `a?.b`.

## `struct`, `class`, `enum`, `protocol` & `extension`

```tork
protocol Describable {
    func describe() -> String
}

struct Vec2: Describable {
    var x: Double = 0.0
    var y: Double = 0.0

    func lengthSq() -> Double { x * x + y * y }
    func describe() -> String { "(\(x), \(y))" }
}

class Counter {
    private var value: Int = 0i

    func bump(_ delta: Int = 1i) -> Int {
        value += delta
        return value
    }
}

enum Shape {
    case circle(Double)
    case rect(Double, Double)
}

extension Shape {
    func area() -> Double {
        switch self {
        case .circle(let r):
            return 3.141592653589793 * r * r
        case .rect(let w, let h):
            return w * h
        }
    }
}

let p = Vec2(x: 3.0, y: 4.0)
let c = Counter()
assert(p.lengthSq() == 25.0 && c.bump(2i) == 2i && Shape.rect(3.0, 4.0).area() == 12.0)
```

- **`struct` (value type):** Stored properties must be `Double`, `Int`, `Bool`, `Vector`, or nested `struct` (no reference/string/table fields, no cycles, no inheritance, no `deinit`, no `subscript`, no `override`). Copied whenever it gets a new home (assign, argument, return, store, read from a property or collection); a path such as `xs[i].pos.x += 1` changes the original. `let`s, parameters and `for` variables are constant (`E1183`: write `var p = p`), methods that change `self` are `mutating func` (`E1184`), `==` compares properties, and a struct cannot be a table key or gain properties. A `mutating` method may replace all of itself (`self = Counter()`), and a protocol may require a `mutating func`. Operators (`static func +`, `==`, `<`), `init`, `static` members, `description` and extensions work as in a `class`. Gets an automatic labeled memberwise initializer when no explicit `init` is declared.
- **`class` (reference type):** Supports single inheritance (`class Sub: Base`, parent first `E1131`), `override` methods (`E1134`), `super`, `deinit`, `subscript`, and any stored property type. Also gets an automatic memberwise initializer if no explicit `init` is written.
- **`enum`:** Supports raw values (`case ok = 200`) or associated values (`case rect(Double, Double)`), never both on the same case (`E1093`), and no stored properties (`E1128`). Exhaustive `switch` is enforced (`E1003`).
- **`protocol` & `extension`:** Protocols declare required methods/properties (`E1037`). Extensions add methods, statics and operators at module level (`E1153`), never stored properties (`E1136`).
- **Visibility:** Top-level module declarations default to module-internal; mark exported APIs `public` and file-private helpers `private`. Inside type bodies, members are public by default and may only be marked `private` (`E1139`).

## Error Handling & Structured Concurrency

- **Errors:** Mark fallible functions `throws`, call with `try` (or `try?` for `T?`), and handle with `do { ... } catch let e { ... }`. Missing `try` raises `E1006`; escaping errors from non-throwing functions raise `E1163`.
- **Async & Tasks:** Mark suspending functions `async`, call with `await` (`E1005`), and only use `await` / `async let` inside `async` functions or `Task { () async in ... }` (`E1119`, `E1142`). See [`../examples/concurrency_tasks.tork`](../examples/concurrency_tasks.tork).

## Packages (`Package.tork`) & Modules

A package has a `Package.tork` manifest at its root, library/executable modules under `Sources/<Target>/`, and test targets under `Tests/<TestTarget>/`:

```tork
Package(
    name: "Demo",
    products: [
        .executable(name: "app", targets: ["App"]),
        .library(name: "Core", targets: ["Core"]),
    ],
    dependencies: [],
    targets: [
        .executable(name: "App", dependencies: ["Core"]),
        .library(name: "Core"),
        .test(name: "CoreTests", dependencies: ["Core"]),
    ]
)
```

- Import a whole module (`import Core`) or specific symbols (`import Core.{ greet }`).
- A module exports symbols via top-level `public` declarations (do not mix `public` declarations and a top-level `return`, `E1156`).
- Configure lint rules and strictness in `.torkrc` at the package or directory root. See [`../examples/cli_pkg/`](../examples/cli_pkg/).

## Embedding `libtork` & `torkhost` in C99

- **Pure VM embed (`libtork/include/tork.h`):** `tk_newstate()` -> `tk_openlibs(L)` -> `tk_dostring(L, src)` / `tk_dofile(L, path)` -> `tk_close(L)`. Link `libtork.a` (or compile `TORK_NO_COMPILER` for bytecode-only hosts).
- **Hybrid AOT + hot-reload host (`hosts/torkhost/include/tork_host.h`):** `tkh_open_product`, `tkh_run_entry`, `tkh_reload_module` / `tkh_reload_source`, and `tkh_frame_profiler_attach` for dev-mode per-frame GC budgets. See [`aot-and-performance.md`](aot-and-performance.md).
