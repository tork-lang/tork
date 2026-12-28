# Control flow

## Conditionals and logical operators

```swift
if hp <= 0 { die() } else if hp < 10 { warn() } else { heal() }
let label = hp > 0 ? "alive" : "dead"
let name = input || "anon"          // || returns an operand
let port = config && config.port    // && returns an operand
```

Only `nil` and `false` are false. Conditions are not required to be
booleans. `&&` and `||` short-circuit and return one of their operands.
Cost: parity.

## Optionals

```swift
let name = user?.profile?.name ?? "anon"
if let u = findUser(id) { greet(u) }
if let a = first(), let b = second() { use(a, b) }
guard let cfg = loadConfig() else { return nil }
while let item = queue.pop() { handle(item) }
let id = user!.id                       // error if user is nil
cache[key] ??= compute(key)
```

| Construct | Compiles to | Cost |
|---|---|---|
| `a?.b` | nil test and jump, then field read | parity with `a && a.b`, and correct when `a` is `false` |
| `a?.m()` | nil test and jump, then method call | parity |
| `a ?? b` | nil test and jump; `b` evaluated only when `a` is nil | parity with `a \|\| b`, and keeps `false` |
| `if let` / `guard let` / `while let` | a local and a nil test | parity |
| `x!` | nil test that raises an error | one test; opt-in |
| `x ??= y` | nil test, then store | parity |
| `a?.b = v` | nil test and jump, then store; `v` is evaluated only when `a` is not nil | parity with `if a != nil { a.b = v }` |

The `else` block of `guard` must end with `return`, `throw`, `break` or
`continue`; otherwise it is a compile error.

## Loops

```swift
for i in 1...10 { }                    // inclusive
for i in 0..<n { }                     // exclusive upper bound
for i in stride(from: 10, to: 0, by: -2) { }
for x in xs { }                        // values of the array part, in order
for (i, x) in xs.enumerated() { }      // index (from 1) and value of the array part
for (k, v) in dict { }                 // every key and value
for _ in 1...3 { }                     // `_` binds nothing
while running { tick() }
repeat { step() } while busy
break; continue
```

| Construct | Compiles to | Cost |
|---|---|---|
| `for i in a...b`, `a..<b` | numeric loop instruction; `..<` is an exclusive-bound mode of the same instruction | parity with a `while` loop over a counter, or faster |
| `stride(from:to:by:)` | numeric loop with a step, recognized when `stride` is not shadowed | parity |
| `for x in xs` | array-part iteration instruction (no iterator call); when `xs` is not a table without `__iter` (an iterator function, `__iter`), general iteration binding the first value | parity with Lua's `for _, x in ipairs(xs)` |
| `.enumerated()` in a `for` header | same instruction, also exposing the index; never creates a value | parity |
| `for (k, v) in t` | general iteration instruction, honouring `__iter` and iterator functions | parity |
| `repeat { } while c` | loop with the test at the end | parity |

The condition of `repeat { } while c` can see locals declared in the body.

A loop variable that is a [`struct`](types.md#struct) is a constant copy of the
element, and so is one bound by `if let` or `guard let`. To change the elements
of an array, use their path: `for i in 1...#xs { xs[i].x += 1 }`.

Ranges and `enumerated()` exist only in `for` headers and `case` patterns.
They are never values, so they never allocate.

## `switch`

```swift
switch command {
case "jump", "hop":
    jump()
case "run" where stamina > 0:
    run()
default:
    idle()
}

switch level {
case 0: start()
case 1...9: early()
case let n where n >= 100: late(n)
default: middle()
}

switch shape {
case .circle(let r): area = pi * r * r
case .rect(let w, let h): area = w * h
case .empty: area = 0
}
```

- No implicit fallthrough, and no `fallthrough` keyword.
- At runtime, `default` is optional and an unmatched switch does nothing.
  The checker requires coverage of every member of a known finite domain:
  nominal enums (including optional enums), `Bool`, and literal/nil unions.
  Missing coverage is `E1003`. A default covers the remaining domain.
  Guarded cases and restricted associated-value patterns do not establish
  whole-variant coverage; unguarded bindings and wildcards do.
  Open domains such as `Any` remain permissive. Duplicate whole cases use
  configurable `W1025`; other proven unreachable cases use `W1011`.
- Patterns: constants, comma lists, `a...b` and `a..<b` ranges, `let name`,
  enum cases with bindings ([enum](types.md#enum)), `is Type` ([Type checks](types.md#type-checks)), and `where` guards.

| Construct | Compiles to | Cost |
|---|---|---|
| constant cases | compare-and-branch chain | parity with an `if`/`else if` chain |
| dense number or string constants (more than about 8 cases) | one jump-table instruction | faster |
| range case | two compares | parity |
| enum case pattern | type test plus tag compare, then field reads | parity with a hand-written tagged-table check |
