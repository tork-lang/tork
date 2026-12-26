# Standard library

Every state can open the standard library with `tk_openlibs`, and each
library can be left out of a build ([Embedding Tork](../embedding/README.md)).
Array and string positions are 1-based, ranges are inclusive, and a negative
string position counts from the end. Buffer, bit and file offsets start at 0
([Positions and offsets](#positions-and-offsets)). Error messages number arguments from 1
(`invalid argument #1 to 'setMetatable'`).

Names follow Swift's style: lowerCamelCase functions read as English at the
call site, conversions are type initializers, and a result that leaves its
value unchanged ends in `-ed` or `-ing`. The library's functions take their
arguments in order ([Argument labels](../language/functions.md#argument-labels)),
so labels such as `at:` and `count:` document a call without changing it and
cost nothing. Where Swift has no equivalent
(metatables, coroutines, varargs), the Lua concept keeps its meaning.

| Library | Contents |
|---|---|
| base | `assert error getMetatable next pairs pcall print rawCount rawEqual rawGet rawSet select setMetatable type(of:) typeName(of:) xpcall`, plus `_G` and `_VERSION` (`"Tork 0.2.0"`) |
| type values | `Int`, `Double`, `String`, `Buffer` and `Vector`: initializers and static members ([Type values](#type-values)) |
| string methods | methods of every string ([String methods](#string-methods), with Tork's own pattern matcher); there is no `string` global |
| table methods | methods of every table: `append appendContents contains copy count dropFirst dropLast firstIndex insert isEmpty joined remove removeAll removeFirst removeLast sort sorted unpack` and [sequence/dictionary algorithms](collections.md), plus the global `Array(repeating:count:)` ([Table methods](../language/values.md#table-methods)); there is no `table` global |
| `Bit32` | `arithmeticShiftedRight bitAnd bitNot bitOr bitXor bits(of:at:count:) byteSwapped hasCommonBits leadingZeroBitCount nonzeroBitCount replacingBits(of:with:at:count:) rotatedLeft rotatedRight shiftedLeft shiftedRight trailingZeroBitCount` |
| `Int` | `arithmeticShiftedRight bitAnd bitNot bitOr bitXor bits(of:at:count:) byteSwapped clamped hasCommonBits leadingZeroBitCount nonzeroBitCount remainder replacingBits(of:with:at:count:) rotatedLeft rotatedRight shiftedLeft shiftedRight trailingZeroBitCount unsignedDivide unsignedGreater unsignedGreaterOrEqual unsignedLess unsignedLessOrEqual unsignedRemainder`; arithmetic and ordering are operators ([Values](../language/values.md)) |
| `Vector` | callable float3 constructor; `abs angle ceil clamped cross distance distanceSquared dot floor lerp magnitude magnitudeSquared max min normalized projected reflected sign`, plus `zero`, `one`, `xAxis`, `yAxis`, `zAxis` |
| buffer methods | methods of every buffer ([Buffer methods](#buffer-methods)); there is no `buffer` global |
| `Coroutine` | `close create isYieldable resume running status wrap yield` ([Coroutines](../internals/threads.md#coroutines)) |
| `OS` | `clock date(format:time:) time` |
| `Debug` | `info traceback` |
| `Task` | callable queued constructor; `sleep yield delay spawn isCancelled`, plus reachable compiler support `await`; global `CancellationError`; optional, [Task scheduler](task.md) |

Every library function that the compiler can call through `BUILTIN` has a
register-based fast version and a normal C function version with identical
results ([Builtin calls](../internals/instructions.md#builtin-calls)). A
method with a fast form keeps it: `b.readUInt32(at: o)` and
`s.bytes(from: i)` run through `BUILTIN`
([Builtin calls](../internals/instructions.md#builtin-calls)).

- `OS` has no ambient authority: no files, processes or environment.
  `OS.clock` reads the host's clock (`tk_Callbacks.clock`, a monotonic clock
  in the `tork` command); with no callback it falls back to C's `clock()`.
  `OS.time` reads a date table as UTC.
- The checker's standard definitions (`toolchain/check/types.tork`) declare six
  global effects (`Console`, `Clock`, `DynamicLoad`, `Debug`, `Task`,
  `Coroutine`) and annotate pure value operations with `@pure @bounded`
  ([Attributes, effects and contracts](../language/attributes-effects-contracts.md)).
- `loadString` is not in the runtime library: the host loads code with
  `tk_load`. The `tork` command gives programs a `loadString` built on the
  compiler, and any host that links the compiler can do the same.
- `type(of: x)` gives the primitive type name (`"number"`, `"integer"`,
  `"string"`, `"table"`, `"userdata"`, ...); `typeName(of: x)` gives the
  host's or a class's name when there is one (`__type`), and otherwise the
  primitive name.
- `rawCount(t)` is the length of a table or string without `__len`.

The callable `Int` table also owns the 64-bit bit, unsigned, clamp and
remainder operations listed above. `Int.min` and `Int.max` are noncallable
64-bit integer constants. Select integer minima and maxima with comparisons;
there are no integer min/max functions. Bind each input once before a
comparison when evaluating it has effects, and keep the values as `Int` to
preserve precision above 2^53. `Bit32` remains a distinct 32-bit API over
`Double` values. The removed `integer`, `bit32`, `coroutine`, `debug` and
`utf8` globals have no compatibility aliases. Primitive reflection names
such as `"integer"` are unchanged.

## Positions and offsets

| API | Coordinates |
|---|---|
| Raw arrays | Numeric indices start at 1; sequence algorithms stop at the first nil |
| String byte operations | Byte positions start at 1; ranges are inclusive; a negative position counts from the end |
| String character operations | Decoded Unicode-scalar positions start at 1; `#s` still counts bytes |
| Buffer byte operations | Byte offsets start at 0 |
| Buffer bit operations | Bit offsets start at bit 0 of byte 0 |
| Int and Bit32 bit fields | Bit offsets start at the least significant bit, 0 |
| Foundation.Data | Byte indices start at 0 |
| IO.FileHandle | File offsets start at 0 |

## Math and Vector

All Math functionality belongs to the [Math battery](../batteries/math.md)
and requires `import Math`. `Math.pow` remains removed; use `^`. Math uses
ordinary calls. Groups, channels, timers and streams require
`import Concurrency`; Task stays in stdlib.

`Vector(x, y, z)` creates the existing float3 value with `z = 0` when omitted.
`Vector.normalized` keeps the core zero/float behavior; `Vector.angle` keeps
its optional signed-angle axis; min/max remain variadic. The added
`magnitudeSquared`, `distance`, `distanceSquared`, `projected` and `reflected`
operations retain their former battery algorithms as unique static members.
There are no native-vector instance methods, `Vector.create`, `Vector2` or
`Vector3` alternatives. Use `Vector(1, 1)` for the former 2D one constant;
`Vector.one` has z = 1.

## Type values

`Int`, `Double`, `String`, `Buffer` and `Vector` are globals that convert and create
values. Each is a table whose `__call` runs the plain initializer, and its
other members are static functions and constants. A labeled initializer,
`Int(exactly: x)`, is the static member `Int.exactly(x)`: the compiler
rewrites the call when the callee is the global type name and the first
argument has a label ([Labeled initializers](../language/functions.md#labeled-initializers)).

| Call | Result |
|---|---|
| `Int(x)` | a number truncated toward zero: NaN, an infinity or a value outside `Int.min...Int.max` is the error "cannot convert … to Int"; a string parsed as `Int("42")` (nil when it is not an integer, surrounding white space allowed); an `Int` unchanged |
| `Int(s, radix: b)` | a string in base 2–36 (`Int("ff", radix: 16) == 255i`), nil when it is not an integer |
| `Int(exactly: x)` | `Int?`: nil unless `x` is a whole number in range |
| `Int.min`, `Int.max` | `-9223372036854775808i`, `9223372036854775807i` |
| `Double(x)` | an `Int` converted to the nearest double; a string parsed as a number (nil when it is not one); a number unchanged; nil otherwise |
| `Double(s, radix: b)` | a string read as an integer in base 2–36, nil when it is not one |
| `String(x)` | the text of any value, through `__tostring` when it has one; a buffer gives its bytes |
| `String(format: f, ...)` | `printf`-style formatting: `%d %i %u %c %x %X %o %e %E %f %g %G %q %s %a %A %%` |
| `String(repeating: s, count: n, separator: sep)` | `s` repeated `n` times, with `sep` (default empty) between |
| `String(bytes: ...)` | the string of the given byte values |
| `String(unicodeScalars: ...)` | the UTF-8 string of the given code points |
| `Buffer(s)` | a buffer holding the bytes of string `s` |
| `Buffer(count: n)` | a zero-filled buffer of `n` bytes |
| `Buffer(packing: f, ...)` | the values packed with format `f` (little-endian by default; see `Buffer.packedSize`) |
| `Buffer.packedSize(format: f)` | the size of a fixed-size format |

`Int(x)`, `Int(exactly: x)`, `Double(x)` and `String(x)` run through
`BUILTIN`, with no call frame. At optimization level 2, when the host
declares `Int` a known library (`tkc_Options.knownlibs`, as for library
constants), a constant argument is folded: `Int(35)` is the constant `35i`
and `Int(exactly: 3.5)` is nil.

## String methods

Methods of every string (`s.uppercased()`). A character is a Unicode scalar
(UTF-8 decoded; Tork has no grapheme clusters); invalid UTF-8 counts one
character per byte. `#s` is the length in bytes. Patterns are Tork patterns,
not regular expressions; the methods whose names say "match" take a
pattern, and the others take plain text.

| Method | Result |
|---|---|
| `uppercased()`, `lowercased()` | ASCII case mapping |
| `reversed()` | the characters in reverse order |
| `substring(from: i, to: j)` | bytes `i` through `j` (default the end) |
| `bytes(from: i, to: j)` | the byte values at `i` (default 1) through `j` (default `i`) |
| `firstRange(of: text, from: i)` | start and end byte positions of the first plain occurrence at or after `i` (default 1), or nil |
| `rangeOfFirstMatch(of: pattern, from: i)` | start and end positions of the first match, then its captures, or nil |
| `firstMatch(of: pattern, from: i)` | the captures of the first match (the whole match when the pattern has none), or nil |
| `matches(of: pattern)` | an iterator over the matches' captures, for `for` |
| `replacingMatches(of: pattern, with: r, limit: n)` | the string with matches replaced (`r` a string with `%0`…`%9`, a table or a function), and the number replaced |
| `split(separator: sep)` | the pieces between occurrences of the plain separator (default `","`); an empty separator gives the bytes |
| `count()` | the number of characters |
| `unicodeScalars()` | a table of the code points |
| `byteOffset(ofCharacter: n)` | the byte position where character `n` starts (negative counts from the end), or nil |

All basic string methods are standard and need no import. Opening the
standard string library installs missing `hasPrefix`, `hasSuffix`, `contains`,
`isEmpty`, `trimmed`, `capitalized`, `replacing`, `prefix`, `suffix`,
`dropFirst`, `dropLast`, `characters` and `padding` members while preserving
preexisting host values under those names. Importing Foundation does not
install or replace string methods.

| Method | Result |
|---|---|
| `hasPrefix(p)`, `hasSuffix(p)`, `contains(text)` | plain-text tests, including an empty prefix/suffix/search |
| `isEmpty()` | whether there are no bytes |
| `trimmed()` | removes leading/trailing ASCII white space: space, tab, newline, carriage return, vertical tab and form feed |
| `capitalized()` | first ASCII letter of each whitespace-delimited word in upper case, remaining ASCII letters in lower case |
| `replacing(text, with: r)` | nonoverlapping plain occurrences replaced; an empty search leaves the string unchanged |
| `prefix(n)`, `suffix(n)`, `dropFirst(n)`, `dropLast(n)` | selects/removes decoded scalars; the drop forms default to one |
| `characters()` | a table of scalar strings; invalid bytes are individual characters |
| `padding(toLength: n, withPad: p)` | right-pads with `p` (default space), repeating by scalars, or truncates by scalars; an empty pad raises an error when padding is needed |

These methods preserve the existing ASCII case/whitespace rules and UTF-8
scalar decoding. They do not perform grapheme-cluster segmentation. Byte
positions remain 1-based; Buffer offsets remain 0-based.

`String.characterPattern` is the pattern that matches one UTF-8 character.
It is installed by the UTF-8 component alongside `String.unicodeScalars`.

## Collection algorithms

Raw-table sequence, dictionary and shallow contents operations are described
in [Collections](collections.md). They are standard and need no Foundation
import. Predicates use explicit names, and table equality/lookup remain the
existing language operations.

## Buffer methods

Methods of every buffer (`b.readUInt8(at: 0)`). Offsets are 0-based bytes,
and every access is bounds-checked. Integers are little-endian.

| Method | Result |
|---|---|
| `count()` | the size in bytes |
| `readInt8(at:)` `readUInt8(at:)` `readInt16(at:)` `readUInt16(at:)` `readInt32(at:)` `readUInt32(at:)` | the integer at the offset, as a number |
| `readFloat32(at:)`, `readFloat64(at:)` | the float at the offset |
| `readInt64(at:)` | the 64-bit integer at the offset, as an `Int` |
| `writeInt8(v, at:)` … `writeUInt32(v, at:)`, `writeFloat32(v, at:)`, `writeFloat64(v, at:)`, `writeInt64(v, at:)` | stores `v` at the offset |
| `readString(at: o, count: n)` | `n` bytes at `o` as a string |
| `writeString(s, at: o, count: n)` | the first `n` bytes of `s` (default all) at `o` |
| `readBits(at: o, count: n)`, `writeBits(v, at: o, count: n)` | `n` bits (at most 32) starting at bit offset `o` |
| `copy(from: src, at: o, sourceOffset: so, count: n)` | copies `n` bytes (default the rest of `src`) of `src` from `so` (default 0) to offset `o` |
| `fill(v, at: o, count: n)` | sets `n` bytes (default the rest) from `o` to the byte `v` |
| `unpacked(format: f, at: o)` | the values unpacked with format `f` from offset `o` (default 0), then the offset after them |

## Reference

Generated by `tork doc --definitions toolchain/check/types.tork --fragment`
from the documentation comments of the checker's definition file
([Definition files](../toolchain/doc.md#definition-files)); edit the
comments there, not this section. `s.` names a string method, `b.` a buffer
method and `t.` a table method.

<!-- tork doc begin -->

### TaskHandle.cancel

```swift
@bounded
```

Cancels the task, which ends at its next suspension point.

```swift
let t = Task { await Task.sleep(1) }
t.cancel()
print("cancelled")   // cancelled
```

### print

```swift
@effect(Console)
```

Writes each value as `String(x)` gives it, separated by tabs, and a newline.

**Parameters**

- `values`: The values to write.

```swift
print("a", 1, true)   // a 1 true
```

### type

```swift
@pure
```

Returns the primitive type name of a value.

The names are `"nil"`, `"boolean"`, `"number"`, `"integer"`, `"string"`,
`"table"`, `"function"`, `"vector"`, `"buffer"`, `"thread"` and `"userdata"`.

**Parameters**

- `value`: The value, written `type(of: value)`.

**Returns:** The type's name.

```swift
print(type(of: 1), type(of: 1i), type(of: "a"))   // number integer string
```

### typeName

```swift
@pure
```

Returns a value's type name, preferring the host's or a class's name.

**Parameters**

- `value`: The value, written `typeName(of: value)`.

**Returns:** The `__type` name when the value's metatable has one, and
  otherwise the primitive name `type(of:)` gives.

```swift
print(typeName(of: setMetatable([:], [__type: "Point"])))   // Point
```

### assert

```swift
@bounded
```

Returns its first argument when it is neither nil nor false, and raises an error otherwise.

**Parameters**

- `value`: The value to test.
- `message`: The error to raise; `"assertion failed"` when omitted.

**Returns:** Every argument.
**Throws:** `message` when `value` is nil or false.

```swift
print(assert(5, "not five"))   // 5 not five
```

### error

```swift
@bounded
```

Raises an error with any value as its message.

A string message gets the position of the call `level` frames up (1, the
default, is the function that calls `error`; 0 adds no position).

**Parameters**

- `message`: The error value.
- `level`: Which caller's position to add to a string message.

**Throws:** `message`, always.

```swift
let (ok, e) = pcall({ error("bad", 0) })
print(ok, e)   // false bad
```

### pcall

```swift
let pcall: (Any, Any...) -> (Bool, Any...)
```

Calls a function in protected mode, catching any error.

**Parameters**

- `f`: The function to call.
- `arguments`: The arguments to pass to it.

**Returns:** `true` and the function's results, or `false` and the error.

```swift
print(pcall({ (x) in x * 2 }, 21))   // true 42
```

### xpcall

```swift
let xpcall: (Any, Any, Any...) -> (Bool, Any...)
```

Calls a function in protected mode, passing any error to a handler.

**Parameters**

- `f`: The function to call.
- `handler`: Called with the error; its result replaces it.
- `arguments`: The arguments to pass to `f`.

**Returns:** `true` and the function's results, or `false` and the handler's result.

```swift
print(xpcall({ error("x", 0) }, { (e) in "handled " .. e }))   // false handled x
```

### select

```swift
@pure
```

Returns the arguments from a position on, or their count.

**Parameters**

- `index`: A position (negative counts from the end), or `"#"`.
- `arguments`: The values to select from.

**Returns:** The arguments from `index` on, or their number for `"#"`.
**Throws:** An error when `index` is 0 or before the first argument.

```swift
print(select(2, "a", "b", "c"), select("#", "a", "b"))   // b 2
```

### pairs

```swift
@pure
```

Returns an iterator over every key and value of a table.

The order of hash keys is not part of the language. `for (k, v) in t` does
the same without a call.

**Parameters**

- `table`: The table to iterate.

**Returns:** `next`, the table and nil, for a generic `for`.

```swift
var n = 0
for (k, v) in pairs([a: 1, b: 2]) { n += v }
print(n)   // 3
```

### next

```swift
@pure
```

Returns the key after a key in a table's traversal, and its value.

**Parameters**

- `table`: The table to traverse.
- `key`: The key to continue after; nil starts the traversal.

**Returns:** The next key and its value, or nil at the end.

```swift
print(next([x: 1]))   // x 1
```

### rawGet

```swift
@pure
```

Reads a table's key without calling `__index`.

**Parameters**

- `table`: The table to read.
- `key`: The key.

**Returns:** The stored value, or nil.

```swift
let t = setMetatable([:], [__index: { (t, k) in 1 }])
print(t.x, rawGet(t, "x"))   // 1 nil
```

### rawSet

```swift
@discardableResult
```

Writes a table's key without calling `__newindex`.

**Parameters**

- `table`: The table to write.
- `key`: The key, not nil or NaN.
- `value`: The value to store.

**Returns:** The table.
**Throws:** An error when the table is frozen.

```swift
let t = rawSet([:], "x", 5)
print(t.x)   // 5
```

### rawEqual

```swift
@pure
```

Compares two values without calling `__eq`.

**Parameters**

- `a`: The first value.
- `b`: The second value.

**Returns:** Whether they are the same value.

```swift
print(rawEqual([:], [:]), rawEqual("a", "a"))   // false true
```

### rawCount

```swift
@pure
```

Returns the length of a table or string without calling `__len`.

**Parameters**

- `value`: A table or a string.

**Returns:** The border of the table's array part, or the string's bytes.

```swift
print(rawCount([1, 2, 3]), rawCount("abcd"))   // 3 4
```

### setMetatable

```swift
@discardableResult
```

Sets a table's metatable and returns the table.

**Parameters**

- `table`: The table.
- `metatable`: The new metatable, or nil to remove it.

**Returns:** The table.
**Throws:** An error when the current metatable has `__metatable` (it is protected).

```swift
let t = setMetatable([:], [__index: [x: 1]])
print(t.x)   // 1
```

### getMetatable

```swift
@pure
```

Returns a value's metatable.

**Parameters**

- `value`: Any value.

**Returns:** Its metatable's `__metatable` field when it has one, the metatable
  otherwise, or nil.

```swift
print(getMetatable([:]))   // nil
```

### require

```swift
@effect(DynamicLoad)
```

Loads a module once and returns what it exports.

**Parameters**

- `name`: The module's name or path.

**Returns:** The module's table or returned value, the same on later calls.
**Throws:** An error when the module cannot be found or fails to load.

```swift
print(type(of: require("Foundation")))   // table
```

### loadString

```swift
@effect(DynamicLoad)
```

Compiles source text into a function, in the `tork` command.

The runtime library has no compiler; hosts that link one can give programs
the same function.

**Parameters**

- `source`: The Tork source.
- `chunkName`: The name in error messages; `"=(load)"` when omitted.

**Returns:** The function, or nil and the compiler's message.

```swift
let f = loadString("return 1 + 1")
print(f())   // 2
```

### Array

```swift
@pure
```

Returns an array of `count` copies of a value, written `Array(repeating: v, count: n)`.

**Parameters**

- `value`: The element.
- `count`: The number of elements.

**Returns:** The new array.
**Complexity:** O(count).

```swift
print(Array(repeating: 0, count: 3).joined(separator: ","))   // 0,0,0
```

### _G

```swift
let _G: Any
```

The table of global variables.

### _VERSION

```swift
let _VERSION: String
```

The release's name, `"Tork 0.2.0"`.

```swift
print(_VERSION)   // Tork 0.2.0
```

### Task

```swift
@discardableResult @bounded @effect(Task) let Task: ((Function, Any...) -> TaskHandle)
```

Starts a task that runs a closure concurrently, written `Task { ... }`.

**Parameters**

- `body`: The task's closure, an async context.

**Returns:** The task's handle.

```swift
let t = Task { 42 }
Task { print(await t) }   // 42
```

### Task.await

```swift
@effect(Task) await: (Any...) -> (Any...)
```

Reachable compiler support for await syntax. Ordinary source uses await.

**Parameters**

- `tasks`: One or more task handles.

**Returns:** Each task's results.
**Throws:** A task's error.

```swift
let t = Task { 7 }
Task { print(await t) }   // 7
```

### Task.delay

```swift
@discardableResult @bounded @effect(Task, Clock) delay: (Double, Function, Any...) -> TaskHandle
```

Runs a function as a task after a time.

**Parameters**

- `seconds`: The delay.
- `f`: The function.
- `arguments`: Its arguments.

**Returns:** The task's handle.

```swift
let t = Task.delay(0, { })
print(type(of: t))   // table
```

### Task.isCancelled

```swift
@bounded @effect(Task) isCancelled: () -> Bool
```

Returns whether the running task was cancelled.

**Returns:** Whether `cancel` was called on it.

```swift
print(Task.isCancelled())   // false
```

### Task.sleep

```swift
@discardableResult @effect(Task, Clock) sleep: (Double) async -> Double
```

Suspends the running task for a time, written `await Task.sleep(s)`.

**Parameters**

- `seconds`: The time to sleep.

**Returns:** The seconds slept.
**Throws:** `CancellationError` when the task is cancelled while it sleeps.

```swift
Task { let s = await Task.sleep(0); print(s >= 0) }   // true
```

### Task.spawn

```swift
@discardableResult @bounded @effect(Task) spawn: (Function, Any...) -> TaskHandle
```

Runs a function as a task now, until it first suspends.

**Parameters**

- `f`: The function.
- `arguments`: Its arguments.

**Returns:** The task's handle.

```swift
Task.spawn({ (x) in print(x) }, "first")   // first
```

### Task.yield

```swift
@effect(Task) yield: () async -> ()
```

Lets the other ready tasks run, written `await Task.yield()`.

```swift
Task { await Task.yield(); print("resumed") }   // resumed
```

### CancellationError

```swift
@pure
```

The error a cancelled task raises at its next suspension point.

### Int

```swift
@pure @bounded let Int: ((Int) -> Int) & ((Double) -> Int) & ((Any, radix: Double?) -> Int?)
```

Converts a value to an integer: `Int(x)`.

A number is truncated toward zero, a string is parsed (in base `radix`, 2
to 36, when given), and an integer is unchanged.

**Parameters**

- `value`: A number, a string or an `Int`.
- `radix`: The base of a string; 10 when omitted.

**Returns:** The integer, or nil for a string that is not one.
**Throws:** "cannot convert … to Int" for NaN, an infinity or a number outside
  `Int.min...Int.max`.

```swift
print(Int(3.7), Int(-3.7), Int("42"), Int("ff", radix: 16))   // 3 -3 42 255
```

### Int.arithmeticShiftedRight

```swift
@pure @bounded arithmeticShiftedRight: (Int, by: Int) -> Int
```

Shifts right, copying the sign bit, written `Int.arithmeticShiftedRight(x, by: n)`.

**Parameters**

- `x`: The value, as a signed 64-bit integer.
- `by`: The distance; a negative distance shifts left.

**Returns:** The shifted value.

```swift
print(Int.arithmeticShiftedRight(-8i, by: 1i))   // -4
```

### Int.bitAnd

```swift
@pure @bounded bitAnd: (Int...) -> Int
```

Returns the bitwise and of its arguments.

**Parameters**

- `values`: One or more values.

**Returns:** The bits set in every value.

```swift
print(Int.bitAnd(12i, 10i))   // 8
```

### Int.bitNot

```swift
@pure @bounded bitNot: (Int) -> Int
```

Returns the bitwise complement.

**Parameters**

- `x`: The value.

**Returns:** Every bit flipped.

```swift
print(Int.bitNot(0i))   // -1
```

### Int.bitOr

```swift
@pure @bounded bitOr: (Int...) -> Int
```

Returns the bitwise or of its arguments.

**Parameters**

- `values`: One or more values.

**Returns:** The bits set in any value.

```swift
print(Int.bitOr(1i, 2i))   // 3
```

### Int.bitXor

```swift
@pure @bounded bitXor: (Int...) -> Int
```

Returns the bitwise exclusive or of its arguments.

**Parameters**

- `values`: One or more values.

**Returns:** The bits set in an odd number of values.

```swift
print(Int.bitXor(5i, 3i))   // 6
```

### Int.bits

```swift
@pure @bounded bits: (of: Int, at: Int, count: Int?) -> Int
```

Returns a field of bits, written `Int.bits(of: x, at: field, count: width)`.

**Parameters**

- `of`: The value.
- `at`: The first bit, from 0.
- `count`: The number of bits; 1 when omitted.

**Returns:** The field, shifted down to bit 0.
**Throws:** An error when the field is outside the value's 64 bits.

```swift
print(Int.bits(of: 0xA5i, at: 4i, count: 4i))   // 10
```

### Int.byteSwapped

```swift
@pure @bounded byteSwapped: (Int) -> Int
```

Returns the value with its bytes in reverse order.

**Parameters**

- `x`: The value.

**Returns:** The swapped value.

```swift
print(Int.byteSwapped(1i))   // 72057594037927936
```

### Int.clamped

```swift
@pure @bounded @requires(min <= max) @ensures(result >= min && result <= max) clamped: (Int, min: Int, max: Int) -> Int
```

Returns an integer limited to a range.

**Parameters**

- `x`: The integer.
- `min`: The lower bound.
- `max`: The upper bound, not less than `min`.

**Returns:** `x` limited to `min...max`.
**Throws:** An error when `max` is less than `min`.

```swift
print(Int.clamped(9i, 0i, 5i))   // 5
```

### Int.hasCommonBits

```swift
@pure @bounded hasCommonBits: (Int...) -> Bool
```

Returns whether its arguments have a bit set in all of them.

**Parameters**

- `values`: One or more values.

**Returns:** Whether their bitwise and is not 0.

```swift
print(Int.hasCommonBits(3i, 2i), Int.hasCommonBits(1i, 2i))   // true false
```

### Int.leadingZeroBitCount

```swift
@pure @bounded @ensures(result >= 0) leadingZeroBitCount: (Int) -> Int
```

Returns the number of zero bits before the highest set bit.

**Parameters**

- `x`: The value.

**Returns:** From 0 through 64.

```swift
print(Int.leadingZeroBitCount(1i))   // 63
```

### Int.nonzeroBitCount

```swift
@pure @bounded @ensures(result >= 0) nonzeroBitCount: (Int) -> Int
```

Returns the number of 1 bits in the 64-bit representation.

**Parameters**

- `x`: The value.

**Returns:** From 0 through 64.

```swift
print(Int.nonzeroBitCount(0xA5i))   // 4
```

### Int.remainder

```swift
@pure @bounded remainder: (Int, Int) -> Int
```

Returns the remainder of a division truncated toward zero, with the dividend's sign.

`%` takes the divisor's sign instead.

**Parameters**

- `a`: The dividend.
- `b`: The divisor, not 0.

**Returns:** The remainder.
**Throws:** "division by zero" when `b` is 0.

```swift
print(Int.remainder(-7i, 2i), -7i % 2i)   // -1 1
```

### Int.replacingBits

```swift
@pure @bounded replacingBits: (of: Int, with: Int, at: Int, count: Int?) -> Int
```

Returns a value with a field of bits replaced, written `Int.replacingBits(of: x, with: v, at: field, count: width)`.

**Parameters**

- `of`: The value.
- `with`: The new field's bits.
- `at`: The first bit, from 0.
- `count`: The number of bits; 1 when omitted.

**Returns:** The new value.
**Throws:** An error when the field is outside the value's 64 bits.

```swift
print(Int.replacingBits(of: 0i, with: 15i, at: 4i, count: 4i))   // 240
```

### Int.rotatedLeft

```swift
@pure @bounded rotatedLeft: (Int, by: Int) -> Int
```

Rotates bits left, written `Int.rotatedLeft(x, by: n)`.

**Parameters**

- `x`: The value.
- `by`: The distance.

**Returns:** The rotated value.

```swift
print(Int.rotatedLeft(1i, by: 4i))   // 16
```

### Int.rotatedRight

```swift
@pure @bounded rotatedRight: (Int, by: Int) -> Int
```

Rotates bits right, written `Int.rotatedRight(x, by: n)`.

**Parameters**

- `x`: The value.
- `by`: The distance.

**Returns:** The rotated value.

```swift
print(Int.rotatedRight(16i, by: 4i))   // 1
```

### Int.shiftedLeft

```swift
@pure @bounded shiftedLeft: (Int, by: Int) -> Int
```

Shifts bits left, filling with zeros, written `Int.shiftedLeft(x, by: n)`.

**Parameters**

- `x`: The value.
- `by`: The distance; a negative distance shifts right.

**Returns:** The shifted value; 0 for a distance of 64 or more.

```swift
print(Int.shiftedLeft(1i, by: 4i))   // 16
```

### Int.shiftedRight

```swift
@pure @bounded shiftedRight: (Int, by: Int) -> Int
```

Shifts bits right, filling with zeros, written `Int.shiftedRight(x, by: n)`.

**Parameters**

- `x`: The value.
- `by`: The distance; a negative distance shifts left.

**Returns:** The shifted value; 0 for a distance of 64 or more.

```swift
print(Int.shiftedRight(16i, by: 4i))   // 1
```

### Int.trailingZeroBitCount

```swift
@pure @bounded @ensures(result >= 0) trailingZeroBitCount: (Int) -> Int
```

Returns the number of zero bits below the lowest set bit.

**Parameters**

- `x`: The value.

**Returns:** From 0 through 64.

```swift
print(Int.trailingZeroBitCount(8i))   // 3
```

### Int.unsignedDivide

```swift
@pure @bounded unsignedDivide: (Int, Int) -> Int
```

Returns the unsigned quotient, reading both integers as unsigned 64-bit values.

**Parameters**

- `a`: The dividend.
- `b`: The divisor, not 0.

**Returns:** The result.
**Throws:** "division by zero" when `b` is 0.

```swift
print(Int.unsignedDivide(-1i, 2i))   // 9223372036854775807
```

### Int.unsignedGreater

```swift
@pure @bounded unsignedGreater: (Int, Int) -> Bool
```

Compares two integers as unsigned 64-bit values: `a > b`.

**Parameters**

- `a`: The first integer.
- `b`: The second integer.

**Returns:** The comparison's result.

```swift
print(Int.unsignedGreater(-1i, 1i))   // true
```

### Int.unsignedGreaterOrEqual

```swift
@pure @bounded unsignedGreaterOrEqual: (Int, Int) -> Bool
```

Compares two integers as unsigned 64-bit values: `a >= b`.

**Parameters**

- `a`: The first integer.
- `b`: The second integer.

**Returns:** The comparison's result.

```swift
print(Int.unsignedGreaterOrEqual(-1i, 1i))   // true
```

### Int.unsignedLess

```swift
@pure @bounded unsignedLess: (Int, Int) -> Bool
```

Compares two integers as unsigned 64-bit values: `a < b`.

**Parameters**

- `a`: The first integer.
- `b`: The second integer.

**Returns:** The comparison's result.

```swift
print(Int.unsignedLess(-1i, 1i))   // false
```

### Int.unsignedLessOrEqual

```swift
@pure @bounded unsignedLessOrEqual: (Int, Int) -> Bool
```

Compares two integers as unsigned 64-bit values: `a <= b`.

**Parameters**

- `a`: The first integer.
- `b`: The second integer.

**Returns:** The comparison's result.

```swift
print(Int.unsignedLessOrEqual(-1i, 1i))   // false
```

### Int.unsignedRemainder

```swift
@pure @bounded unsignedRemainder: (Int, Int) -> Int
```

Returns the unsigned remainder, reading both integers as unsigned 64-bit values.

**Parameters**

- `a`: The dividend.
- `b`: The divisor, not 0.

**Returns:** The result.
**Throws:** "division by zero" when `b` is 0.

```swift
print(Int.unsignedRemainder(-1i, 10i))   // 5
```

### Int.exactly

```swift
@pure @bounded exactly: (Double) -> Int?
```

Returns the integer equal to a number, written `Int(exactly: x)`.

**Parameters**

- `value`: The number.

**Returns:** The integer, or nil unless `value` is a whole number in range.

```swift
print(Int(exactly: 3.0), Int(exactly: 3.5))   // 3 nil
```

### Int.max

```swift
max: Int
```

The largest integer, 2^63 - 1.

```swift
print(Int.max)   // 9223372036854775807
```

### Int.min

```swift
min: Int
```

The smallest integer, -2^63.

```swift
print(Int.min)   // -9223372036854775808
```

### Double

```swift
@pure
```

Converts a value to a number: `Double(x)`.

An integer becomes the nearest number, a number is unchanged, and a string
is parsed (as an integer in base `radix`, 2 to 36, when given).

**Parameters**

- `value`: An `Int`, a number or a string.
- `radix`: The base of a string's integer.

**Returns:** The number, or nil when the value is not one.

```swift
print(Double(5i), Double("3.25"), Double("ff", radix: 16), Double("x"))   // 5 3.25 255 nil
```

### String

```swift
@pure @bounded let String: ((Any...) -> String)
```

Converts a value to text: `String(x)`.

A value with a `__tostring` metamethod gives what it returns; a buffer gives
its bytes.

**Parameters**

- `value`: Any value.

**Returns:** The text.

```swift
print(String(5i) .. String(2.5) .. String(nil))   // 52.5nil
```

### String.characterPattern

```swift
characterPattern: String
```

A Tork pattern that matches one UTF-8 character.

```swift
var n = 0
for c in "héllo".matches(of: String.characterPattern) { n += 1 }
print(n)   // 5
```

### String.bytes

```swift
@pure @bounded bytes: (Double...) -> String
```

Returns the string of the given byte values, written `String(bytes: ...)`.

**Parameters**

- `bytes`: Numbers from 0 through 255.

**Returns:** The string.
**Throws:** An error for a value outside 0...255.

```swift
print(String(bytes: 72, 105))   // Hi
```

### String.format

```swift
@pure @bounded format: (String, Any...) -> String
```

Formats values with a printf-style format, written `String(format: f, ...)`.

The conversions are `%d %i %u %c %x %X %o %e %E %f %g %G %q %s %a %A %%`,
with the usual flags, width and precision.

**Parameters**

- `format`: The format.
- `values`: The values for its conversions.

**Returns:** The formatted text.
**Throws:** An error for an unknown conversion or a missing value.

```swift
print(String(format: "%03d|%.2f|%s", 7, 3.14159, "x"))   // 007|3.14|x
```

### String.repeating

```swift
@pure @bounded repeating: (String, count: Double, separator: String?) -> String
```

Returns a string repeated, written `String(repeating: s, count: n, separator: sep)`.

**Parameters**

- `string`: The text to repeat.
- `count`: The number of copies; 0 or less gives the empty string.
- `separator`: The text between copies; empty when omitted.

**Returns:** The new string.
**Throws:** An error when the result would be too large.
**Complexity:** O(n) in the length of the result.

```swift
print(String(repeating: "ab", count: 3, separator: "-"))   // ab-ab-ab
```

### String.unicodeScalars

```swift
@pure @bounded unicodeScalars: (Double...) -> String
```

Returns the UTF-8 string of code points, written `String(unicodeScalars: ...)`.

**Parameters**

- `scalars`: Code points from 0 through 0x10FFFF.

**Returns:** The string.
**Throws:** An error for a value out of range.

```swift
print(String(unicodeScalars: 72, 233))   // Hé
```

### Buffer

```swift
@pure @bounded let Buffer: ((String) -> Buffer)
```

Returns a buffer holding a string's bytes: `Buffer(s)`.

**Parameters**

- `string`: The bytes.

**Returns:** The new buffer.

```swift
print(Buffer("abc").count())   // 3
```

### Buffer.count

```swift
@pure @bounded @effect(Alloc) count: (Double) -> Buffer
```

Returns a zero-filled buffer, written `Buffer(count: n)`.

**Parameters**

- `count`: The size in bytes.

**Returns:** The new buffer.
**Throws:** An error for a negative size.

```swift
print(Buffer(count: 4).readUInt32(at: 0))   // 0
```

### Buffer.packedSize

```swift
@pure @bounded @ensures(result >= 0) packedSize: (format: String) -> Double
```

Returns the size of a fixed-size packing format, written `Buffer.packedSize(format: f)`.

**Parameters**

- `format`: A packing format with no variable-length items.

**Returns:** The size in bytes.
**Throws:** An error for a variable-length format.

```swift
print(Buffer.packedSize(format: "<i4d"))   // 12
```

### Buffer.packing

```swift
@pure @bounded @effect(Alloc) packing: (String, Any...) -> Buffer
```

Packs values into a buffer, written `Buffer(packing: f, ...)`.

The format has an item per value (`b B h H i[n] I[n] l L j J f d n s[n] z x
c[n]`) and settings (`< > = ! [n]`).

**Parameters**

- `format`: The packing format.
- `values`: The values for its items.

**Returns:** The new buffer; `b.unpacked(format:)` reads it back.
**Throws:** An error for a bad format or a value that does not fit.

```swift
print(Buffer(packing: "<i2i2", 1, 2).count())   // 4
```

### s.hasPrefix

```swift
@pure @bounded hasPrefix: (String, String) -> Bool
```

Returns whether the string starts with plain text.

**Parameters**

- `p`: The prefix.

**Returns:** Whether it starts with `p`.

```swift
print("tork.c".hasPrefix("tork"))   // true
```

### s.hasSuffix

```swift
@pure @bounded hasSuffix: (String, String) -> Bool
```

Returns whether the string ends with plain text.

**Parameters**

- `p`: The suffix.

**Returns:** Whether it ends with `p`.

```swift
print("tork.c".hasSuffix(".c"))   // true
```

### s.contains

```swift
@pure @bounded contains: (String, String) -> Bool
```

Returns whether plain text occurs in the string; it is not a pattern.

**Parameters**

- `text`: The text to find.

**Returns:** Whether it occurs.

```swift
print("a.b".contains("."), "ab".contains("."))   // true false
```

### s.isEmpty

```swift
@pure @bounded isEmpty: (String) -> Bool
```

Returns whether the string has no bytes.

**Returns:** Whether `#s == 0`.

```swift
print("".isEmpty(), " ".isEmpty())   // true false
```

### s.trimmed

```swift
@pure @bounded trimmed: (String) -> String
```

Returns the string without leading and trailing white space (space, tab, `\n`, `\r`, `\v`, `\f`).

**Returns:** The trimmed string.

```swift
print("[" .. "  x y  ".trimmed() .. "]")   // [x y]
```

### s.capitalized

```swift
@pure @bounded capitalized: (String) -> String
```

Returns the string with the first ASCII letter of each word in upper case and the rest in lower case.

A word is a run of characters other than white space.

**Returns:** The new string.

```swift
print("hello wörld".capitalized())   // Hello Wörld
```

### s.replacing

```swift
@pure @bounded replacing: (String, String, with: String) -> String
```

Returns the string with every plain occurrence of text replaced, written `s.replacing(text, with: r)`.

**Parameters**

- `text`: The plain text to find; an empty search leaves the string unchanged.
- `with`: Its replacement.

**Returns:** The new string.
**Complexity:** O(n) in the length of the string.

```swift
print("1.2.3".replacing(".", with: "%"))   // 1%2%3
```

### s.prefix

```swift
@pure @bounded prefix: (String, Double) -> String
```

Returns the first characters.

**Parameters**

- `n`: How many characters.

**Returns:** The prefix, all of the string when it is shorter.

```swift
print("añ€😀b".prefix(3))   // añ€
```

### s.suffix

```swift
@pure @bounded suffix: (String, Double) -> String
```

Returns the last characters.

**Parameters**

- `n`: How many characters.

**Returns:** The suffix, all of the string when it is shorter.

```swift
print("añ€😀b".suffix(2))   // 😀b
```

### s.dropFirst

```swift
@pure @bounded dropFirst: (String, Double?) -> String
```

Returns the string without its first characters.

**Parameters**

- `n`: How many characters; 1 when omitted.

**Returns:** The rest.

```swift
print("añ€".dropFirst())   // ñ€
```

### s.dropLast

```swift
@pure @bounded dropLast: (String, Double?) -> String
```

Returns the string without its last characters.

**Parameters**

- `n`: How many characters; 1 when omitted.

**Returns:** The rest.

```swift
print("añ€".dropLast(2))   // a
```

### s.characters

```swift
@pure @bounded characters: (String) -> [String]
```

Returns the characters as strings.

**Returns:** An array of the characters.
**Complexity:** O(n) in the length of the string.

```swift
print("añ€".characters().joined(separator: "|"))   // a|ñ|€
```

### s.padding

```swift
@pure @bounded padding: (String, toLength: Double, withPad: String?) -> String
```

Returns the string padded on the right or truncated to a length in characters, written `s.padding(toLength: n, withPad: p)`.

**Parameters**

- `toLength`: The length in characters.
- `withPad`: The text to pad with, repeated; `" "` when omitted.

**Returns:** The new string.
**Throws:** An error for an empty pad.

```swift
print("ab".padding(toLength: 5, withPad: "-="))   // ab-=-
```

### s.byteOffset

```swift
@pure @bounded byteOffset: (String, ofCharacter: Double, from: Double?) -> Double?
```

Returns where a character starts, written `s.byteOffset(ofCharacter: n)`.

**Parameters**

- `ofCharacter`: The character's position; a negative position counts from the end.
- `from`: Optional starting byte position; 1 (or `#s + 1` for negative `ofCharacter`) when omitted.

**Returns:** Its first byte's position, or nil when there is no such character.

```swift
print("héllo".byteOffset(ofCharacter: 3))   // 4
```

### s.bytes

```swift
@pure @bounded bytes: (String, from: Double?, to: Double?) -> (Double...)
```

Returns the byte values of a range, written `s.bytes(from: i, to: j)`.

**Parameters**

- `from`: The first position; 1 when omitted.
- `to`: The last position; `from` when omitted.

**Returns:** The bytes, as numbers, or nothing for an empty range.

```swift
print("ABC".bytes(from: 1, to: 3))   // 65 66 67
```

### s.count

```swift
@pure @bounded @ensures(result >= 0) count: (String) -> Double
```

Returns the number of characters.

A character is a UTF-8 scalar, or one byte of invalid UTF-8; `#s` is the
number of bytes.

**Returns:** The count.
**Complexity:** O(n) in the length of the string.

```swift
print("héllo".count(), #("héllo"))   // 5 6
```

### s.firstMatch

```swift
@pure @bounded firstMatch: (String, of: String, from: Double?) -> (String?, String...)
```

Returns the captures of the first match of a pattern, written `s.firstMatch(of: pattern, from: i)`.

**Parameters**

- `of`: A Tork pattern.
- `from`: The position to start at; 1 when omitted.

**Returns:** The captures, or the whole match when the pattern has none, or nil.
**Throws:** An error when `of` is malformed.

```swift
print("key=val".firstMatch(of: "(%w+)=(%w+)"))   // key val
```

### s.firstRange

```swift
@pure @bounded firstRange: (String, of: String, from: Double?) -> (Double?, Double?)
```

Returns where plain text first occurs, written `s.firstRange(of: text, from: i)`.

**Parameters**

- `of`: The text to find, with no pattern characters.
- `from`: The position to start at; 1 when omitted.

**Returns:** The first and last positions, or nil.
**Complexity:** O(n * m) in the lengths of the string and the text, at worst.

```swift
print("a.b.c".firstRange(of: "."))   // 2 2
```

### s.lowercased

```swift
@pure @bounded lowercased: (String) -> String
```

Returns the string with ASCII letters in lower case.

**Returns:** The new string.

```swift
print("Hello".lowercased())   // hello
```

### s.matches

```swift
@pure @bounded matches: (String, of: String) -> (() -> (String...))
```

Returns an iterator over the matches of a pattern, written `s.matches(of: pattern)`.

**Parameters**

- `of`: A Tork pattern.

**Returns:** An iterator for `for` that gives each match's captures.
**Throws:** An error when `of` is malformed.

```swift
var words = []
for w in "a b c".matches(of: "%a") { words.append(w) }
print(words.joined(separator: ","))   // a,b,c
```

### s.rangeOfFirstMatch

```swift
@pure @bounded rangeOfFirstMatch: (String, of: String, from: Double?) -> (Double?, Double?, String...)
```

Returns where a pattern first matches, written `s.rangeOfFirstMatch(of: pattern, from: i)`.

**Parameters**

- `of`: A Tork pattern.
- `from`: The position to start at; 1 when omitted.

**Returns:** The first and last positions, then the captures, or nil.
**Throws:** An error when `of` is malformed.

```swift
print("hello world".rangeOfFirstMatch(of: "o%s(%a)"))   // 5 7 w
```

### s.replacingMatches

```swift
replacingMatches: (@pure @bounded (String, of: String, with: String, limit: Double?) -> (String, Double)) & ((String, of: String, with: Any, limit: Double?) -> (String, Double))
```

Returns the string with matches of a pattern replaced, written `s.replacingMatches(of: pattern, with: r, limit: n)`.

`r` is a string, where `%0` is the match and `%1` … `%9` the captures; a
table, read at the first capture; or a function, called with the captures.
A nil or false replacement keeps the match.

**Parameters**

- `pattern`: A Tork pattern.
- `replacement`: The string, table or function.
- `limit`: The most matches to replace; all when omitted.

**Returns:** The new string, and the number of matches replaced.
**Throws:** An error for a malformed pattern or replacement.

```swift
print("a-b-c".replacingMatches(of: "%-", with: "+"))   // a+b+c 2
```

### s.reversed

```swift
@pure @bounded reversed: (String) -> String
```

Returns the characters in reverse order.

**Returns:** The new string.
**Complexity:** O(n) in the length of the string.

```swift
print("héllo".reversed())   // olléh
```

### s.split

```swift
@pure @bounded split: (String, separator: String?) -> [String]
```

Returns the pieces between occurrences of a separator, written `s.split(separator: sep)`.

**Parameters**

- `separator`: Plain text; `","` when omitted, and an empty separator
  gives every byte.

**Returns:** An array of the pieces, with empty pieces kept.
**Complexity:** O(n) in the length of the string.

```swift
print("a,b,,c".split(separator: ",").joined(separator: "|"))   // a|b||c
```

### s.substring

```swift
@pure @bounded substring: (String, from: Double, to: Double?) -> String
```

Returns a range of bytes, written `s.substring(from: i, to: j)`.

**Parameters**

- `from`: The first position; a negative position counts from the end.
- `to`: The last position; the end when omitted.

**Returns:** The bytes from `from` through `to`, inclusive.

```swift
print("hello".substring(from: 2, to: 4), "hello".substring(from: -3))   // ell llo
```

### s.unicodeScalars

```swift
@pure @bounded unicodeScalars: (String) -> [Double]
```

Returns the code points of the characters.

**Returns:** An array of the code points.
**Complexity:** O(n) in the length of the string.

```swift
print("aé".unicodeScalars().joined(separator: " "))   // 97 233
```

### s.uppercased

```swift
@pure @bounded uppercased: (String) -> String
```

Returns the string with ASCII letters in upper case.

**Returns:** The new string.

```swift
print("Hello".uppercased())   // HELLO
```

### t.append

```swift
@bounded @effect(Alloc) append: <V>([V], V) -> ()
```

Adds a value at the end of an array.

**Parameters**

- `value`: The element to add.

**Complexity:** Amortized O(1).

```swift
let xs = [1, 2]
xs.append(3)
print(xs.joined(separator: ","))   // 1,2,3
```

### t.appendContents

```swift
@bounded @effect(Alloc) appendContents: <V>([V], of: [V]) -> ()
```

Adds the elements of another array at the end, written `xs.appendContents(of: ys)`.

**Parameters**

- `other`: The array whose elements to add.

**Complexity:** O(n) in the length of `other`.

```swift
let xs = [1]
xs.appendContents(of: [2, 3])
print(xs.joined(separator: ","))   // 1,2,3
```

### t.contains

```swift
@pure @bounded contains: <V>([V], V) -> Bool
```

Returns whether an array has an element equal to a value.

**Parameters**

- `value`: The value to look for.

**Returns:** Whether some element is equal to it.
**Complexity:** O(n).

```swift
print([1, 2].contains(2), [1, 2].contains(3))   // true false
```

### t.copy

```swift
@pure @bounded @effect(Alloc) copy: <T>(T) -> T
```

Returns a shallow copy of a table, with the same metatable.

**Returns:** The new table.
**Complexity:** O(n) in the number of entries.

```swift
let a = [1, 2]
let b = a.copy()
b.append(3)
print(#a, #b)   // 2 3
```

### t.count

```swift
@pure @bounded @ensures(result >= 0) count: (Table) -> Double
```

Returns the number of entries of a table, array and dictionary parts.

**Returns:** The count.
**Complexity:** O(n).

```swift
print([a: 1, b: 2].count(), [1, 2, 3].count())   // 2 3
```

### t.dropFirst

```swift
@pure @bounded @effect(Alloc) dropFirst: <V>([V], Double?) -> [V]
```

Returns an array without its first elements.

**Parameters**

- `n`: How many to drop; 1 when omitted.

**Returns:** A new array.

```swift
print([1, 2, 3].dropFirst().joined(separator: ","))   // 2,3
```

### t.dropLast

```swift
@pure @bounded @effect(Alloc) dropLast: <V>([V], Double?) -> [V]
```

Returns an array without its last elements.

**Parameters**

- `n`: How many to drop; 1 when omitted.

**Returns:** A new array.

```swift
print([1, 2, 3].dropLast(2).joined(separator: ","))   // 1
```

### t.firstIndex

```swift
@pure @bounded firstIndex: <V>([V], of: V) -> Double?
```

Returns the position of the first element equal to a value, written `xs.firstIndex(of: v)`.

**Parameters**

- `value`: The value to look for.

**Returns:** Its position, or nil.
**Complexity:** O(n).

```swift
print(["a", "b"].firstIndex(of: "b"))   // 2
```

### t.insert

```swift
@bounded @effect(Alloc) insert: <V>([V], V, at: Double) -> ()
```

Inserts a value at a position, written `xs.insert(v, at: i)`.

**Parameters**

- `value`: The element to insert.
- `index`: Its position, from 1 through `#xs + 1`.

**Throws:** An error for a position out of range.
**Complexity:** O(n).

```swift
let xs = [1, 3]
xs.insert(2, at: 2)
print(xs.joined(separator: ","))   // 1,2,3
```

### t.isEmpty

```swift
@pure @bounded isEmpty: (Table) -> Bool
```

Returns whether a table has no entries.

**Returns:** Whether it is empty.

```swift
print([:].isEmpty(), [1].isEmpty())   // true false
```

### t.joined

```swift
@pure @bounded @effect(Alloc) joined: ([Any], separator: String?) -> String
```

Returns the elements' text joined, written `xs.joined(separator: sep)`.

**Parameters**

- `separator`: The text between elements; empty when omitted.

**Returns:** The joined text.
**Complexity:** O(n) in the length of the result.

```swift
print([1, 2, 3].joined(separator: "-"))   // 1-2-3
```

### t.remove

```swift
@discardableResult @bounded remove: <V>([V], at: Double) -> V
```

Removes and returns the element at a position, written `xs.remove(at: i)`.

**Parameters**

- `index`: The position, from 1 through `#xs`.

**Returns:** The removed element.
**Throws:** An error for a position out of range.
**Complexity:** O(n).

```swift
let xs = [1, 2, 3]
print(xs.remove(at: 2), #xs)   // 2 2
```

### t.removeAll

```swift
@bounded removeAll: (Table) -> ()
```

Removes every entry of a table, keeping its metatable.

```swift
let t = [1, 2]
t.removeAll()
print(#t)   // 0
```

### t.removeFirst

```swift
@discardableResult @bounded removeFirst: <V>([V]) -> V
```

Removes and returns the first element.

**Returns:** The removed element.
**Throws:** An error when the array is empty.
**Complexity:** O(n).

```swift
let xs = [1, 2]
print(xs.removeFirst(), #xs)   // 1 1
```

### t.removeLast

```swift
@discardableResult @bounded removeLast: <V>([V]) -> V
```

Removes and returns the last element.

**Returns:** The removed element.
**Throws:** An error when the array is empty.

```swift
let xs = [1, 2]
print(xs.removeLast(), #xs)   // 2 1
```

### t.sort

```swift
sort: <V>([V], by: ((V, V) -> Bool)?) -> ()
```

Sorts an array in place, written `xs.sort(by: before)`.

**Parameters**

- `before`: Returns whether its first argument goes first; `<` when omitted.

**Complexity:** O(n log n).

```swift
let xs = [3, 1, 2]
xs.sort()
print(xs.joined(separator: ","))   // 1,2,3
```

### t.sorted

```swift
sorted: <V>([V], by: ((V, V) -> Bool)?) -> [V]
```

Returns a sorted copy of an array, written `xs.sorted(by: before)`.

**Parameters**

- `before`: Returns whether its first argument goes first; `<` when omitted.

**Returns:** The new array.
**Complexity:** O(n log n).

```swift
print([3, 1, 2].sorted(by: { (a, b) in a > b }).joined(separator: ","))   // 3,2,1
```

### t.unpack

```swift
@pure @bounded unpack: <V>([V], from: Double?, to: Double?) -> (V...)
```

Returns elements of an array as separate values.

**Parameters**

- `from`: The first position; 1 when omitted.
- `to`: The last position; `#xs` when omitted.

**Returns:** The elements, one value each.

```swift
print([1, 2, 3].unpack(2, 3))   // 2 3
```

### t.map

```swift
map: <V, U>([V], (V) -> U) -> [U]
```

Returns a new array of transformed sequence elements, retaining indices and nil holes.

**Returns:** The result.

### t.compactMap

```swift
compactMap: <V, U>([V], (V) -> U?) -> [U]
```

Returns a new array of non-nil transformed sequence elements.

**Returns:** The result.

### t.flatMap

```swift
flatMap: <V, U>([V], (V) -> [U]) -> [U]
```

Returns a new array concatenating the sequences returned by the transform.

**Returns:** The result.

### t.filter

```swift
filter: <V>([V], (V) -> Bool) -> [V]
```

Returns a new array of sequence elements accepted by the predicate.

**Returns:** The result.

### t.reduce

```swift
reduce: <V, R>([V], R, (R, V) -> R) -> R
```

Returns the accumulator after each sequence element.

**Returns:** The result.

### t.forEach

```swift
forEach: <V>([V], (V) -> ()) -> ()
```

Calls the callback with each sequence element.

### t.allSatisfy

```swift
allSatisfy: <V>([V], (V) -> Bool) -> Bool
```

Returns whether every sequence element satisfies the predicate.

**Returns:** The result.

### t.first

```swift
@pure @bounded first: <V>([V]) -> V?
```

Returns the first sequence element, or nil.

**Returns:** The result.

### t.last

```swift
@pure @bounded last: <V>([V]) -> V?
```

Returns the last sequence element, or nil.

**Returns:** The result.

### t.lastIndex

```swift
@pure @bounded lastIndex: <V>([V], of: V) -> Double?
```

Returns the last matching sequence position, or nil.

**Returns:** The result.

### t.containsWhere

```swift
containsWhere: <V>([V], (V) -> Bool) -> Bool
```

Returns whether a sequence element satisfies the predicate.

**Returns:** The result.

### t.firstIndexWhere

```swift
firstIndexWhere: <V>([V], (V) -> Bool) -> Double?
```

Returns the first sequence position satisfying the predicate, or nil.

**Returns:** The result.

### t.firstWhere

```swift
firstWhere: <V>([V], (V) -> Bool) -> V?
```

Returns the first sequence element satisfying the predicate, or nil.

**Returns:** The result.

### t.lastIndexWhere

```swift
lastIndexWhere: <V>([V], (V) -> Bool) -> Double?
```

Returns the last sequence position satisfying the predicate, or nil.

**Returns:** The result.

### t.lastWhere

```swift
lastWhere: <V>([V], (V) -> Bool) -> V?
```

Returns the last sequence element satisfying the predicate, or nil.

**Returns:** The result.

### t.reversed

```swift
@pure @bounded reversed: <V>([V]) -> [V]
```

Returns a new array in reverse sequence order.

**Returns:** The result.

### t.keys

```swift
@pure @bounded keys: <K, V>([K: V]) -> [K]
```

Returns a new array of every raw stored key, in unspecified order.

**Returns:** The result.

### t.values

```swift
@pure @bounded values: <K, V>([K: V]) -> [V]
```

Returns a new array of every raw stored value, in unspecified order.

**Returns:** The result.

### t.mapValues

```swift
mapValues: <K, V, U>([K: V], (V) -> U?) -> [K: U]
```

Returns a new raw table of transformed values, retaining keys; nil removes entries.

**Returns:** The result.

### t.filterEntries

```swift
filterEntries: <K, V>([K: V], (K, V) -> Bool) -> [K: V]
```

Returns a new raw table of entries accepted by a key/value predicate.

**Returns:** The result.

### t.forEachEntry

```swift
forEachEntry: <K, V>([K: V], (K, V) -> ()) -> ()
```

Calls the callback with every raw key and value.

### t.merge

```swift
merge: <K, V>([K: V], [K: V], uniquingKeysWith: ((V, V) -> V?)?) -> ()
```

Merges raw entries in place; conflicts use old/new values, defaulting to new.

### t.updateValue

```swift
@discardableResult @bounded updateValue: <K, V>([K: V], V?, forKey: K) -> V?
```

Stores or removes one raw key and returns its previous value.

**Returns:** The result.

### t.removeValue

```swift
@discardableResult @bounded removeValue: <K, V>([K: V], forKey: K) -> V?
```

Removes one raw key and returns its previous value.

**Returns:** The result.

### t.contentsEqual

```swift
@pure @bounded contentsEqual: (Table, Table) -> Bool
```

Compares all raw stored keys and ordinary value equality, without recursive comparison or top-level equality hooks.

**Returns:** The result.

### Coroutine.close

```swift
@discardableResult @bounded @effect(Coroutine) close: (Thread) -> (Bool, Any)
```

Closes a suspended or dead coroutine, ending it.

**Parameters**

- `co`: The coroutine.

**Returns:** `true`, or `false` and the error that ended it.

```swift
let co = Coroutine.create({ Coroutine.yield() })
Coroutine.resume(co)
print(Coroutine.close(co), Coroutine.status(co))   // true dead
```

### Coroutine.create

```swift
@bounded @effect(Coroutine) create: (Function) -> Thread
```

Returns a new coroutine that runs a function.

**Parameters**

- `f`: The coroutine's body.

**Returns:** The suspended coroutine.

```swift
print(Coroutine.status(Coroutine.create({ })))   // suspended
```

### Coroutine.isYieldable

```swift
@bounded @effect(Coroutine) isYieldable: () -> Bool
```

Returns whether the running code can yield.

**Returns:** Whether it runs in a coroutine that can yield here.

```swift
print(Coroutine.isYieldable())   // false
```

### Coroutine.resume

```swift
@discardableResult @effect(Coroutine) resume: (Thread, Any...) -> (Bool, Any...)
```

Starts or continues a coroutine.

**Parameters**

- `co`: The coroutine.
- `values`: Passed to its body, or returned by its `yield`.

**Returns:** `true` and the values it yields or returns, or `false` and its error.

```swift
let co = Coroutine.create({ (x) in Coroutine.yield(x * 2) })
print(Coroutine.resume(co, 21))   // true 42
```

### Coroutine.running

```swift
@bounded @effect(Coroutine) running: () -> Thread?
```

Returns the running coroutine.

**Returns:** The coroutine, or nil in the main code.

```swift
let co = Coroutine.create({ return type(of: Coroutine.running()) })
print(Coroutine.resume(co))   // true thread
```

### Coroutine.status

```swift
@bounded @effect(Coroutine) status: (Thread) -> String
```

Returns a coroutine's state.

**Parameters**

- `co`: The coroutine.

**Returns:** `"running"`, `"suspended"`, `"normal"` or `"dead"`.

```swift
let co = Coroutine.create({ return Coroutine.status(Coroutine.running()) })
print(Coroutine.resume(co))   // true running
```

### Coroutine.wrap

```swift
@bounded @effect(Coroutine) wrap: (Function) -> ((Any...) -> (Any...))
```

Returns a function that resumes a new coroutine, raising its errors.

**Parameters**

- `f`: The coroutine's body.

**Returns:** A function that resumes it and returns what it yields.

```swift
let gen = Coroutine.wrap({ Coroutine.yield(1); Coroutine.yield(2) })
print(gen(), gen())   // 1 2
```

### Coroutine.yield

```swift
@effect(Coroutine) yield: (Any...) -> (Any...)
```

Suspends the running coroutine, returning values to its `resume`.

**Parameters**

- `values`: What `resume` returns.

**Returns:** The values of the next `resume`.

```swift
let co = Coroutine.create({ return Coroutine.yield() })
Coroutine.resume(co)
print(Coroutine.resume(co, "back"))   // true back
```

### Bit32.arithmeticShiftedRight

```swift
@pure @bounded arithmeticShiftedRight: (Double, by: Double) -> Double
```

Shifts right, copying the sign bit, written `Bit32.arithmeticShiftedRight(x, by: n)`.

**Parameters**

- `x`: The value, as a signed 32-bit integer.
- `by`: The distance; a negative distance shifts left.

**Returns:** The shifted value.

```swift
print(Bit32.arithmeticShiftedRight(0x80000000, by: 1))   // 3221225472
```

### Bit32.bitAnd

```swift
@pure @bounded bitAnd: (Double...) -> Double
```

Returns the bitwise and of its arguments.

**Parameters**

- `values`: One or more values.

**Returns:** The bits set in every value.

```swift
print(Bit32.bitAnd(12, 10))   // 8
```

### Bit32.bitNot

```swift
@pure @bounded bitNot: (Double) -> Double
```

Returns the bitwise complement.

**Parameters**

- `x`: The value.

**Returns:** Every bit flipped.

```swift
print(Bit32.bitNot(0))   // 4294967295
```

### Bit32.bitOr

```swift
@pure @bounded bitOr: (Double...) -> Double
```

Returns the bitwise or of its arguments.

**Parameters**

- `values`: One or more values.

**Returns:** The bits set in any value.

```swift
print(Bit32.bitOr(1, 2))   // 3
```

### Bit32.bitXor

```swift
@pure @bounded bitXor: (Double...) -> Double
```

Returns the bitwise exclusive or of its arguments.

**Parameters**

- `values`: One or more values.

**Returns:** The bits set in an odd number of values.

```swift
print(Bit32.bitXor(5, 3))   // 6
```

### Bit32.bits

```swift
@pure @bounded bits: (of: Double, at: Double, count: Double?) -> Double
```

Returns a field of bits, written `Bit32.bits(of: x, at: field, count: width)`.

**Parameters**

- `of`: The value.
- `at`: The first bit, from 0.
- `count`: The number of bits; 1 when omitted.

**Returns:** The field, shifted down to bit 0.
**Throws:** An error when the field is outside the value's 32 bits.

```swift
print(Bit32.bits(of: 0xA5, at: 4, count: 4))   // 10
```

### Bit32.byteSwapped

```swift
@pure @bounded byteSwapped: (Double) -> Double
```

Returns the value with its bytes in reverse order.

**Parameters**

- `x`: The value.

**Returns:** The swapped value.

```swift
print(Bit32.byteSwapped(1))   // 16777216
```

### Bit32.hasCommonBits

```swift
@pure @bounded hasCommonBits: (Double...) -> Bool
```

Returns whether its arguments have a bit set in all of them.

**Parameters**

- `values`: One or more values.

**Returns:** Whether their bitwise and is not 0.

```swift
print(Bit32.hasCommonBits(3, 2), Bit32.hasCommonBits(1, 2))   // true false
```

### Bit32.leadingZeroBitCount

```swift
@pure @bounded @ensures(result >= 0) leadingZeroBitCount: (Double) -> Double
```

Returns the number of zero bits before the highest set bit.

**Parameters**

- `x`: The value.

**Returns:** From 0 through 32.

```swift
print(Bit32.leadingZeroBitCount(1))   // 31
```

### Bit32.nonzeroBitCount

```swift
@pure @bounded @ensures(result >= 0) nonzeroBitCount: (Double) -> Double
```

Returns the number of 1 bits in the 32-bit representation.

**Parameters**

- `x`: The value.

**Returns:** From 0 through 32.

```swift
print(Bit32.nonzeroBitCount(0xA5))   // 4
```

### Bit32.replacingBits

```swift
@pure @bounded replacingBits: (of: Double, with: Double, at: Double, count: Double?) -> Double
```

Returns a value with a field of bits replaced, written `Bit32.replacingBits(of: x, with: v, at: field, count: width)`.

**Parameters**

- `of`: The value.
- `with`: The new field's bits.
- `at`: The first bit, from 0.
- `count`: The number of bits; 1 when omitted.

**Returns:** The new value.
**Throws:** An error when the field is outside the value's 32 bits.

```swift
print(Bit32.replacingBits(of: 0, with: 15, at: 4, count: 4))   // 240
```

### Bit32.rotatedLeft

```swift
@pure @bounded rotatedLeft: (Double, by: Double) -> Double
```

Rotates bits left, written `Bit32.rotatedLeft(x, by: n)`.

**Parameters**

- `x`: The value.
- `by`: The distance.

**Returns:** The rotated value.

```swift
print(Bit32.rotatedLeft(1, by: 4))   // 16
```

### Bit32.rotatedRight

```swift
@pure @bounded rotatedRight: (Double, by: Double) -> Double
```

Rotates bits right, written `Bit32.rotatedRight(x, by: n)`.

**Parameters**

- `x`: The value.
- `by`: The distance.

**Returns:** The rotated value.

```swift
print(Bit32.rotatedRight(16, by: 4))   // 1
```

### Bit32.shiftedLeft

```swift
@pure @bounded shiftedLeft: (Double, by: Double) -> Double
```

Shifts bits left, filling with zeros, written `Bit32.shiftedLeft(x, by: n)`.

**Parameters**

- `x`: The value.
- `by`: The distance; a negative distance shifts right.

**Returns:** The shifted value; 0 for a distance of 32 or more.

```swift
print(Bit32.shiftedLeft(1, by: 4))   // 16
```

### Bit32.shiftedRight

```swift
@pure @bounded shiftedRight: (Double, by: Double) -> Double
```

Shifts bits right, filling with zeros, written `Bit32.shiftedRight(x, by: n)`.

**Parameters**

- `x`: The value.
- `by`: The distance; a negative distance shifts left.

**Returns:** The shifted value; 0 for a distance of 32 or more.

```swift
print(Bit32.shiftedRight(16, by: 4))   // 1
```

### Bit32.trailingZeroBitCount

```swift
@pure @bounded @ensures(result >= 0) trailingZeroBitCount: (Double) -> Double
```

Returns the number of zero bits below the lowest set bit.

**Parameters**

- `x`: The value.

**Returns:** From 0 through 32.

```swift
print(Bit32.trailingZeroBitCount(8))   // 3
```

### b.copy

```swift
@bounded copy: (Buffer, from: Buffer, at: Double, sourceOffset: Double?, count: Double?) -> ()
```

Copies bytes from a buffer, written `b.copy(from: src, at: o, sourceOffset: so, count: n)`.

**Parameters**

- `from`: The buffer to copy from; it may be `b` itself.
- `at`: Where in `b` the bytes go.
- `sourceOffset`: Where in `from` they start; 0 when omitted.
- `count`: How many; the rest of `from` when omitted.

**Throws:** "buffer access out of bounds" when a range is outside a buffer.

```swift
let b = Buffer(count: 4)
b.copy(from: Buffer("hi"), at: 1)
print(b.readString(at: 1, count: 2))   // hi
```

### b.count

```swift
@pure @bounded @ensures(result >= 0) count: (Buffer) -> Double
```

Returns the size of a buffer in bytes.

**Returns:** The size.

```swift
print(Buffer(count: 8).count())   // 8
```

### b.fill

```swift
@bounded fill: (Buffer, Double, at: Double, count: Double?) -> ()
```

Sets a range of bytes to one value, written `b.fill(v, at: o, count: n)`.

**Parameters**

- `value`: The byte; only its low 8 bits are used.
- `at`: The first byte.
- `count`: How many; the rest of the buffer when omitted.

**Throws:** "buffer access out of bounds" when the range is outside the buffer.

```swift
let b = Buffer(count: 3)
b.fill(65, at: 0)
print(String(b))   // AAA
```

### b.readBits

```swift
@pure @bounded readBits: (Buffer, at: Double, count: Double) -> Double
```

Reads up to 32 bits, written `b.readBits(at: o, count: n)`.

**Parameters**

- `at`: The first bit, counting from bit 0 of byte 0.
- `count`: The number of bits, from 0 through 32.

**Returns:** The bits, as a number.
**Throws:** An error when the range is outside the buffer or `count` is over 32.

```swift
let b = Buffer(packing: "B", 0xA5)
print(b.readBits(at: 4, count: 4))   // 10
```

### b.readFloat32

```swift
@pure @bounded readFloat32: (Buffer, at: Double) -> Double
```

Reads a 32-bit float at a byte offset, written `b.readFloat32(at: o)`.

**Parameters**

- `at`: The offset, from 0.

**Returns:** The value.
**Throws:** "buffer access out of bounds" when the 4 bytes are outside the buffer.

```swift
let b = Buffer(count: 8)
b.writeFloat32(0.5, at: 0)
print(b.readFloat32(at: 0))   // 0.5
```

### b.readFloat64

```swift
@pure @bounded readFloat64: (Buffer, at: Double) -> Double
```

Reads a 64-bit float at a byte offset, written `b.readFloat64(at: o)`.

**Parameters**

- `at`: The offset, from 0.

**Returns:** The value.
**Throws:** "buffer access out of bounds" when the 8 bytes are outside the buffer.

```swift
let b = Buffer(count: 8)
b.writeFloat64(2.25, at: 0)
print(b.readFloat64(at: 0))   // 2.25
```

### b.readInt16

```swift
@pure @bounded readInt16: (Buffer, at: Double) -> Double
```

Reads a signed 16-bit little-endian integer at a byte offset, written `b.readInt16(at: o)`.

**Parameters**

- `at`: The offset, from 0.

**Returns:** The value.
**Throws:** "buffer access out of bounds" when the 2 bytes are outside the buffer.

```swift
let b = Buffer(count: 8)
b.writeInt16(-300, at: 0)
print(b.readInt16(at: 0))   // -300
```

### b.readInt32

```swift
@pure @bounded readInt32: (Buffer, at: Double) -> Double
```

Reads a signed 32-bit little-endian integer at a byte offset, written `b.readInt32(at: o)`.

**Parameters**

- `at`: The offset, from 0.

**Returns:** The value.
**Throws:** "buffer access out of bounds" when the 4 bytes are outside the buffer.

```swift
let b = Buffer(count: 8)
b.writeInt32(-70000, at: 0)
print(b.readInt32(at: 0))   // -70000
```

### b.readInt64

```swift
@pure @bounded readInt64: (Buffer, at: Double) -> Int
```

Reads a 64-bit little-endian integer as an `Int` at a byte offset, written `b.readInt64(at: o)`.

**Parameters**

- `at`: The offset, from 0.

**Returns:** The value.
**Throws:** "buffer access out of bounds" when the 8 bytes are outside the buffer.

```swift
let b = Buffer(count: 8)
b.writeInt64(-5i, at: 0)
print(b.readInt64(at: 0))   // -5
```

### b.readInt8

```swift
@pure @bounded readInt8: (Buffer, at: Double) -> Double
```

Reads a signed 8-bit integer at a byte offset, written `b.readInt8(at: o)`.

**Parameters**

- `at`: The offset, from 0.

**Returns:** The value.
**Throws:** "buffer access out of bounds" when the 1 bytes are outside the buffer.

```swift
let b = Buffer(count: 8)
b.writeInt8(-5, at: 0)
print(b.readInt8(at: 0))   // -5
```

### b.readString

```swift
@pure @bounded readString: (Buffer, at: Double, count: Double) -> String
```

Reads bytes as a string, written `b.readString(at: o, count: n)`.

**Parameters**

- `at`: The first byte.
- `count`: The number of bytes.

**Returns:** The string.
**Throws:** "buffer access out of bounds" when the range is outside the buffer.

```swift
print(Buffer("hello").readString(at: 1, count: 3))   // ell
```

### b.readUInt16

```swift
@pure @bounded readUInt16: (Buffer, at: Double) -> Double
```

Reads an unsigned 16-bit little-endian integer at a byte offset, written `b.readUInt16(at: o)`.

**Parameters**

- `at`: The offset, from 0.

**Returns:** The value.
**Throws:** "buffer access out of bounds" when the 2 bytes are outside the buffer.

```swift
let b = Buffer(count: 8)
b.writeUInt16(60000, at: 0)
print(b.readUInt16(at: 0))   // 60000
```

### b.readUInt32

```swift
@pure @bounded readUInt32: (Buffer, at: Double) -> Double
```

Reads an unsigned 32-bit little-endian integer at a byte offset, written `b.readUInt32(at: o)`.

**Parameters**

- `at`: The offset, from 0.

**Returns:** The value.
**Throws:** "buffer access out of bounds" when the 4 bytes are outside the buffer.

```swift
let b = Buffer(count: 8)
b.writeUInt32(4000000000, at: 0)
print(b.readUInt32(at: 0))   // 4000000000
```

### b.readUInt8

```swift
@pure @bounded readUInt8: (Buffer, at: Double) -> Double
```

Reads an unsigned 8-bit integer at a byte offset, written `b.readUInt8(at: o)`.

**Parameters**

- `at`: The offset, from 0.

**Returns:** The value.
**Throws:** "buffer access out of bounds" when the 1 bytes are outside the buffer.

```swift
let b = Buffer(count: 8)
b.writeUInt8(200, at: 0)
print(b.readUInt8(at: 0))   // 200
```

### b.unpacked

```swift
@pure @bounded unpacked: (Buffer, format: String, at: Double?) -> (Any...)
```

Reads packed values, written `b.unpacked(format: f, at: o)`.

**Parameters**

- `format`: A packing format, as `Buffer(packing:)`'s.
- `at`: Where to start; 0 when omitted.

**Returns:** The values, then the offset after them.
**Throws:** An error for a bad format or too few bytes.

```swift
print(Buffer(packing: "<i2i2", 1, 2).unpacked(format: "<i2i2"))   // 1 2 4
```

### b.writeBits

```swift
@bounded writeBits: (Buffer, Double, at: Double, count: Double) -> ()
```

Writes up to 32 bits, written `b.writeBits(v, at: o, count: n)`.

**Parameters**

- `value`: The bits, from bit 0.
- `at`: The first bit, counting from bit 0 of byte 0.
- `count`: The number of bits, from 0 through 32.

**Throws:** An error when the range is outside the buffer or `count` is over 32.

```swift
let b = Buffer(count: 1)
b.writeBits(5, at: 1, count: 3)
print(b.readUInt8(at: 0))   // 10
```

### b.writeFloat32

```swift
@bounded writeFloat32: (Buffer, Double, at: Double) -> ()
```

Writes a 32-bit float at a byte offset, written `b.writeFloat32(v, at: o)`.

**Parameters**

- `value`: The value; integers are written from their low bits.
- `at`: The offset, from 0.

**Throws:** "buffer access out of bounds" when the 4 bytes are outside the buffer.

```swift
let b = Buffer(count: 8)
b.writeFloat32(0.5, at: 0)
print(b.readFloat32(at: 0))   // 0.5
```

### b.writeFloat64

```swift
@bounded writeFloat64: (Buffer, Double, at: Double) -> ()
```

Writes a 64-bit float at a byte offset, written `b.writeFloat64(v, at: o)`.

**Parameters**

- `value`: The value; integers are written from their low bits.
- `at`: The offset, from 0.

**Throws:** "buffer access out of bounds" when the 8 bytes are outside the buffer.

```swift
let b = Buffer(count: 8)
b.writeFloat64(2.25, at: 0)
print(b.readFloat64(at: 0))   // 2.25
```

### b.writeInt16

```swift
@bounded writeInt16: (Buffer, Double, at: Double) -> ()
```

Writes a signed 16-bit little-endian integer at a byte offset, written `b.writeInt16(v, at: o)`.

**Parameters**

- `value`: The value; integers are written from their low bits.
- `at`: The offset, from 0.

**Throws:** "buffer access out of bounds" when the 2 bytes are outside the buffer.

```swift
let b = Buffer(count: 8)
b.writeInt16(-300, at: 0)
print(b.readInt16(at: 0))   // -300
```

### b.writeInt32

```swift
@bounded writeInt32: (Buffer, Double, at: Double) -> ()
```

Writes a signed 32-bit little-endian integer at a byte offset, written `b.writeInt32(v, at: o)`.

**Parameters**

- `value`: The value; integers are written from their low bits.
- `at`: The offset, from 0.

**Throws:** "buffer access out of bounds" when the 4 bytes are outside the buffer.

```swift
let b = Buffer(count: 8)
b.writeInt32(-70000, at: 0)
print(b.readInt32(at: 0))   // -70000
```

### b.writeInt64

```swift
@bounded writeInt64: (Buffer, Int, at: Double) -> ()
```

Writes a 64-bit little-endian integer as an `Int` at a byte offset, written `b.writeInt64(v, at: o)`.

**Parameters**

- `value`: The value; integers are written from their low bits.
- `at`: The offset, from 0.

**Throws:** "buffer access out of bounds" when the 8 bytes are outside the buffer.

```swift
let b = Buffer(count: 8)
b.writeInt64(-5i, at: 0)
print(b.readInt64(at: 0))   // -5
```

### b.writeInt8

```swift
@bounded writeInt8: (Buffer, Double, at: Double) -> ()
```

Writes a signed 8-bit integer at a byte offset, written `b.writeInt8(v, at: o)`.

**Parameters**

- `value`: The value; integers are written from their low bits.
- `at`: The offset, from 0.

**Throws:** "buffer access out of bounds" when the 1 bytes are outside the buffer.

```swift
let b = Buffer(count: 8)
b.writeInt8(-5, at: 0)
print(b.readInt8(at: 0))   // -5
```

### b.writeString

```swift
@bounded writeString: (Buffer, String, at: Double, count: Double?) -> ()
```

Writes a string's bytes, written `b.writeString(s, at: o, count: n)`.

**Parameters**

- `string`: The bytes to write.
- `at`: The first byte.
- `count`: How many of the string's bytes; all when omitted.

**Throws:** "buffer access out of bounds" when the range is outside the buffer.

```swift
let b = Buffer(count: 5)
b.writeString("hey", at: 1)
print(b.readString(at: 1, count: 3))   // hey
```

### b.writeUInt16

```swift
@bounded writeUInt16: (Buffer, Double, at: Double) -> ()
```

Writes an unsigned 16-bit little-endian integer at a byte offset, written `b.writeUInt16(v, at: o)`.

**Parameters**

- `value`: The value; integers are written from their low bits.
- `at`: The offset, from 0.

**Throws:** "buffer access out of bounds" when the 2 bytes are outside the buffer.

```swift
let b = Buffer(count: 8)
b.writeUInt16(60000, at: 0)
print(b.readUInt16(at: 0))   // 60000
```

### b.writeUInt32

```swift
@bounded writeUInt32: (Buffer, Double, at: Double) -> ()
```

Writes an unsigned 32-bit little-endian integer at a byte offset, written `b.writeUInt32(v, at: o)`.

**Parameters**

- `value`: The value; integers are written from their low bits.
- `at`: The offset, from 0.

**Throws:** "buffer access out of bounds" when the 4 bytes are outside the buffer.

```swift
let b = Buffer(count: 8)
b.writeUInt32(4000000000, at: 0)
print(b.readUInt32(at: 0))   // 4000000000
```

### b.writeUInt8

```swift
@bounded writeUInt8: (Buffer, Double, at: Double) -> ()
```

Writes an unsigned 8-bit integer at a byte offset, written `b.writeUInt8(v, at: o)`.

**Parameters**

- `value`: The value; integers are written from their low bits.
- `at`: The offset, from 0.

**Throws:** "buffer access out of bounds" when the 1 bytes are outside the buffer.

```swift
let b = Buffer(count: 8)
b.writeUInt8(200, at: 0)
print(b.readUInt8(at: 0))   // 200
```

### Vector

```swift
@pure @bounded let Vector: ((Double, Double, Double?) -> Vector)
```

Constructs a native float3 vector; z defaults to zero.

**Returns:** The vector.

### Vector.abs

```swift
@pure @bounded abs: (Vector) -> Vector
```

Returns a vector of the components' absolute values.

**Parameters**

- `v`: The vector.

**Returns:** The result.

```swift
print(Vector.abs(Vector(-1, 2, -3)))   // 1, 2, 3
```

### Vector.angle

```swift
@pure @bounded angle: (Vector, Vector, Vector?) -> Double
```

Returns the angle between two vectors, in radians.

**Parameters**

- `a`: The first vector.
- `b`: The second vector.
- `axis`: When given, the angle is negative when `a × b` points away from it.

**Returns:** The angle, from 0 through π (or -π through π with an axis).

```swift
print(Vector.angle(Vector(1, 0, 0), Vector(1, 0, 0)))   // 0
```

### Vector.ceil

```swift
@pure @bounded ceil: (Vector) -> Vector
```

Returns a vector of the components rounded up.

**Parameters**

- `v`: The vector.

**Returns:** The result.

```swift
print(Vector.ceil(Vector(1.2, 2, -0.5)))   // 2, 2, -0
```

### Vector.clamped

```swift
@pure @bounded clamped: (Vector, Vector, Vector) -> Vector
```

Returns a vector with each component limited to a range.

**Parameters**

- `v`: The vector.
- `min`: The lower bounds.
- `max`: The upper bounds.

**Returns:** The clamped vector.

```swift
print(Vector.clamped(Vector(5, -5, 1), Vector.zero, Vector.one))   // 1, 0, 1
```

### Vector.cross

```swift
@pure @bounded cross: (Vector, Vector) -> Vector
```

Returns the cross product of two vectors.

**Parameters**

- `a`: The first vector.
- `b`: The second vector.

**Returns:** `a × b`.

```swift
print(Vector.cross(Vector(1, 0, 0), Vector(0, 1, 0)))   // 0, 0, 1
```

### Vector.dot

```swift
@pure @bounded dot: (Vector, Vector) -> Double
```

Returns the dot product of two vectors.

**Parameters**

- `a`: The first vector.
- `b`: The second vector.

**Returns:** `a · b`.

```swift
print(Vector.dot(Vector(1, 2, 3), Vector(4, 5, 6)))   // 32
```

### Vector.floor

```swift
@pure @bounded floor: (Vector) -> Vector
```

Returns a vector of the components rounded down.

**Parameters**

- `v`: The vector.

**Returns:** The result.

```swift
print(Vector.floor(Vector(1.8, -1.2, 0)))   // 1, -2, 0
```

### Vector.lerp

```swift
@pure @bounded lerp: (Vector, Vector, Double) -> Vector
```

Interpolates linearly between two vectors.

**Parameters**

- `a`: The vector at `t` 0.
- `b`: The vector at `t` 1.
- `t`: The position.

**Returns:** The interpolated vector.

```swift
print(Vector.lerp(Vector.zero, Vector(2, 4, 6), 0.5))   // 1, 2, 3
```

### Vector.magnitude

```swift
@pure @bounded @ensures(result >= 0) magnitude: (Vector) -> Double
```

Returns a vector's length.

**Parameters**

- `v`: The vector.

**Returns:** The result.

```swift
print(Vector.magnitude(Vector(3, 4, 0)))   // 5
```

### Vector.max

```swift
@pure @bounded max: (Vector, Vector...) -> Vector
```

Returns a vector of the largest components of its arguments.

**Parameters**

- `vectors`: One or more vectors.

**Returns:** The component-wise maximum.

```swift
print(Vector.max(Vector(1, 5, 2), Vector(3, 0, 2)))   // 3, 5, 2
```

### Vector.min

```swift
@pure @bounded min: (Vector, Vector...) -> Vector
```

Returns a vector of the smallest components of its arguments.

**Parameters**

- `vectors`: One or more vectors.

**Returns:** The component-wise minimum.

```swift
print(Vector.min(Vector(1, 5, 2), Vector(3, 0, 2)))   // 1, 0, 2
```

### Vector.normalized

```swift
@pure @bounded normalized: (Vector) -> Vector
```

Returns a vector of the same direction with length 1.

**Parameters**

- `v`: The vector.

**Returns:** The result.

```swift
print(Vector.normalized(Vector(0, 3, 0)))   // 0, 1, 0
```

### Vector.one

```swift
one: Vector
```

The vector (1, 1, 1).

```swift
print(Vector.one)   // 1, 1, 1
```

### Vector.sign

```swift
@pure @bounded sign: (Vector) -> Vector
```

Returns a vector of the components' signs.

**Parameters**

- `v`: The vector.

**Returns:** The result.

```swift
print(Vector.sign(Vector(-2, 0, 5)))   // -1, 0, 1
```

### Vector.zero

```swift
zero: Vector
```

The vector (0, 0, 0).

```swift
print(Vector.zero)   // 0, 0, 0
```

### Vector.magnitudeSquared

```swift
@pure @bounded @ensures(result >= 0) magnitudeSquared: (Vector) -> Double
```

Returns the squared magnitude using double intermediates.

**Returns:** The result.

### Vector.distance

```swift
@pure @bounded @ensures(result >= 0) distance: (Vector, Vector) -> Double
```

Returns the distance between two vectors.

**Returns:** The result.

### Vector.distanceSquared

```swift
@pure @bounded @ensures(result >= 0) distanceSquared: (Vector, Vector) -> Double
```

Returns the squared distance between two vectors.

**Returns:** The result.

### Vector.projected

```swift
@pure @bounded projected: (Vector, Vector) -> Vector
```

Projects a vector onto another; a zero target gives zero.

**Returns:** The result.

### Vector.reflected

```swift
@pure @bounded reflected: (Vector, Vector) -> Vector
```

Reflects a vector across a plane with a unit normal.

**Returns:** The result.

### Vector.xAxis

```swift
xAxis: Vector
```

The unit vector along x.

### Vector.yAxis

```swift
yAxis: Vector
```

The unit vector along y.

### Vector.zAxis

```swift
zAxis: Vector
```

The unit vector along z.

### OS.clock

```swift
@bounded @effect(Clock) clock: () -> Double
```

Returns the host's monotonic clock, in seconds.

With no host clock it falls back to C's `clock()`, the processor time.

**Returns:** The seconds.

```swift
print(type(of: OS.clock()))   // number
```

### OS.date

```swift
@bounded @effect(Clock) date: (format: String?, time: Double?) -> Any
```

Formats a time, written `OS.date(format: f, time: t)`.

The host's local time is used by default; a leading `"!"` selects UTC.
`"*t"` and `"!*t"` give a table of local or UTC fields respectively; other
formats use strftime's conversions.

**Parameters**

- `format`: The format; `"%c"` when omitted.
- `time`: The seconds since the epoch; now when omitted.

**Returns:** The text or date table, or nil if the time cannot be converted.
**Throws:** An error for an unknown conversion.

```swift
print(OS.date(format: "!%Y-%m-%d", time: 0))   // 1970-01-01
```

### OS.time

```swift
@bounded @effect(Clock) time: (Table?) -> Double?
```

Returns a time in seconds since the epoch.

**Parameters**

- `date`: A table with `year`, `month` and `day` (and optionally
  `hour`, `min`, `sec`), read as UTC; now when omitted.

**Returns:** The seconds, or nil for a date before the epoch or an unavailable wall clock.

```swift
print(OS.time([year: 1970, month: 1, day: 2, hour: 0]))   // 86400
```

### Debug.info

```swift
@bounded @effect(Debug) info: (Any...) -> (Any...)
```

Returns information about a function or a call level.

**Parameters**

- `target`: A function, or a level (1 is the caller).
- `options`: Letters choosing the results: `s` source, `l` line, `n` name,
    `a` parameters and vararg, `f` the function.

**Returns:** One value per option letter, or nothing for a missing level.
**Throws:** An error for an unknown or repeated option.

```swift
func f() { return Debug.info(1, "n") }
print(f())   // f
```

### Debug.traceback

```swift
@bounded @effect(Debug) traceback: (Any...) -> String
```

Returns a traceback of the call stack.

**Parameters**

- `message`: Text to put first.
- `level`: The first level to show; 1 when omitted.

**Returns:** The message, then `stack traceback:` and one line per frame.

```swift
print(Debug.traceback("here").substring(from: 1, to: 4))   // here
```

<!-- tork doc end -->
