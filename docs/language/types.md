# Types

All type declarations produce ordinary tables and metatables at runtime. The
compiler knows the declared names, fields and methods of every type declared in
the same module, and uses that knowledge at compile time for constructors,
implicit `self` and static calls.

## `class`

```swift
import Math
class Vec2 {
    var x = 0.0
    var y = 0.0

    func length() -> Double { Math.sqrt(x * x + y * y) }
    func scaled(_ k: Double) -> Vec2 { Vec2(x: x * k, y: y * k) }

    static let zero = Vec2()
    static func dot(_ a: Vec2, _ b: Vec2) -> Double { a.x * b.x + a.y * b.y }
}

let v = Vec2(x: 3, y: 4)
let n = v.length()
let d = Vec2.dot(v, .zero)      // see language/types.md for implicit members
```

- Stored properties are declared with `var` or `let` and an optional default.
- When the full layout is known and no `init` is declared or inherited, a
  memberwise initializer such as `Vec2(x:y:)` is generated. A custom `init`
  may be written instead. Called through a value (`let make = Vec2`, or from
  another module), it binds its labeled arguments like any function
  ([Argument labels](functions.md#argument-labels)), and so does an `init`:
  a property with a default can be left out anywhere. A nil argument keeps
  the default.
- A class is a reference, like every table. Assignment does not copy (use [`struct`](#struct) for flat value-copy semantics).
- `let` on a stored property is enforced by the compiler where it can see the
  assignment (inside the type's own methods and in the same module), and by
  the optional type checker elsewhere. It is not enforced at runtime.

| Construct | Compiles to | Cost |
|---|---|---|
| class declaration | a type table holding methods and statics, which is its own `__index`; a constructor function; a field-layout template constant | parity |
| `Vec2(x: 3, y: 4)` | one instruction that clones the field template and sets the metatable, then field stores | faster than `setMetatable([x: 3, y: 4], Vec2)` |
| `v.length()` | method call instruction ([Method calls and plain calls](#method-calls-and-plain-calls)) | parity |
| implicit `x` meaning `self.x` | resolved at compile time from the declaration | parity |
| `Vec2.dot(...)`, `Vec2.zero` | field read on the type table, plain call | parity |

### Inheritance and custom initialization

```swift
class Enemy {
    var hp: Double
    var name = "enemy"

    init(hp: Double) { self.hp = hp }

    func hit(_ dmg: Double) { hp -= dmg }
    func isDead() -> Bool { hp <= 0 }
}

class Boss: Enemy {
    var phase = 1
    init() { super.init(hp: 500) }
    override func hit(_ dmg: Double) { super.hit(dmg / 2) }
}
```

- Single inheritance. `override` is required when redefining a parent method
  (checked by the compiler for parents in the same module, by the type checker
  otherwise).
- `super.m(...)` and `super.init(...)` call the parent's function directly.
- A class may declare one `deinit` body ([deinit](#deinit)).
- An instance's metatable is its type table `T`, and `T.__index` is `T` (or
  the `subscript` getter, which looks in `T` first). `T` has a small
  metatable of its own, `{__call = constructor, __index = parent}`, so
  `T(...)` constructs from any module; a call the compiler can see compiles
  to one `TOBJ` instruction.
- A class may inherit from a class declared in another module. Its constructor's
  frozen field template supplies literal defaults and stored-property names
  to subclasses. Exporting or returning a class adds no separate layout table
  or default-filling function. Nonliteral defaults and parents the compiler
  cannot see use a hidden `__fill(self)` helper; initialization reaches an
  unseen parent's `init` through `__init`. Nonliteral defaults are evaluated
  once per instance. Construction with an unseen parent also copies its
  literal defaults from the existing templates.
- A store to one of the type's stored properties is raw, even while its
  value is nil, so a type with a `subscript` setter can still assign its own
  properties. Types with a subscript or an unseen parent list them in a hidden `__fields` table;
  an unseen parent's constructor template supplies the same information.

| Construct | Compiles to | Cost |
|---|---|---|
| class declaration | type table with `__index`; the type table's own small metatable holds the constructor (`__call`) and the parent type (`__index`); the parent's metamethods are copied in | parity with a class written as tables and metatables |
| `Boss()` | template clone with metatable, then the `init` body | faster than the table form |
| inherited method lookup | the chained `__index` lookup; the call-site cache ([Field caches](../internals/tables.md#field-caches)) usually hits | parity |
| `super.hit(x)` | direct call of `Enemy.hit` with `self`, resolved at compile time | parity |

## Private members

A property, method, initializer or subscript of a class, struct, enum or
extension may be `private`: only the code of the file (module) that declares it may
use it, as module-level `private` declarations are seen only by their
module ([Modules](modules.md)).

```swift
class Counter {
    private var count = 0

    func increment() -> Double {
        count += 1          // allowed: the same file
        return count
    }
}

// main.tork, another module:
let c = Counter()
print(c.increment())        // 1
print(c.count)              // error E1167: 'count' is private to 'Counter'
```

- `tork check` reports a use of a private member in another file
  (`E1167`), wherever the value's type is known. Where it is not (a value of
  type `Any`), the access is not checked.
- `private` is erased: the member is stored and found as any other, so it
  costs nothing at run time. `tork doc`, completion and hover leave private
  members out.
- A protocol's requirements cannot be private.

## `enum`

```swift
enum Direction { case north, south, east, west }

enum Shape {
    case circle(radius: Double)
    case rect(w: Double, h: Double)
    case empty
}

enum Key: Double { case escape = 27, space = 32 }

let d = Direction.north
let s: Shape = .circle(radius: 2)
```

| Case kind | Runtime value | Cost |
|---|---|---|
| no associated values | the interned string of the case name, e.g. `"north"`; folded to a constant load | parity with string constants |
| raw-value case (`Key.escape`) | the raw value, folded to a constant | parity |
| associated values | a small table `["circle", 2]`: tag at index 1, values from index 2, with the enum's type table as its metatable | parity with a hand-written tagged table |

`case .north:` compares with the constant `"north"`. Because a case is its
name, `.north` works in patterns and arguments without knowing the enum type
at runtime. Enums may have methods and statics, like classes; instance
methods reach only case values with associated values, since a case without
values is a string.

An enum's type table also holds its cases, so a case can be reached through
the type as a value, from another module or through a variable:

```swift
// shapes.tork
public enum Direction { case north, south }
public enum Shape { case circle(radius: Double), empty }

// main.tork
import "./shapes" as Shapes
let d = Shapes.Direction.north           // "north"
let s: Shapes.Shape = .circle(radius: 2) // the implicit form needs no type table
let make = Shapes.Shape.circle
let c = (make)(3)                        // ["circle", 3], an instance of Shape
```

- A case without associated values is stored as its value: the name string,
  or its raw value.
- A case with associated values is stored as a static constructor function
  taking the values in declaration order (its labels have no defaults, so
  they bind in order, [Argument labels](functions.md#argument-labels)). Like any static function reached
  through a value, it is called as a plain call: `(Shapes.Shape.circle)(3)`,
  or with the implicit `.circle(radius: 3)` where the type is expected.
  `Shapes.Shape.circle(radius: 3)` would pass the type as the first value, and
  `tork check` reports it (`E1029`), as for any static function.
- Inside the declaring module, `Direction.north` and `Shape.circle(radius: 2)`
  keep compiling to a constant and to the case table directly; the stored
  entries are not read.
- The cases are stored only for an enum that can be read as a value: a
  `public` enum, or one whose name is used as a value in its module
  (`let D = Direction`). Any other enum's type table holds no cases.

| Construct | Compiles to | Cost |
|---|---|---|
| `public` enum, or one used as a value | one store into the type table per case, and one closure per case with associated values | at load only |
| any other enum | no case entries | none |

## `struct`

A `struct` is a value: it is copied where a class instance would be shared. Its
stored properties are `Double`, `Int`, `Bool`, `Vector` or other `struct`s, and
its layout is fixed:

```swift
struct Bullet {
    var x: Double = 0.0
    var y: Double = 0.0
    var vx: Double = 0.0
    var vy: Double = 0.0
}

var a = Bullet(x: 1.0, y: 2.0, vx: 3.0, vy: 4.0)
var b = a
b.x += b.vx
print(a.x, b.x)   // 1	4
```

### Copies and paths

- **A struct is copied whenever it gets a new home**, in the VM and in AOT:
  `var b = a`, an assignment, an argument (`...` included), a returned property,
  a value stored in a property, a collection or an enum case, and a value read
  out of one. It does not matter whether the compiler knows the type. Nested
  structs are copied too, so changing `b` never changes `a`.
- **A path changes the original in place.** `a.pos.x = 1` and
  `bullets[i].x += 1` copy nothing; `var p = a.pos` makes a copy.
- **What holds a struct may still be shared.** Arrays, dictionaries and class
  instances are references: after `let ys = xs`, `ys[1].x = 5` changes the
  element both names see. A closure that captures a variable shares the
  variable, as for any value. In a method that includes `self`: the closure
  sees later changes to the struct the method was called on, so capture a copy
  (`let me = self`) to keep the values of now.

### What a struct can declare

```swift
struct Money {
    var units: Double
    var cents: Double = 0.0

    init(_ total: Double) {
        self.units = total ~/ 1
        self.cents = (total % 1) * 100
    }

    static let zero = Money(0.0)
    static func + (a: Money, b: Money) -> Money { Money(a.total() + b.total()) }
    static func < (a: Money, b: Money) -> Bool { a.total() < b.total() }

    func total() -> Double { units + cents / 100 }
    func description() -> String { "$\(total())" }
}

print(Money(1.5) + Money(2.25), Money(1.0) < Money(2.0))   // $3.75	true
```

- Properties with defaults, a memberwise initializer or an `init`, methods,
  `static` members, operators, `description` and `callAsFunction` work as in a
  [`class`](#class), and so do `private` members, extensions and protocols. A
  default that is not a literal is evaluated for each instance.
- A struct has no parent, no `deinit` (`E1125`), no `subscript` and no property
  of another type, such as `String` or an array (`E1175`). Use a class for those.
- A struct cannot gain properties: storing one it does not declare, in code
  where the type is not known, is a runtime error.
- `x is Bullet` tells a struct from another type. To `type(x)` and
  `x is Table` it is a table.

### Constants and `mutating`

- **`let` structs, parameters, and the variables of `for`, `if let` and
  `guard let` are constant.** Changing one, or a struct inside it, is `E1183`
  where the compiler knows the type; `var p = p` makes a copy to change. In
  untyped code the change applies to the local copy.
- A `let` array is not constant: `let xs = [Bullet()]` fixes which array `xs`
  names, and `xs[1].x = 5` changes an element.
- A struct in a `let` property is constant too: `ship.origin.x = 1` is an error
  if `origin` is a `let`, from the compiler in the type's own methods and from
  `tork check` elsewhere.
- **Methods that change `self` are `mutating`**, and cannot be called on a
  constant struct. `init` may always change `self`. `mutating` is a word only
  before a method, not a keyword.
- **`self = value` in a `mutating` method replaces every property**, `let`
  properties included, with those of a value of the same type.

  ```swift
  struct Counter {
      var n: Int = 0i
      mutating func bump() { self.n += 1i }
      mutating func reset() { self = Counter() }
  }

  var c = Counter()
  c.bump()
  print(c.n)   // 1
  c.reset()
  print(c.n)   // 0
  ```

- A protocol may require a `mutating func`. A struct or a class satisfies it
  with a `mutating` or an ordinary method. The other way round is an error in
  `tork check`: a `mutating` method does not satisfy a requirement that is not
  `mutating`.

### Equality

- **`==` compares properties**, nested structs included, unless the struct
  declares its own `==`. Two structs of different types are never equal.
- The rules of each property's type apply, so a struct that holds NaN is not
  equal to itself.
- `contains`, `firstIndex` and `lastIndex` compare structs in the same way.
- **A struct cannot be a table key**: storing under one is an error. Use one of
  its properties, or a string made from them.

### Layout and cost

| Construct | VM | `tork build --aot` |
|---|---|---|
| `Bullet(x: 1.0)` | one instruction that clones the field template, then field stores | a C struct on the stack, no allocation |
| `var b = a` | one allocation, and one for each nested struct | a C struct assignment |
| `a.pos.x += 1` | field reads and a store, no copy | a store to a C struct field |
| `[Bullet]` | an array of tables | one contiguous buffer ([Packed arrays](../toolchain/aot.md#value-types-struct-and-packed-arrays-mystruct)) |
| `a == b` | a comparison of each property | the same |

- **Keep structs compact**, at or below 64 bytes in hot code, or pass a
  `[MyStruct]` array and update its elements in place.
  [Spotting allocations](../toolchain/aot.md#spotting-allocations-struct-vs-class-and-large-struct-copies)
  lists the tools that show a struct's size and its copies.
- A `public struct` is also declared in the C header that
  `tork build --aot --emit-header` writes.

## `extension` and `protocol`

```swift
extension Vec2 {
    func dot(_ o: Vec2) -> Double { x * o.x + y * o.y }
}

protocol Damageable {
    func hit(_ dmg: Double)
}

extension Enemy: Damageable { }
```

- `extension T { ... }` adds methods, statics, operators and subscripts to
  the type table of `T`; it cannot add stored properties, `init`, `deinit`
  or cases. In an extension of a `struct`, a method that changes `self` is
  [`mutating`](#constants-and-mutating). A type another module exports is read-only once that module has
  loaded ([Modules](modules.md)), so an extension of it raises the read-only
  error.
  Cost: parity (stores into a table at load time).
- A `protocol` body lists requirements without bodies: `func`, `mutating func`, `static func`
  (operators included, as in [Metamethods in type declarations](#metamethods-in-type-declarations)), `init`, and `var` or `let` properties
  with a type.
- On a protocol function requirement, leading `async func` and trailing
  `func ... async` carry the same suspension effect. This also applies to
  static functions and operators, independently of modifier order. The checker
  retains the effect through member lookup and rejects an async requirement
  assigned to a synchronous function type ([Effects](../toolchain/check.md#effects)).
- `protocol` declarations and conformance lists exist only for the type
  checker. They are erased. Cost: zero.

## Implicit member expressions

`.zero`, `.circle(radius: 2)` and `.north` resolve as follows:

- in a `case` pattern: an enum case name (a constant compare);
- as an argument or initializer where the compiler can see the expected type
  (a parameter of a function or type declared in the same module), or as the
  value returned by a function declared `-> Type`: a
  static member of that type, resolved at compile time;
- otherwise, an enum case value: `.north` is `"north"`, and
  `.circle(radius: 2)` is `["circle", 2]`.

No form needs runtime type information. Cost: parity.

## Method calls and plain calls

A call passes `self` (a method call) or not (a plain call). Tork writes `.`
for both, and the compiler picks one:

| Call | Kind |
|---|---|
| `value.m(args)` where `value` is any expression | method call: `value` is passed as `self` |
| `Math.floor(x)` after `import Math` | ordinary plain call |
| `String.format(...)` (standard type value) | plain call; becomes a fast builtin call when the library is unmodified ([Read-only tables and safe environments](../internals/tables.md#read-only-tables-and-safe-environments)) |
| `Vec2.dot(a, b)`, `Enemy.make()` (a type name in scope) | plain call |
| `Physics.step(dt)` (a name bound by `import`) | plain call |
| `step(dt)` after `import Physics.step` | plain call, as for `Physics.step(dt)` |
| `Money.amount(x)` after `import Store.Money`, or `Store.Money.amount(x)` after `import Store`, where `Money` is a module of the namespace `Store` | plain call, as through `import Name` ([Sub-modules](modules.md#sub-modules)) |
| `_G.f(x)` | plain call, like a standard library |
| `utils.clamp(x)`, where this module declares `func utils.clamp(...)` without `self` and never reassigns `utils` | plain call |
| `(obj.callback)(x)` or `obj["callback"](x)` | plain call of a function stored in a field |

The decision is made only from names the compiler can see, so it costs
nothing at runtime. Both call kinds remain available.
Selective imports preserve the qualified expression's convention: selecting
`Module.Type` does not turn `Type.method()` into a call through a locally
declared type; it has the same receiver as `Module.Type.method()`.

A method call on a table looks up the name in the table, then through its
metatable's `__index`, and when both find nothing, in the table methods
([Table methods](values.md#table-methods)): `xs.append(8)` on a plain array,
`self.copy()` in a class that declares no `copy`. A stored key or a class
method always wins over a table method. Plain reads never reach the table
methods.

A table of plain functions that is not a module, a type or a library can also
be declared as a caseless `enum` namespace, the Swift idiom:

```swift
enum MathUtil {
    static func lerp(_ a: Double, _ b: Double, _ t: Double) -> Double { a + (b - a) * t }
}
MathUtil.lerp(0, 10, 0.5)    // plain call
```

Inside a type body, a bare call `length()` to a method of the same type is a
method call on `self`.

## Type checks

```swift
if x is String { }
if e is Enemy { }
```

| Construct | Compiles to | Cost |
|---|---|---|
| `x is Nil/Bool/Double/Int/String/Table/Function/Vector/Buffer/Thread/Userdata` | one type-tag test instruction | faster than `type(x) == "string"` |
| `x is SomeType` (class, struct or enum) | walk the metatable chain comparing with the type table | parity with the hand-written loop |

`x as T` is the type cast. It is erased and only informs the
type checker.

## Metamethods in type declarations

Every metamethod can be declared inside a `class`, `struct`, `enum` or
`extension` body (a `struct` has no `subscript`):

```swift
class Vec2 {
    var x = 0.0
    var y = 0.0
    static func + (a: Vec2, b: Vec2) -> Vec2 { Vec2(x: a.x + b.x, y: a.y + b.y) }
    static prefix func - (a: Vec2) -> Vec2 { Vec2(x: -a.x, y: -a.y) }
    static func == (a: Vec2, b: Vec2) -> Bool { a.x == b.x && a.y == b.y }
    func description() -> String { "(\(x), \(y))" }
}

class Grid {
    var cells = [:]
    subscript(key) {
        get { cells[key] ?? 0 }
        set { cells[key] = newValue }
    }
    func callAsFunction(_ x: Double, _ y: Double) -> Double { self[x * 1000 + y] }
    func makeIterator() { return next, cells, nil }
}

class Cache {
    static let __mode = "k"       // any other metatable field, as-is
}
```

| Declaration | Metatable field |
|---|---|
| `static func +`, `-`, `*`, `/`, `%`, `^`, `~/`, `..` | `__add`, `__sub`, `__mul`, `__div`, `__mod`, `__pow`, `__idiv`, `__concat` |
| `static prefix func -` | `__unm` |
| `static prefix func #` | `__len` |
| `static func ==`, `<`, `<=` | `__eq`, `__lt`, `__le` |
| `func description() -> String` | `__tostring` |
| `func callAsFunction(...)` | `__call` |
| `subscript(key) { get { } set { } }` | `__index` and `__newindex` functions (`newValue` is the assigned value) |
| `func makeIterator()` | `__iter` |
| `static let __name = value` (any name starting with `__`) | that field, unchanged |

A metamethod costs something only on types that declare one. `!=`, `>` and
`>=` use `__eq`, `__lt` and `__le`. Raw tables still use `setMetatable`.

## `deinit`

```swift
class FileHandle {
    var fd: Double
    init(path: String) { fd = os_open(path) }
    deinit { os_close(fd) }
}
```

- A `class` may declare one `deinit` body. It runs once, after the collector
  finds the instance unreachable, and before its memory is reused.
- `deinit` maps onto the runtime's finalizers ([Finalization](../internals/gc.md#finalization)).
- `deinit` does not run inside the collector. Finalizers are queued and run
  later on a finalizer thread at a safe point, with the interrupt and the
  sandbox in effect, so a `deinit` may call any function, allocate, or raise.
  An error in a `deinit` goes to the host's finalizer error handler and does
  not affect other finalizers.
- If a `deinit` stores `self` somewhere reachable, the object stays alive; its
  `deinit` never runs again.
- Subclasses inherit the parent's `deinit` unless they declare their own; a
  subclass `deinit` runs `super.deinit` automatically after its own body, as
  in Swift.

| Construct | Compiles to | Cost |
|---|---|---|
| class with `deinit` | the type table records the finalizer; construction registers the new instance on the finalizable list | one list insert per instance, and only for types that declare `deinit` |
| class without `deinit` | nothing extra | parity |
