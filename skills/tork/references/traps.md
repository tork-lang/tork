# Common Tork Traps & How to Avoid Them

High-frequency gotchas across syntax, runtime semantics, and AOT performance.

---

## 1. Syntax & Type-System Traps

### `let` arrays and dictionaries are read-only (`E1168`)
`let xs = [1, 2, 3]` forbids mutation (`xs.append(4)`, `xs[1] = 9`, `dict["k"] = v`). Declare mutable collections with `var`.

```tork
var xs = [1, 2, 3]
xs.append(4)
assert(#xs == 4)
```

### 1-based vs 0-based coordinates
Do not mix index origins:
- **1-based:** Arrays (`xs[1]`), strings (`s.substring(from: 1, to: 3)`, `s.bytes(from: 1, to: 1)`), `xs.enumerated()`, `Foundation.Deque`.
- **0-based:** `Buffer` (`b.readUInt32(at: 0)`), `Bit32`/`Int` bit offsets (`Bit32.bits(of: x, at: 0, count: 4)`), `Foundation.Data`, `IO.FileHandle` / `IO.MemoryStream` / `IO.BinaryReader`.

### `Int` (`42i`) and `Double` (`42`) never mix implicitly (`E1014`)
Plain numeric literals like `1` and `42` are `Double`. Suffix `i` produces a 64-bit wrapping `Int`. Writing `42i + 1` fails type checking. Convert explicitly with `Int(x)` or `Double(n)`.

```tork
let count: Int = 10i
let avg = Double(count) / 4.0
assert(avg == 2.5)
```

### String concatenation is `..` on strings only (`E1016`)
`+` is numeric/vector addition, not string concatenation. `..` requires `String` operands (`"n=" .. 42i` fails with `E1016`). Prefer string interpolation `"n=\(42i)"` or `String(format: "n=%d", 42i)`.

### Dictionary lookups return `V?` (`E1001`)
Reading `scores["alice"]` produces `Double?`, even if you just inserted `"alice"`. Always narrow with `if let`, `guard let`, or `??`:

```tork
var scores: [String: Double] = [alice: 10.0]
let next = (scores["alice"] ?? 0.0) + 5.0
assert(next == 15.0)
```

### `struct` restrictions (`E1175`, `E1130`, `E1125`)
`struct` is a fixed-layout value type:
- Stored fields must be `Double`, `Int`, `Bool`, `Vector`, or another `struct` (no `String`, array, dictionary, closure, or `class` fields; no cycles).
- No inheritance, no `deinit`, no `subscript`, no `override`.
- Need reference semantics or string/collection fields? Use `class`.

### Changing a `struct` parameter, `let` or loop variable (`E1183`, `E1184`)
These are constant copies. Change an element through its path, or copy it into a `var`:
```tork
struct Bullet {
    var x: Double = 0.0
    var vx: Double = 1.0
}
func step(_ bullets: [Bullet]) {
    for i in 1...#bullets { bullets[i].x += bullets[i].vx }   // not: for b in bullets { b.x += b.vx }
}
```
A method that changes `self` is declared `mutating func`. `for`, `if let` and `guard let` bind constant copies too. A closure in a method shares `self`; write `let me = self` first to keep the values of now.

### `public` is module-level only (`E1139`)
Inside `class`, `struct`, or `enum`, members are public by default. Writing `public func foo()` inside a type body is a syntax error (`E1139`); only `private` is valid on members.

### Labeled arguments must stay in declaration order (`E1171`)
If a function is declared `func draw(x: Double, y: Double, scale: Double = 1.0)`, calling `draw(y: 2, x: 1)` fails (`E1171`). Pass labeled arguments in parameter order.

### `guard else` must exit the enclosing scope (`E1151`)
Every `guard ... else { ... }` block must terminate with `return`, `throw`, `break`, or `continue`.

---

## 2. Runtime & Stdlib Traps

### `#s` is UTF-8 byte length; `s.count()` is character count
For ASCII strings they match, but for multi-byte UTF-8 (`"é😀"`), `#s` is 6 bytes while `s.count()` is 2 characters. Use `#s` for binary/buffer sizing and `s.count()` for character indexing.

### No Lua stdlib globals
`string.*`, `table.*`, `buffer.*`, `ipairs`, `tostring`, `tonumber`, and `typeof` do not exist. Use methods (`s.uppercased()`, `xs.append(v)`), initializers (`String(x)`, `Double(s)`, `Int(s, radix: 16)`), `xs.enumerated()`, and `type(of:)` / `typeName(of:)`.

### No `Math.pow`
Exponentiation is the built-in `^` operator (`2 ^ 10 == 1024`), not `Math.pow(2, 10)`.

### Plain `enum` cases are strings/raw values; only associated-value cases carry a metatable
A payload-less `enum` case (`case empty`) evaluates at runtime to its raw value or name string (`"empty"`), whereas an associated-value case (`case rect(Double, Double)`) is a tagged table with the enum's metatable. Calling an instance method on a payload-less case (`Shape.empty.area()`) fails at runtime. When an `enum` has payload-less cases, write a free or `static` function (`func area(_ s: Shape) -> Double`) that switches on the value.

### `Vector` operations are static functions, not instance methods
Write `Vector.magnitude(v)`, `Vector.dot(a, b)`, `Vector.cross(a, b)`, and `Vector.lerp(a, b, t)` — not `v.magnitude()` or `a.dot(b)`.

### `pcall` vs `try`/`catch`
`pcall` returns `(ok, valueOrErr)` with dynamic types and bypasses static error propagation. In typed or `@nothrow` code, prefer `do { try ... } catch let e { ... }`.

### Calling `Any` under `--effects=strict` (`E1164`)
Inside `@pure`, `@nothrow`, or `@forbid(...)`, calling a parameter typed `Any` raises `E1164` under `--effects=strict` because its effects are unknown. Give callbacks concrete function types (e.g. `(Double) -> Double` or `@forbid(Alloc) (Double) -> ()`).

---

## 3. Performance, Memory & AOT Traps

### Hidden heap allocations inside hot loops (`W1032`, `--report=alloc`)
Array/table literals (`[x, y]`), string `..`/`..=`/interpolation, closures, and `class` construction inside `for`/`while`/`repeat` allocate on the GC heap every iteration unless eliminated by AOT.
- Enable `{"lint": {"AllocInLoop": "warning"}}` (`W1032`) in `.torkrc` for hot modules.
- Audit surviving allocations after specialization with `tork build --aot -O 2 --report=alloc main.tork -o app`.
- Enforce zero-GC strictly with `@forbid(Alloc)`.

### Boxing a `struct` silently defeats zero-GC
A `struct` stays unboxed on the C stack and in packed `[MyStruct]` arrays **unless** it escapes into a dynamic context:
- Passing a `struct` to an `Any` parameter or untyped `...` vararg.
- Storing a `struct` into an untyped `[]` / `[Any]` / `[:]` table instead of typed `var xs: [MyStruct] = []`.
- Capturing a mutable `struct` across an escaping closure.
`tork build --aot --report=alloc` pinpoints the exact escape line and reason.

### Copying large `struct`s (`> 64 B`) inside loops
Value types copy on assignment (`var item = arr[i]`) and by-value function calls. For structs larger than 64 bytes (more than 8 `Double`s), mutate array elements **in place** (`arr[i].x += dt`) instead of copying out and writing back — or use a closed `class` if the object is large and reference-shared.

### Dynamic `Any` parameters disable fast-ABI specialization
Annotating hot function parameters and return types (`Double`, `Int`, `Bool`, `Vector`, `MyStruct`, `[Double]`, `[MyStruct]`) lets `tork build --aot` emit unboxed `pN_fast` C99 functions. Leaving parameters unannotated as `Any` forces boxed VM dispatch.

### `--cc ftlc` scope
`--cc ftlc` compiles whole-program C99 executables (`--kind exe`) with the bundled/installed FTLC backend for maximum cross-function optimization and fast builds. Check availability with `tork doctor`; for static/shared libraries, XCFrameworks, WebAssembly, or `--kind c-project`, use the default C99 compiler (`--cc cc`).
