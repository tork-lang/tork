# Functions and closures

## Functions

```swift
func clamp(_ v: Double, min lo: Double, max hi: Double) -> Double {
    if v < lo { return lo }
    if v > hi { return hi }
    return v
}

func area(w: Double, h: Double = 1) -> Double { w * h }    // single expression: implicit return

func bounds() -> (Double, Double) { return (lo, hi) }      // multiple returns
```

| Construct | Compiles to | Cost |
|---|---|---|
| `func f(...)` | a local function (top-level functions are module locals) | parity |
| argument labels (`min lo:`) | the arguments in their parameters' places ([Argument labels](#argument-labels)) | parity |
| default value `h: Double = 1` | `if h == nil { h = 1 }` at entry, one nil test and jump; nothing for `= nil` | parity |
| `return (a, b)` or `return a, b`, `-> (A, B)` | multiple return values; tuples are never values | parity |
| single-expression body (any one expression, a call included) | `return expr` | parity |

A parameter can be reassigned inside the function. One that is a
[`struct`](types.md#struct) is a copy of the argument and constant (`E1183`):
`var p = p` makes one to change.

## Argument labels

A labeled argument goes to the parameter with that label, so a parameter with
a default value can be left out anywhere in a call:

```swift
func Text(_ content: String, style: Style? = nil, color: Int? = nil, width: Double? = nil) -> Text { ... }

Text("25:00", style: .title)       // color and width are nil
Text("25:00", width: 120)          // style and color are nil
clamp(x, min: 0, max: 1)           // every parameter given
```

- A labeled argument binds to the parameter with that label. Unlabeled
  arguments bind, in order, to the parameters without a label (`_`); one
  left over is an extra argument, as in a call without labels: a Tork
  function drops it, and a host function gets it after its parameters.
- A parameter with a default value may be left out. It is nil on entry, so its
  default applies.
- A function that binds by label on entry (below) takes its labeled
  arguments in any order: `Text("25:00", width: 120, style: .title)`. Any
  other function takes its arguments in order, so its labeled arguments are
  written in the order of their parameters: `clamp(x, min: 0, max: 1)`.
- An unlabeled argument may follow labeled ones, as a trailing closure does:
  with `func Button(_ title: String, _ action: (() -> ())? = nil, style: Style? = nil)`,
  `Button("Save", style: .primary) { save() }` passes the closure as `action`.
- A call without labels passes its arguments in order. So that this is what
  the rule above means too, a parameter without a label cannot follow a
  labeled parameter that has a default value, and neither can `...`
  (`E1169`): `func f(a: Double = 0, _ b: Double)` is an error.
- A labeled argument is one value: a call or `...` there keeps its first
  result.
- [`tork check`](../toolchain/check.md#what-is-reported) reports a label that
  matches no parameter, labeled arguments out of order in a call of a
  function that takes its arguments in order, and a parameter left out that
  has no default value. At run time, a label that matches no
  parameter counts as no label.

Which functions bind by label:

- A `func` declaration, a method, an `init` and a memberwise initializer bind
  their labeled arguments. Closures have no labels: their parameter names
  are not part of a call, and a call of a closure passes its arguments in
  order.
- A host function binds by label when its name lists its labels
  ([Host functions with labels](../embedding/c-api.md#host-functions-with-labels)).
- A call from C (`tk_call`), a method that reaches a userdata's `__namecall`,
  and a call that passes another call's results on (`pcall(f, ...)`) pass
  their arguments in order.

How it runs:

- When the compiler knows the function a call reaches (a `func` of the same
  file that is never reassigned, or a type's `init`) and the labeled
  arguments are in their parameters' order, it places the arguments itself:
  a labeled call compiles to the plain call it means, with nil in the places
  left out, and can still be inlined. Out of order, the function binds them
  on entry, so that the arguments are still evaluated in the order written.
- Any other labeled call is an ordinary call. The compiler keeps its labels
  beside the code, in the prototype's call labels, not in the instructions.
- A function that can be called with a parameter left out before a labeled
  one (a parameter with a default value followed by a labeled parameter)
  binds by label: it reads those labels on entry and moves the arguments to
  their places. The
  first call from a call site matches the names; the result is cached in the
  call's entry, so later calls of the same function from there only move
  values. Its name lists its labels as Swift writes a function's name, every
  parameter in order with `_` for one without a label and `self` included:
  `Text(_:style:color:width:)`, `animate(_:_:_:duration:)`. Errors and stack
  traces show that name.
- Any other function takes its arguments in order, which is what a call
  written in the order of its parameters means: the labels cost nothing at
  run time.

| Construct | Compiles to | Cost |
|---|---|---|
| a labeled call of a function the compiler knows | the arguments in their places, nil for those left out, then a plain call | parity |
| a labeled call of another function | a plain call; its labels in the prototype's call labels, a few bytes of bytecode per call | parity when the callee takes its arguments in order; a callee that binds by label moves them on entry, faster than building an options table |
| a call without labels | a plain call | parity |

A parameter named `_` takes its argument and binds nothing, as in Swift:
`{ (_, v) in v }`, `func handle(_: Event)`, `func f(_ _: Double)`. It still
counts as a parameter (the arguments after it keep their places), and any
number of parameters may be `_`. Reading `_` is the lint's `PlaceholderRead`.

## Labeled initializers

The library's type values `Int`, `Double`, `String` and `Buffer`
([Type values](../library/README.md#type-values)) have initializers that
differ only by their first label, such as `Int(x)` and `Int(exactly: x)`.
A type value is a table, not a function with labels, so the first label names
a static member instead:

```swift
var t = Int(exactly: 35)                    // Int.exactly(35), a BUILTIN fast path
let s = String(format: "%d items", n)       // String.format("%d items", n)
let r = String(repeating: "-", count: 3)    // String.repeating("-", 3)
```

- The compiler rewrites `T(label: a, ...)` to `T.label(a, ...)` when `T` is
  one of the globals `Int`, `Double`, `String` or `Buffer` and the first
  argument has a label. The library's members take their arguments in
  order, so the other labels are dropped: `Double(s, radix: 16)` is the
  plain initializer `Double(s, 16)`.
- A local with one of those names shadows the global and is not rewritten.
  A declared type keeps its labels' meaning: `Point(x: 1, y: 2)` calls
  `Point`'s initializer.
- Every variant is a real member, reachable without the rewrite:
  `let f = Int.exactly; f(3.5)` is nil. A labeled call through a plain
  variable (`let f = Int; f(exactly: 3.5)`) cannot be rewritten: the label
  matches no parameter and `Int(3.5)` runs. `tork check` reports such a call
  (`E1166`).
- Cost: none on other calls. The rewritten call is a library path like
  `Int.exactly`, so it can run through `BUILTIN`; a constant argument can be
  folded when the host declares Int a known library ([Type values](../library/README.md#type-values)).

## Results that may be ignored

`tork check` warns (`W1001`, `UnusedResult`) when a call statement discards
every result of a function whose declared result type is known and not
`()`. Use the result, or discard it on purpose with `let _ = f()`. A function
whose result is commonly ignored says so with `@discardableResult` before its
declaration (before `public`, `static` and the other modifiers):

```swift
@discardableResult
func remove(_ id: String) -> Bool { ... }

remove("tmp")          // no warning
```

- `@discardableResult` takes no arguments and is allowed only before a
  function or method declaration, including a definition file's signature
  and a protocol's method.
  Elsewhere it is an error (`E1158`); repeating it is an error (`E1159`).
  See [Attributes, effects and contracts](attributes-effects-contracts.md)
  for `@pure`, `@nothrow`, `@bounded`, `effect` / `@effect` / `@forbid`, and
  `@requires` / `@ensures`.
- No warning for a call whose callee or result type is unknown (`Any`, an
  unannotated result), or for an implicit return or any other use of the
  result.
- A method called on a value of a known class or protocol type is checked as
  a function is, with that method's `@discardableResult`.
- A constructor call as a statement (`Point(x: 1)`) warns that the new
  instance is unused; write `let _ = Point(x: 1)` when only its `init`'s
  effects are wanted.
- The attribute belongs to the declaration: a call through a value of an
  annotated function type such as `(String) -> Bool` warns.

| Construct | Compiles to | Cost |
|---|---|---|
| `@discardableResult` | nothing: only the checker reads it | zero |
| `let _ = f()` | the call, with its result dropped | parity |

## Varargs

```swift
func log(_ fmt: String, ...) {
    print(String(format: fmt, ...))   // forward all varargs
    let n = select("#", ...)
    let first = select(1, ...)
}

func sum(_ xs: Double...) -> Double { ... }   // named form: xs is a table
```

- A bare `...` parameter takes varargs. Inside the function, `...` is the
  vararg expression (forwarding, `select`, expansion).
  Cost: parity.
- A named variadic parameter `xs: T...` packs the varargs into an array,
  like `let xs = [...]`. It has no count field: a nil among the varargs ends
  `#xs` early, so code that must count nils uses the bare form and
  `select("#", ...)`. Cost: parity with writing `[...]`, and it allocates,
  so the bare form is the zero-allocation one.

## Multiple results

Results expand only in the last position:

```swift
func minmax() -> (Double, Double) { return (lo, hi) }
let (a, b) = minmax()
draw(minmax())        // the last argument expands to all results
let all = [minmax()]  // the last element expands to all results
let one = (minmax())  // parentheses keep only the first result
```

## Closures

```swift
let add = { (a: Double, b: Double) -> Double in a + b }
let twice = { x in x * 2 }
let ids = items.map { $0.id }           // trailing closure, $0 shorthand
button.onClick { print("clicked") }     // trailing closure is the last argument
```

As in Swift, the `{` of a trailing closure must be on the same line as the
call, and a trailing closure cannot appear directly in the condition of `if`,
`guard` or `while`, the source of a `for`-`in` loop, or the subject of a
`switch`: `if xs.contains { $0 > 1 } { }` needs parentheses around the call.

All forms compile to an ordinary closure. Captured variables become upvalues.
Cost: parity.

## Functions declared into tables

Functions can be declared straight into a table field:

```swift
func utils.clamp(_ v: Double, _ lo: Double, _ hi: Double) -> Double { ... }
func Account.deposit(self, _ v: Double) { self.balance += v }
```

- `func a.b.c(...)` assigns the function to the field.
- A first parameter named `self` (no label, no type) makes it a method. It is
  called as `acct.deposit(10)` ([Method calls and plain calls](types.md#method-calls-and-plain-calls)).

Cost: parity.
