# Type annotations

The compiler parses and erases every annotation. The optional type checker (a
separate library and tool) uses them. Cost: zero.
An imported type can be named through its module or through a selective
import, for example `import Foundation.Date` and `let d: Date = Date(0)`.

## Type syntax

```swift
let n: Double = 1
var names: [String] = []
var lookup: [String: Double] = [:]
var cb: ((Double) -> Void)? = nil
var pos: { x: Double, y: Double } = [x: 0, y: 0]
var state: "idle" | "running" | "dead" = "idle"
func first<T>(_ xs: [T]) -> T? { xs[1] }
func call<each A, R>(_ f: (each A) -> R, _ args: each A) -> R { f(args) }
typealias Callback = (Double, String) -> Bool
public typealias Point = { x: Double, y: Double }
```

| Type | Meaning |
|---|---|
| `Double`, `Int`, `String`, `Bool`, `Nil`, `Vector`, `Buffer`, `Thread`, `Userdata` | the value types |
| `Any` / `Unknown` / `Never` | [What the special types mean](#what-the-special-types-mean) |
| `T?` | `T` or `nil` |
| `A \| B` | union |
| `A & B` | intersection (Swift's protocol-composition spelling) |
| `"idle" \| "run"`, `true` | literal types |
| `[T]` | array |
| `[K: V]` | map |
| `{ x: Double, y: Double }` | table shape (braces are used only for table shape types) |
| `{ let x: T, set y: T }` | read-only and write-only fields; `var` is read-write |
| `(A, B) -> R`, `(A) -> (R1, R2)` | function types |
| `(String, style: Style? = nil) -> Text` | a function type with labels; `= nil` marks a parameter that may be left out ([Argument labels](functions.md#argument-labels)) |
| `(String, ...Frame) -> Text` | a function type with a group of labeled parameters pasted in ([Groups of labeled parameters](#groups-of-labeled-parameters)) |
| `() -> ()`, `() -> Void` | no results (`Void` is the empty result list) |
| `<T>(T) -> T` | generic function type |
| `(Double...) -> ()` | variadic |
| `typeof(expr)` | the type of an expression |
| `<each T>`, `each T` | generic packs (Swift's parameter-pack spelling) |
| `T.Type` | the type of a value that names the type `T`: a class's or protocol's name, or a module's ([interfaces](modules.md#a-modules-interface-as-a-type)) |
| `x as T` | cast |
| `typealias T = ...`, `public typealias T = ...` | type alias, exported or not |
| `<T: Protocol>` | generic constraint |

`typeof(expr)` checks the expression in its lexical scope, including local
variables, parameters and names captured from an enclosing function. It neither
evaluates the expression nor creates a runtime capture: annotations are erased.
Recursive aliases retain their constraints through optional, union and
intersection members; an unfinished recursive reference is not `Any`.
Cycles that make no progress through a table or function constructor stop at
the checker's inference limit.

### Groups of labeled parameters

Functions that take the same labeled parameters declare them once, as a
group, and paste the group into each function type:

```swift
typealias Frame = (width: Double? = nil, height: Double? = nil)
typealias Spacing = (padding: Double? = nil, margin: Double? = nil)

let Text: (String, ...Frame, ...Spacing, font: String? = nil) -> Text
// the same as (String, width: Double? = nil, height: Double? = nil,
//              padding: Double? = nil, margin: Double? = nil, font: String? = nil) -> Text
```

- `typealias Name = (label: Type, ...)`, a list of labeled parameters with
  no `->`, names a group. Every parameter of a group has a label, and a group
  may paste other groups.
- `...Name` among a function type's parameters puts the group's parameters
  there, in their order. A label that ends up twice in one function type is
  an error (`E1174`).
- A group is not a type: it is pasted only into a function type's
  parameters (`E1173`). A `func` with a body declares its parameters itself.
- Cost: zero. Groups exist only for the type checker; calls pass their
  labeled arguments as they always do.

### Attributed function types

A function type may carry `@pure`, `@nothrow`, `@bounded`, `@effect(...)`, or
`@forbid(...)` prefixes before its parameter list:

```swift
typealias MathOp = @pure (Double, Double) -> Double
typealias RenderHook = @forbid(AssetLoad, WorldWrite) (Double) -> ()
```

A `@pure` function satisfies a `@nothrow` or `@forbid(...)` callback type; a
function whose inferred or declared effects intersect a callback's
`@forbid(...)` set is rejected (`E1179`). Attributed function types compile to
nothing.

### Metatypes

`T.Type` is the type of a value that names `T`. A class's name is a
`Point.Type`; a generic parameter declared `T.Type` is bound by the name
passed: `make(Point)` binds `T` to `Point` in
`func make<T>(_ type: T.Type) -> T`, and a module's name binds `T` to its
[interface](modules.md#a-modules-interface-as-a-type). A type whose own member is
named `Type` is still reached as `Module.Type`.
An ordinary number, string or table is not a metatype argument; failure to
infer `T` does not turn `T.Type` into `Any`. A generic function can forward
its metatype argument to another generic function without losing `T`.

### Generic types with a pack

A protocol, class or type alias whose last generic parameter is a pack takes
any number of type arguments after its fixed ones. The pack holds them all;
with none it is empty. A member of an instance takes the pack's types. In a
[definition file](../toolchain/check.md#definition-files), a last parameter of
pack type takes the pack's values as separate arguments, as a native
function receives them:

```swift
// types.tork
protocol Signal<each Args> {
    func emit(_ args: each Args)
    func connect(_ handler: (each Args) -> ())
}
let Signal: <each A>() -> Signal<each A>
```

```swift
let onTap: Signal = Signal()                   // empty pack: onTap.emit()
let onHit: Signal<String, Double> = Signal()
onHit.connect { name, damage in print(name, damage) }
onHit.emit("enemy")                            // error: 'emit' takes 2 arguments
```

A pack that a generic call's arguments do not bind takes the expected type's
arguments, and is empty when nothing is expected: `Signal()` above is a
`Signal<String, Double>` where one is expected, and a `Signal` in
`let ready = Signal()`. A constructor called where an instance of its own
type is expected takes that instance's arguments in the same way, including
a local class's memberwise or explicit initializer; its arguments are checked
against those types. A type
with fixed parameters and a pack, named without arguments, stays
unspecialized, as any other generic type.

## What the special types mean

- `Any` turns checking off for a value: it accepts anything and can be used in
  any way without errors.
- `Unknown` accepts anything, but must be narrowed (for example with `is`)
  before it can be used.
- `Never` is the type of a value that cannot exist: the result of a function
  that never returns normally, or a branch that every case already covers.

## Type functions

A type function, which computes a type in the checker, is written:

```swift
type func Partial(_ t: Type) -> Type {
    // runs in the type checker, never at runtime
}
```

Ordinary dictionary reads through a `[K: V]` annotation have type `V?`.
Existing optionality is flattened. Non-nil writes require `V`, and writing
nil deletes the entry. Array indexing and declared fields retain their
existing types. Bind a dictionary read to a local before narrowing it;
repeated lookups do not establish key presence. The checker does prove a
literal key present after a dictionary literal or a store of a non-nil value
at that key, until the table may change ([tork check](../toolchain/check.md#the-gradual-rules)).
