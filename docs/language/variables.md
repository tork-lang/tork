# Variables and scope

## Bindings

```swift
let maxHp = 100          // a local that cannot be reassigned
var hp = maxHp           // a local
var a = 1, b = 2
let (ok, message) = load(path)     // multiple returns
var x: Double = 0                  // annotation is erased
score = 0                          // undeclared name: writes the global
```

| Construct | Compiles to | Cost |
|---|---|---|
| `var` | a local register (or an upvalue if captured) | parity |
| `let` (must have a value) | a local that cannot be reassigned; folded into every use when bound to a constant; captured by value instead of being boxed | parity with `var`, or faster |
| `let (a, b) = f()` | a call with two results | parity |
| assignment to an undeclared name | a global write | parity |

`let` fixes what the name holds. A [`struct`](types.md#struct) in a `let` is
constant as a whole: its properties cannot change either. A table or a class
instance behind a `let` can still change, but for the
[constant tables](#constant-tables) below.

## Constant tables

A `let` whose value is a table literal holds a read-only table: the binding
and the table are both constant, as a Swift `let` array is. Declare it `var`
to change it.

```swift
let months = ["Jan", "Feb", "Mar"]      // read-only
let config = [size: 10, tags: ["a"]]    // read-only, config.tags too
var seen = [:]                          // mutable
seen["Jan"] = true

months[1] = "x"     // tork check: E1168; at run time "attempt to modify a readonly table"
```

- The literal (`[...]`, `[key: value]`, `[:]`) must be the `let`'s value. It
  may be a local, a module-level constant, a stored `let` property or a
  `static let`. Literals written inside it are read-only too; a table it
  reaches through a name or a call (`[a: other]`, `[a: make()]`) is not.
- A `let` bound to anything else keeps the plain meaning: the binding is
  fixed and the object may change, as a Swift class instance's may. That
  covers `let t = makeTable()`, `let p = Point()`, `let copy = other` and a
  literal passed to a call.
- **When:** a local `let` table, a property's and a `static let`'s are
  read-only as soon as they are built, each time the literal runs. A
  module-level `let` table may still be filled by the module's top-level code
  (`func JSON.encode(...)`, a loop) and becomes read-only when the module's
  top level finishes; a write to it from inside a function is `E1168`. A
  literal nested in a module-level one is read-only as soon as it is built.
- Writes are stores, compound assignments, `func t.name` declarations and the
  methods that change a table (`append`, `insert`, `remove`, `sort` and the
  others of [Tables](values.md)).
- `tork check` reports a write it can see (`E1168`), with a fix that
  declares the table `var`; a write through an alias or a call is the
  run-time error.

| Construct | Compiles to | Cost |
|---|---|---|
| `let t = [constants]` (a constant shape) | `TCLONER`: the template's copy, read-only | parity with `var` |
| `let t = [a, b]` (an array) | `TNEW` with its read-only bit, then `TFILL` | parity with `var` |
| `let t = [k: f()]` (keyed, computed values) | the literal, then one `TSEAL` | one instruction more, when built |
| module-level `let t = [...]` | the literal, and one `TSEAL` before the module returns | one instruction per module load |
| reads of any of them | unchanged | parity |

## Scoping

### Blocks

Every `{ }` block is a scope. Shadowing in an inner scope is allowed;
redeclaring a name in the same scope is an error.

### `self`

Inside methods and `init`, `self` is the receiver. Bare names resolve in this
order: locals and parameters, then the stored properties and methods of the
enclosing type (as `self.name`), then module locals, then globals. Properties
added by an `extension` in another module must be written `self.name`.

Inside a `static func` there is no `self`; a bare name of one of the type's
statics means `Type.name`, as in Swift.

### Module scope

Module-level declarations (`func`, `let`, `var`, `class`, `enum`,
`import`) are visible inside function bodies anywhere in the module, so
functions may call each other in any order, as in Swift. Top-level code that
uses a name before its declaration runs is a compile error.

### Globals

Globals:

- Reading an undeclared name reads the environment table (where `print`,
  `Int`, `Vector` and the other standard libraries live). Writing one writes
  the environment. An imported battery such as Math is a module-local binding.
- `_G` is the global table. A script cannot read or replace a function's
  environment; only the host sets environments, with `tk_setfenv`
  ([C API](../embedding/c-api.md)) and `tk_sandboxthread`
  ([Sandbox](../embedding/sandbox.md)).
