# Values

## Numbers and integers

| Type name | `type()` | Created by |
|---|---|---|
| `Double` | `"number"` | every unsuffixed numeric literal |
| `Int` | `"integer"` | `42i` literals, `Int(x)`, `Int(exactly: x)`, `Int(s)` ([Type values](../library/README.md#type-values)) |

- Doubles are IEEE 754 doubles: `/` is float division, `~/` floor division,
  `%` floored modulo, `^` exponent.
- Integers are 64-bit. With two `Int` operands, `+ - * / ~/ %`, unary `-`
  and `< <= > >=` work on integers, and `==` and `!=` compare them:
  - `+`, `-`, `*` and unary `-` wrap on overflow
    (`Int.max + 1i == Int.min`);
  - `/` truncates toward zero (`7i / 2i == 3i`, `-7i / 2i == -3i`), `~/`
    rounds toward minus infinity (`-7i ~/ 2i == -4i`), and `%` takes the
    divisor's sign (`-7i % 2i == 1i`), like `Double`'s `%`;
  - dividing by `0i` with `/`, `~/` or `%` is the error "division by zero",
    and `Int.min / -1i` (or `~/`) is "integer overflow";
    `Int.min % -1i` is `0i`.
- An `Int` never mixes with a `Double`: `5i + 1` is an error, and so are `^`
  and `..` with an `Int` operand. Convert explicitly with
  `Double(n)` or `Int(x)`, and write `String(n)` for text.
- The `Int` library covers what no operator does: `rem` (the dividend's
  sign), the unsigned forms, `min`, `max`, `clamp`, bit operations, shifts,
  rotations and conversions.
- An integer key and a number key are different table keys:
  `t[1i]` and `t[1]` are different slots. Integer keys live in the hash part.

## Collections

```swift
var xs = [1, 2, 3]                 // array part
let empty: [Double] = []
let scores = ["ann": 10, "bob": 7] // hash part, string keys
let byId = [42: "x", 7: "y"]       // hash part, number keys
let point = [x: 1, y: 2]           // identifier keys are field names
let none = [:]                     // empty table
let first = xs[1]                  // 1-based
let n = #xs
```

- Arrays and dictionaries are both tables. **Indexing is 1-based**: `xs[1]` is the first element and `xs[#xs]`
  the last. The array part of a table stores keys `1...n` directly
  ([Array part](../internals/tables.md#array-part)), so indexing costs one unsigned bounds check.
- `#xs` is the number of elements in the array part: the `n` where `xs[1]`
  through `xs[n]` are non-nil and `xs[n + 1]` is nil.
- `[x: 1]` (bare identifier before `:`) is the field `"x"`. `[(x): 1]` uses the value of `x` as the key.
- Any value but nil and NaN can be a key, except a [`struct`](types.md#struct):
  storing under one is an error.
- Every index in the standard library is 1-based too, with inclusive
  ranges: `xs.insert(v, at: 1)` inserts at the front, `xs.unpack(2, 3)`
  returns elements 2 to 3, and `xs.enumerated()` starts at 1.
  A loop over an array is `for i in 1...#xs`.

Cost: parity. Literals with constant shapes are created from a template
constant.

### Table methods

```swift
var scores = [10, 7, 9]
scores.append(8)
scores.sort()                          // [7, 8, 9, 10]
let top = scores.removeLast()          // 10
print(scores.joined(separator: ", "))  // "7, 8, 9"
let grid = Array(repeating: 0, count: 64)
```

Every table has these methods. A method call `t.m(args)` finds `m` in the
table first, then through its metatable's `__index` (class methods), and
only when both miss in the table methods
([Method calls and plain calls](types.md#method-calls-and-plain-calls)). The
fallback is only for method calls: a plain read `t.sort` or `d["insert"]`
returns the stored value or nil, and a plain table's `getMetatable(t)` stays
nil. A stored key also wins on a method call: if `d["count"]` is `42`, then
`d.count()` attempts to call that number, rather than the table method. A
class that declares its own `append` keeps it.

| Method | Result |
|---|---|
| `append(x)` | adds `x` at `#t + 1` |
| `appendContents(of: other)` | adds `other[1...#other]` at the end |
| `insert(x, at: i)` | inserts at `i` (`1...#t + 1`), shifting the elements after it up |
| `remove(at: i)` | removes element `i` (`1...#t`), shifting the elements after it down, and returns it |
| `removeFirst()`, `removeLast()` | removes and returns the first or last element; an error when empty |
| `removeAll()` | removes every key, keeping the metatable |
| `sort(by: f)` | sorts `t[1...#t]` in place; `f(a, b)` is "a before b", default `<`; not stable |
| `sorted(by: f)` | a sorted new array of the elements |
| `firstIndex(of: x)` | the first `i` with `t[i] == x`, or nil |
| `contains(x)` | whether `firstIndex(of: x)` is not nil |
| `joined(separator: s)` | the elements, strings or numbers, joined with `s` (default `""`); any other element is an error |
| `isEmpty()` | whether the table has no keys |
| `count()` | the number of keys, counted by a walk of the table (`#t` is the constant-time length of an array) |
| `copy()` | a shallow copy, with the same metatable |
| `dropFirst(n)`, `dropLast(n)` | a new array without the first or last `n` elements (default 1) |
| `unpack(i, j)` | the elements `i...j` (default `1...#t`) as multiple values |

- Methods that change a table raise an error on a read-only one: a `let`
  table literal ([Constant tables](variables.md#constant-tables)), an
  exported type ([Modules](modules.md)) or a table a host made read-only.
- `Array(repeating: v, count: n)` is a new array of `n` copies of `v` with
  its array part allocated once; `Array(repeating: nil, count: n)` only
  reserves the space.
- Cost: a table method call costs one miss on the table and, for a table
  without a metatable, one cached load from the method table: parity with a
  library call.

Additional standard sequence/dictionary algorithms and shallow contents
comparison are described in [Collections](../library/collections.md). Array
and Dictionary wrappers are absent; Set, Deque and OrderedDictionary remain
optional Foundation types.

## Strings

```swift
let s = "hp: \(hp)/\(maxHp)"
let full = first .. " " .. last
let upper = name.uppercased()           // string methods via the string metatable
let n = #s                         // length in bytes
let c = s.substring(from: 1, to: 1)                // the first byte
```

- Strings are immutable byte sequences. Indexing and `#` are by byte.
- String positions are 1-based and ranges are inclusive:
  `s.substring(from: i, to: j)` is bytes `i` through `j`, and
  `s.firstRange(of: text)` returns the first and last positions of the
  occurrence. Negative positions count from the end (`-1` is
  the last byte).
- `"\(a) x \(b)"` compiles to one interpolation instruction over the pieces
  (`ICAT`), converting each to text as `String(x)` does. Cost: parity with `String(x)` and concatenation, or faster.
- `a .. b .. c` compiles to one concatenation instruction. Cost: parity.
- `s.uppercased()` is a method call that finds `uppercased` through the
  string metatable's method table, with a per-instruction cache. Cost:
  parity. Methods with a fast form (`s.bytes(from: i)`) run through
  `BUILTIN`.
