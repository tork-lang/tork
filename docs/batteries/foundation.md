# Foundation

Collections, data, dates, JSON and the other everyday types, after Swift
Foundation. Each part loads on first use, and its members are listed in the
module's `__members` metatable field so tools can offer them.
`import Foundation.JSON` loads Foundation but does not read `JSON` until the
selected name is used; `import Foundation` and other selections share that
module load ([selective imports](../language/modules.md#selective-imports)).
Each part loads on first use. Importing Foundation does not change the
standard string method set or replace host-provided methods.

## String extensions

Basic string operations are part of the [standard string library](../library/README.md#string-methods),
including `hasPrefix`, `hasSuffix`, `contains`, `isEmpty`, `trimmed`,
`capitalized`, plain `replacing`, `prefix`, `suffix`, `dropFirst`, `dropLast`,
`characters` and `padding`. They work without Foundation. A character is a
Unicode scalar, or one byte for invalid UTF-8; there are no grapheme clusters.

## Collections

Raw arrays and dictionaries are part of the [standard table library](../library/collections.md).
Foundation has no Array or Dictionary wrapper, constructor alias or re-export.
Set, Deque and OrderedDictionary retain their distinct guarantees; methods
returning an array return a new raw array.

**`Set(table)`**: the elements `1..#t`.

| Method | Result |
|---|---|
| `count()`, `isEmpty()`, `contains(x)` | |
| `insert(x)` | true if it was new |
| `remove(x)` | true if it was there |
| `union(o)`, `intersection(o)`, `subtracting(o)`, `symmetricDifference(o)` | new `Set`s (`o` is a `Set` or a table of elements) |
| `formUnion(o)`, `formIntersection(o)`, `subtract(o)` | in place |
| `isSubset(of)`, `isSuperset(of)`, `isDisjoint(with)`, `==` | |
| `removeAll()` | clears the set |
| `map(f)` (a raw array), `filter(f)` (a `Set`), `sorted(by)` (a raw array), `forEach(f)` | |

**`Deque(elements)`**: a double-ended queue, O(1) at both ends. `d[i]` reads and
writes from the front (1-based).

| Method | Result |
|---|---|
| `count()`, `isEmpty()`, `first()`, `last()`, `toArray()` | |
| `append(x)`, `prepend(x)` | |
| `popFirst()`, `popLast()` | the element, or nil when empty (`@discardableResult`) |
| `removeAll()` | |

**`OrderedDictionary()`**: a dictionary that iterates in insertion order. A
store to an existing key keeps its place; a removal is O(n).

| Method | Result |
|---|---|
| `d[k]`, `d[k] = v`, `d[k] = nil` | as a dictionary table |
| `count()`, `isEmpty()`, `contains(key:)`, `keys()`, `values()` | in order |
| `updateValue(v, forKey:)`, `removeValue(forKey:)` | the old value (`@discardableResult`) |
| `removeAll()`, `forEach(f)`, `for (k, v) in d` | in order |

## `Data`

Bytes, held in a growable `Buffer`. Offsets are 0-based (aligned with `Buffer` and `IO.MemoryStream`).

| Member | Result |
|---|---|
| `Data(contents)` | from a `String`, a `Buffer`, a table of byte values, or another `Data` (empty when omitted) |
| `Data.fromBase64(s)`, `Data.fromHex(s)` | the decoded data, or nil if malformed (`@pure @bounded`) |
| `d.count()`, `d.isEmpty()`, `d[i]` (a byte value, 0-based) | `@pure @bounded` |
| `d.append(x)` | a `String`, a `Buffer`, a `Data` or a byte value |
| `d.subdata(from, count)` | `count` bytes starting at 0-based offset `from` |
| `d.toString()`, `d.toBuffer()` | the bytes as a `String` or fresh `Buffer` (`@pure @bounded`) |
| `d.removeAll()` | resets length to 0 |
| `d.base64EncodedString()`, `d.hexEncodedString()` | lowercase hex (`@pure @bounded`) |
| `d == e`, `String(d)` (`"N bytes"`) | `@pure @bounded` |

## `Date` and `Duration`

**`Date(timeIntervalSince1970:)`**: a moment, as seconds since 1970-01-01
UTC (`@pure @bounded`). Use **`Date.now()`** (`@effect(Clock)`) to read the current wall clock from `OS.time`.

| Member | Result |
|---|---|
| `Date.now()` | the current UTC moment (`@effect(Clock)`) |
| `d.timeIntervalSince1970` | an immutable stored field |
| `d.timeIntervalSince(other)` | seconds (`@pure @bounded`) |
| `d.addingTimeInterval(s)` | a new `Date` (`@pure @bounded`) |
| `d + duration`, `d - duration` (a `Date`), `d - other` (a `Duration`) | `@pure @bounded` |
| `d.components()` | `{year, month, day, hour, minute, second, weekday}` in UTC; `weekday` is 1 for Sunday (`@pure @bounded`) |
| `==`, `<`, `<=`, `String(d)` (ISO 8601 UTC, `2026-10-19T12:00:00Z`) | `@pure @bounded` |

**`Duration`**: a length of time in seconds (an immutable stored field `seconds`, a
number).

| Member | Result |
|---|---|
| `Duration.seconds(n)`, `.milliseconds(n)`, `.microseconds(n)`, `.nanoseconds(n)` | `@pure @bounded` |
| `Duration.measure(body)` | how long `body()` took, from `OS.clock` (`@effect(Clock)`) |
| `+`, `-`, unary `-`, `* number`, `/ number`, `/ Duration` (a number), `==`, `<`, `<=` | `@pure @bounded` |
| `String(d)` | `"1.5 seconds"`, `"250.0 milliseconds"` below a second (`@pure @bounded`) |

## `UUID`

| Member | Result |
|---|---|
| `UUID()` | a version 4 UUID from the imported Math stream (`@effect(Random)`, infallible; non-cryptographic) |
| `UUID.fromString(text)` | validates 8-4-4-4-12 hexadecimal text (case-insensitive, stored uppercase) or returns `nil` (`@pure @bounded`) |
| `UUID.parse(text) throws` | validates the text or throws `Foundation.UUIDError` (`@pure @bounded`) |
| `u.uuidString` | the upper-case text form, an immutable stored field |
| `==`, `String(x)` | `@pure @bounded` |

## `Path`

A Foundation value type for file paths, after swift-system's `FilePath`. Paths are
handled lexically; nothing here touches the file system.

| Member | Result |
|---|---|
| `Foundation.Path(string)` | a path; repeated `/` are collapsed and a trailing `/` removed (except the root) |
| `p.string` | the path as a string (a stored field) |
| `p.isAbsolute()` | starts with `/` |
| `p.components()` | the components, without the root |
| `p.lastComponent()` | the last component, or nil for `/` and the empty path |
| `p.pathExtension()` (Swift URL's name; `extension` is a keyword) | what follows the last `.` of the last component, or nil (none for `.`, `..` or `.hidden`) |
| `p.stem()` | the last component without its extension, or nil |
| `p.appending(component...)` | a new path with the components added |
| `p.removingLastComponent()` | the parent path (`"."` for a relative single component, `/` for `/`) |
| `p.lexicallyNormalized()` | `.` removed and `x/..` folded; leading `..` kept on relative paths |
| `String(p)`, `p == q`, `p .. "x"` | the string; equal strings; concatenation gives a string |

Foundation.Path performs no I/O and needs no System registration, link or
import. Its existing lexical normalization, indexing and equality rules are
unchanged. System accepts it through existing path-string extraction.

## `JSON`

| Function | Result |
|---|---|
| `JSON.encode(value, options) throws` | the text; `options` is a table: `prettyPrinted` (two-space indent) and `sortedKeys`, both default false |
| `JSON.decode(text) throws` | the value |
| `JSON.null` | a frozen sentinel that encodes as `null` |

Encoding: numbers (64-bit `Int`s and whole `Double`s without a fraction,
others with up to 17 significant digits), strings (escaping `"`, `\`, control
characters; UTF-8 passed through), booleans, `JSON.null`, and tables: a table
whose keys are exactly `1..#t` (or that is empty) is an array, one whose keys
are all strings an object (`sortedKeys` orders keys byte-by-byte, safely
handling embedded NULs); Foundation `OrderedDictionary` (in order) and `Set`
(as an array) encode as their contents. Anything else (other key types, a mix,
a cycle, NaN, infinities, functions) throws a `JSONError`.

Decoding follows RFC 8259: objects become tables with string keys, arrays
tables with keys `1..n`, `null` becomes `JSON.null` inside arrays (so
positions are kept) and leaves the key out inside objects, and a top-level
`null` decodes to nil. Malformed text throws a `JSONError` whose message
gives the line and column. Nesting deeper than 1000 levels is an error.

`JSONError` is an instance with `message`; `Foundation.JSONError` is
its type.

## Formatters

| Type | Members |
|---|---|
| `NumberFormatter()` | fields `minimumFractionDigits` (0), `maximumFractionDigits` (3), `usesGroupingSeparator` (false), `groupingSeparator` (`","`), `decimalSeparator` (`"."`), `numberStyle` (`"decimal"` or `"percent"`, which multiplies by 100 and adds `%`); `string(from)` |
| `DateFormatter()` | fields `dateFormat` (default `"yyyy-MM-dd HH:mm:ss"`) and `timeZone` (`"UTC"` or `"local"`, default `"UTC"`); `string(from)` and `date(from)` (nil when the text does not match). Pattern letters: `yyyy`, `yy`, `MM`, `M`, `MMM` (Jan), `dd`, `d`, `HH`, `H`, `mm`, `ss`, `EEE` (Mon); text in `'...'` is literal |
| `ISO8601DateFormatter()` | `string(from)` (`2026-10-19T12:00:00Z`) and `date(from)`, which also accepts an offset (`+02:00`) and fractional seconds |
| `ByteCountFormatter()` | `string(fromByteCount)`: decimal units, `"999 bytes"`, `"1.2 KB"`, `"3.4 MB"`, `"1 GB"` |

Both `DateFormatter.date(from:)` and `ISO8601DateFormatter.date(from:)` validate
calendar dates (rejecting invalid month/day combinations such as February 31 and
out-of-range hour/minute/second/offset fields) and convert `"local"` dates
accurately relative to the host's local timezone offset.

## Randomness

Import Math and use `Math.RandomGenerator(seed)` for explicit isolated streams and
`Math.random` / `Math.seedRandom` for the default. Foundation exposes no Random
facade or generator re-export. Collection selection and shuffle belong to Math; see [imported Math](../batteries/math.md#random-streams).

## `Result`

An enum with cases `success(value)` and `failure(error)`, so
`switch r { case .success(let v): ... case .failure(let e): ... }` works.

| Member | Result |
|---|---|
| `Result.catching(body)` | `.success(body())`, or `.failure(error)` if it throws |
| `r.get() throws` | the value, or throws the error |
| `r.isSuccess()`, `r.isFailure()`, `r.value()`, `r.error()` | `@pure @bounded` inspection |
| `r.getOrElse(fallback)` | returns the success value or `fallback` |
| `r.map(f)`, `r.mapError(f)`, `r.flatMap(f)`, `r.flatMapError(f)` | new `Result`s |

## Cost

Each part (collections, `Data`, JSON, `Result`, dates and formatters, `UUID`, `Path`)
is loaded the first time one of its names is read. The module metatable lists
those names in `__members` for completion without loading them. Registration
stores only a loader. Loading imports its declared Math dependency through the
registry and captures the canonical module, independent of globals. It consumes
no random draws. Standard string methods
are available independently of Foundation. JSON and Data encodings remain C.

If a host puts the Foundation module table directly in the globals before
calling `tk_sandbox`, the sandbox freezes that table. First access to an
unloaded Foundation part then fails when the part tries to add its exports.
For example, a failed first access to `UUID` also marks that part loaded, so
later `UUID` lookups return nil even if the host makes the table writable
again. A host that publishes Foundation this way can access the parts it
needs before sandboxing. Alternatively, it can register the module before
sandboxing and import it afterward without placing its table in the globals.

## Reference

Generated by `tork doc --module Foundation` from the documentation comments of the files of `batteries/foundation/src/` ([tork doc](../toolchain/doc.md)); edit the comments there, not this section. `make test` compares it.

Foundation depends on Math. Its loader imports the canonical module through
the registry and captures it for UUID generation, consuming 16
`Math.random(0, 255)` draws with the existing version/variant bits and uppercase
formatting. It never reseeds Math or creates another default generator. Missing
or disabled Math makes Foundation loading fail.

<!-- tork doc begin -->

### Foundation.Set

```swift
class Set<Element>
```

A set of distinct values.

```swift
import Foundation
let s = Foundation.Set([1, 2, 3])
print(s.count(), s.contains(2))   // 3 true
```

### Foundation.Set.init

```swift
@bounded
```

Creates a set of a table's elements `1...#t`.

**Parameters**

- `t`: The table or `Set`; empty when omitted.

```swift
import Foundation
print(Foundation.Set([1, 1, 2]).count())   // 2
```

### Foundation.Set.count

```swift
@pure @bounded
```

Returns the number of elements; `#s` gives the same.

**Returns:** The count.

```swift
import Foundation
let s = Foundation.Set([1, 2, 3])
print(s.count())   // 3
```

### Foundation.Set.isEmpty

```swift
@pure @bounded
```

Returns whether the set has no elements.

**Returns:** Whether it is empty.

```swift
import Foundation
print(Foundation.Set().isEmpty())   // true
```

### Foundation.Set.contains

```swift
@pure @bounded
```

Returns whether a value is in the set.

**Parameters**

- `x`: The value.

**Returns:** Whether it is there.

```swift
import Foundation
let s = Foundation.Set([1, 2, 3])
print(s.contains(4))   // false
```

### Foundation.Set.insert

```swift
@discardableResult
```

Adds a value.

**Parameters**

- `x`: The value.

**Returns:** Whether it was new.

```swift
import Foundation
let s = Foundation.Set([1, 2, 3])
print(s.insert(4), s.insert(4))   // true false
```

### Foundation.Set.remove

```swift
@discardableResult
```

Removes a value.

**Parameters**

- `x`: The value.

**Returns:** Whether it was there.

```swift
import Foundation
let s = Foundation.Set([1, 2, 3])
print(s.remove(1), s.remove(1))   // true false
```

### Foundation.Set.removeAll

```swift
@nothrow @bounded
```

Removes every element from the set.

```swift
import Foundation
let s = Foundation.Set([1, 2])
s.removeAll()
print(s.isEmpty())   // true
```

### Foundation.Set.union

```swift
@bounded
```

Returns a new set of the elements in either.

**Parameters**

- `o`: A `Set` or a table of elements.

**Returns:** The new `Set`.

```swift
import Foundation
let s = Foundation.Set([1, 2, 3])
print(s.union([3, 4]).count())   // 4
```

### Foundation.Set.intersection

```swift
@bounded
```

Returns a new set of the elements in both.

**Parameters**

- `o`: A `Set` or a table of elements.

**Returns:** The new `Set`.

```swift
import Foundation
let s = Foundation.Set([1, 2, 3])
print(s.intersection([2, 3, 4]).count())   // 2
```

### Foundation.Set.subtracting

```swift
@bounded
```

Returns a new set of the elements not in another.

**Parameters**

- `o`: A `Set` or a table of elements.

**Returns:** The new `Set`.

```swift
import Foundation
let s = Foundation.Set([1, 2, 3])
print(s.subtracting([1]).count())   // 2
```

### Foundation.Set.symmetricDifference

```swift
@bounded
```

Returns a new set of the elements in exactly one of the two.

**Parameters**

- `o`: A `Set` or a table of elements.

**Returns:** The new `Set`.

```swift
import Foundation
let s = Foundation.Set([1, 2, 3])
print(s.symmetricDifference([3, 4]).count())   // 3
```

### Foundation.Set.formUnion

```swift
@bounded
```

Adds the elements of another, in place.

**Parameters**

- `o`: A `Set` or a table of elements.

```swift
import Foundation
let s = Foundation.Set([1, 2, 3])
s.formUnion([4])
print(s.count())   // 4
```

### Foundation.Set.formIntersection

```swift
@bounded
```

Keeps only the elements also in another, in place.

**Parameters**

- `o`: A `Set` or a table of elements.

```swift
import Foundation
let s = Foundation.Set([1, 2, 3])
s.formIntersection([1, 9])
print(s.count())   // 1
```

### Foundation.Set.subtract

```swift
@bounded
```

Removes the elements of another, in place.

**Parameters**

- `o`: A `Set` or a table of elements.

```swift
import Foundation
let s = Foundation.Set([1, 2, 3])
s.subtract([1, 2])
print(s.count())   // 1
```

### Foundation.Set.isSubset

```swift
@bounded
```

Returns whether every element is in another, written `s.isSubset(of: o)`.

**Parameters**

- `other`: A `Set` or a table of elements.

**Returns:** Whether it is a subset.

```swift
import Foundation
let s = Foundation.Set([1, 2, 3])
print(s.isSubset(of: [1, 2, 3, 4]))   // true
```

### Foundation.Set.isSuperset

```swift
@bounded
```

Returns whether every element of another is in this set, written `s.isSuperset(of: o)`.

**Parameters**

- `other`: A `Set` or a table of elements.

**Returns:** Whether it is a superset.

```swift
import Foundation
let s = Foundation.Set([1, 2, 3])
print(s.isSuperset(of: [1, 2]))   // true
```

### Foundation.Set.isDisjoint

```swift
@bounded
```

Returns whether no element is in another, written `s.isDisjoint(with: o)`.

**Parameters**

- `other`: A `Set` or a table of elements.

**Returns:** Whether they share none.

```swift
import Foundation
let s = Foundation.Set([1, 2, 3])
print(s.isDisjoint(with: [7, 8]))   // true
```

### Foundation.Set.map

```swift
func map(_ f: Any) -> [Any]
```

Returns an array of the results of a function on each element.

**Parameters**

- `f`: The transform.

**Returns:** A new raw array.

```swift
import Foundation
let s = Foundation.Set([1, 2, 3])
print(s.map({ (x) in x * 2 }).count())   // 3
```

### Foundation.Set.filter

```swift
func filter(_ f: Any) -> Set<Element>
```

Returns a new set of the elements a predicate accepts.

**Parameters**

- `f`: The predicate.

**Returns:** The new `Set`.

```swift
import Foundation
let s = Foundation.Set([1, 2, 3])
print(s.filter({ (x) in x > 1 }).count())   // 2
```

### Foundation.Set.sorted

```swift
func sorted(by before: Any? = nil) -> [Element]
```

Returns the elements sorted, written `s.sorted(by: before)`.

**Parameters**

- `before`: Whether its first argument goes first; `<` when omitted.

**Returns:** A new raw array.

```swift
import Foundation
let s = Foundation.Set([1, 2, 3])
print(s.sorted().joined(separator: ","))   // 1,2,3
```

### Foundation.Set.forEach

```swift
func forEach(_ f: Any)
```

Calls a function with each element.

**Parameters**

- `f`: The function.

```swift
import Foundation
var n = 0
let s = Foundation.Set([1, 2, 3])
s.forEach({ (x) in n += x })
print(n)   // 6
```

### Foundation.Set.makeIterator

```swift
@pure @bounded
```

Returns an iterator over the elements, so `for x in s` works.

**Returns:** The iterator.

```swift
import Foundation
var n = 0
let s = Foundation.Set([1, 2, 3])
for x in s { n += x }
print(n)   // 6
```

### Foundation.Set.description

```swift
@bounded
```

Returns the text `String(s)` gives.

**Returns:** The elements as a set literal.

```swift
import Foundation
print(String(Foundation.Set([1])))   // Set([1])
```

### Foundation.Set.#

```swift
@pure @bounded
```

The number of elements.

```swift
import Foundation
let s = Foundation.Set([1, 2, 3])
print(#s)   // 3
```

### Foundation.Set.==

```swift
@bounded
```

Whether two sets have the same elements.

```swift
import Foundation
print(Foundation.Set([1, 2]) == Foundation.Set([2, 1]))   // true
```

### Foundation.Set.__jsonvalue

```swift
static let __jsonvalue
```

The value `JSON.encode` writes for it: its elements, as an array.

### Foundation.Deque

```swift
class Deque<Element>
```

A double-ended queue, O(1) at both ends; `q[i]` reads and writes from the front, 1-based.

```swift
import Foundation
let q = Foundation.Deque([1, 2])
q.prepend(0)
print(q[1], q.count())   // 0 3
```

### Foundation.Deque.init

```swift
init(_ elements: Any? = nil)
```

Creates a deque, optionally populated from an array or iterable table.

**Parameters**

- `elements`: Initial elements in front-to-back order; empty when omitted.

```swift
import Foundation
print(Foundation.Deque([1, 2]).count())   // 2
```

### Foundation.Deque.subscript

```swift
subscript(i)
```

Reads or writes the element at a position from the front, 1-based: `q[i]`.

```swift
import Foundation
let q = Foundation.Deque()
q.append(5)
print(q[1])   // 5
```

### Foundation.Deque.count

```swift
@pure @bounded
```

Returns the number of elements; `#q` gives the same.

**Returns:** The count.

```swift
import Foundation
let q = Foundation.Deque()
print(q.count())   // 0
```

### Foundation.Deque.isEmpty

```swift
@pure @bounded
```

Returns whether the deque has no elements.

**Returns:** Whether it is empty.

```swift
import Foundation
let q = Foundation.Deque()
print(q.isEmpty())   // true
```

### Foundation.Deque.first

```swift
@pure @bounded
```

Returns the first element.

**Returns:** It, or nil when empty.

```swift
import Foundation
let q = Foundation.Deque([1, 2])
print(q.first())   // 1
```

### Foundation.Deque.last

```swift
@pure @bounded
```

Returns the last element.

**Returns:** It, or nil when empty.

```swift
import Foundation
let q = Foundation.Deque([1, 2])
print(q.last())   // 2
```

### Foundation.Deque.append

```swift
@bounded
```

Adds an element at the back.

**Parameters**

- `x`: The element.

**Complexity:** O(1).

```swift
import Foundation
let q = Foundation.Deque()
q.append(1)
print(q.last())   // 1
```

### Foundation.Deque.prepend

```swift
@bounded
```

Adds an element at the front.

**Parameters**

- `x`: The element.

**Complexity:** O(1).

```swift
import Foundation
let q = Foundation.Deque()
q.prepend(1)
print(q.first())   // 1
```

### Foundation.Deque.popFirst

```swift
@discardableResult
```

Removes and returns the first element.

**Returns:** It, or nil when empty.
**Complexity:** O(1).

```swift
import Foundation
let q = Foundation.Deque([1])
print(q.popFirst(), q.popFirst())   // 1 nil
```

### Foundation.Deque.popLast

```swift
@discardableResult
```

Removes and returns the last element.

**Returns:** It, or nil when empty.
**Complexity:** O(1).

```swift
import Foundation
let q = Foundation.Deque([1, 2])
print(q.popLast())   // 2
```

### Foundation.Deque.removeAll

```swift
@nothrow @bounded
```

Removes every element.

```swift
import Foundation
let q = Foundation.Deque([1])
q.removeAll()
print(q.isEmpty())   // true
```

### Foundation.Deque.toArray

```swift
@bounded
```

Returns a new array containing the elements from front to back.

**Returns:** The elements as a raw array.

```swift
import Foundation
print(Foundation.Deque([1, 2]).toArray().joined(separator: ","))   // 1,2
```

### Foundation.Deque.makeIterator

```swift
@pure @bounded
```

Returns an iterator from the front, so `for x in q` works.

**Returns:** The iterator.

```swift
import Foundation
let q = Foundation.Deque([1, 2])
var n = 0
for x in q { n += x }
print(n)   // 3
```

### Foundation.Deque.description

```swift
@bounded
```

Returns the text `String(q)` gives.

**Returns:** The elements from the front.

```swift
import Foundation
print(String(Foundation.Deque([1])))   // Deque([1])
```

### Foundation.Deque.#

```swift
@pure @bounded
```

The number of elements.

```swift
import Foundation
let q = Foundation.Deque()
print(#q)   // 0
```

### Foundation.Deque.__jsonvalue

```swift
static let __jsonvalue
```

The value `JSON.encode` writes for it: its elements from the front, as an array.

### Foundation.OrderedDictionary

```swift
class OrderedDictionary<Key, Value>
```

A dictionary that iterates in insertion order; a store to an existing key keeps its place, and a removal is O(n).

```swift
import Foundation
let o = Foundation.OrderedDictionary()
o["b"] = 1
o["a"] = 2
print(o.keys().joined(separator: ","))   // b,a
```

### Foundation.OrderedDictionary.subscript

```swift
subscript(k)
```

Reads, stores or removes (with nil) the value of a key: `o[k]`.

```swift
import Foundation
let o = Foundation.OrderedDictionary()
o["x"] = 1
print(o["x"])   // 1
```

### Foundation.OrderedDictionary.count

```swift
@pure @bounded
```

Returns the number of keys; `#o` gives the same.

**Returns:** The count.

```swift
import Foundation
let o = Foundation.OrderedDictionary()
o["x"] = 1
print(o.count())   // 1
```

### Foundation.OrderedDictionary.isEmpty

```swift
@pure @bounded
```

Returns whether it has no keys.

**Returns:** Whether it is empty.

```swift
import Foundation
let o = Foundation.OrderedDictionary()
print(o.isEmpty())   // true
```

### Foundation.OrderedDictionary.contains

```swift
@pure @bounded
```

Returns whether a key is present.

**Parameters**

- `key`: The key to look up.

**Returns:** Whether the dictionary contains `key`.

```swift
import Foundation
let o = Foundation.OrderedDictionary()
o["x"] = 1
print(o.contains(key: "x"), o.contains(key: "y"))   // true false
```

### Foundation.OrderedDictionary.updateValue

```swift
@discardableResult
```

Stores a value for a key, written `o.updateValue(v, forKey: k)`.

**Parameters**

- `v`: The value; nil removes the key.
- `key`: The key.

**Returns:** The old value, or nil.

```swift
import Foundation
let o = Foundation.OrderedDictionary()
print(o.updateValue(1, forKey: "x"), o.updateValue(2, forKey: "x"))   // nil 1
```

### Foundation.OrderedDictionary.removeValue

```swift
@discardableResult
```

Removes a key, written `o.removeValue(forKey: k)`.

**Parameters**

- `key`: The key.

**Returns:** The old value, or nil.
**Complexity:** O(n).

```swift
import Foundation
let o = Foundation.OrderedDictionary()
o["x"] = 1
print(o.removeValue(forKey: "x"), o.count())   // 1 0
```

### Foundation.OrderedDictionary.removeAll

```swift
@nothrow @bounded
```

Removes every key and value.

```swift
import Foundation
let o = Foundation.OrderedDictionary()
o["x"] = 1
o.removeAll()
print(o.isEmpty())   // true
```

### Foundation.OrderedDictionary.keys

```swift
@bounded
```

Returns the keys, in insertion order.

**Returns:** A new raw array.

```swift
import Foundation
let o = Foundation.OrderedDictionary()
o["b"] = 1
o["a"] = 2
print(o.keys().joined(separator: ","))   // b,a
```

### Foundation.OrderedDictionary.values

```swift
@bounded
```

Returns the values, in insertion order.

**Returns:** A new raw array.

```swift
import Foundation
let o = Foundation.OrderedDictionary()
o["b"] = 1
o["a"] = 2
print(o.values().joined(separator: ","))   // 1,2
```

### Foundation.OrderedDictionary.forEach

```swift
func forEach(_ f: Any)
```

Calls a function with each key and value, in order.

**Parameters**

- `f`: The function, `f(k, v)`.

```swift
import Foundation
let o = Foundation.OrderedDictionary()
o["b"] = 1
o["a"] = 2
var s = ""
o.forEach({ (k, v) in s = s .. k })
print(s)   // ba
```

### Foundation.OrderedDictionary.makeIterator

```swift
@pure @bounded
```

Returns an iterator over the pairs in order, so `for (k, v) in o` works.

**Returns:** The iterator.

```swift
import Foundation
let o = Foundation.OrderedDictionary()
o["b"] = 1
o["a"] = 2
var s = ""
for (k, v) in o { s = s .. k }
print(s)   // ba
```

### Foundation.OrderedDictionary.description

```swift
@bounded
```

Returns the text `String(o)` gives.

**Returns:** The pairs in order.

```swift
import Foundation
let o = Foundation.OrderedDictionary()
o["a"] = 1
print(String(o))   // ["a": 1]
```

### Foundation.OrderedDictionary.#

```swift
@pure @bounded
```

The number of keys.

```swift
import Foundation
let o = Foundation.OrderedDictionary()
print(#o)   // 0
```

### Foundation.OrderedDictionary.__jsonvalue

```swift
static let __jsonvalue
```

The value `JSON.encode` writes for it: its pairs in insertion order.

### Foundation.Data

```swift
class Data
```

Bytes in a growable buffer; `b[i]` reads and writes a byte, 0-based.

```swift
import Foundation
let b = Foundation.Data("hi")
print(b[0], b.count())   // 104 2
```

### Foundation.Data.init

```swift
init(_ contents: Any? = nil)
```

Creates data with initial contents, as `append` takes them.

**Parameters**

- `contents`: A string, a byte, a `Buffer`, a `Data`, or a table of bytes; empty when omitted.

```swift
import Foundation
print(Foundation.Data().isEmpty())   // true
```

### Foundation.Data.reserve

```swift
@bounded
```

Makes room for more bytes, so appends up to that many do not grow the buffer.

**Parameters**

- `more`: The bytes to make room for.

```swift
import Foundation
let b = Foundation.Data()
b.reserve(64)
print(b.count())   // 0
```

### Foundation.Data.append

```swift
func append(_ x: Any)
```

Adds bytes at the end.

**Parameters**

- `x`: A byte (a number 0 through 255), a string, a `Buffer`, a `Data`, or a table of bytes.

```swift
import Foundation
let b = Foundation.Data("hi")
b.append(33)
b.append([33, 33])
print(b.toString())   // hi!!!
```

### Foundation.Data.subscript

```swift
subscript(i)
```

Reads or writes the byte at a 0-based position: `b[i]`. A read out of range gives nil; a write out of range is an error.

```swift
import Foundation
let b = Foundation.Data("hi")
b[0] = 72
print(b.toString(), b[9])   // Hi nil
```

### Foundation.Data.count

```swift
@pure @bounded
```

Returns the number of bytes; `#b` gives the same.

**Returns:** The count.

```swift
import Foundation
let b = Foundation.Data("hi")
print(b.count())   // 2
```

### Foundation.Data.isEmpty

```swift
@pure @bounded
```

Returns whether there are no bytes.

**Returns:** Whether it is empty.

```swift
import Foundation
let b = Foundation.Data("hi")
print(b.isEmpty())   // false
```

### Foundation.Data.removeAll

```swift
@nothrow @bounded
```

Clears all stored bytes, keeping capacity.

```swift
import Foundation
let b = Foundation.Data("hi")
b.removeAll()
print(b.isEmpty())   // true
```

### Foundation.Data.toString

```swift
@pure @bounded
```

Returns the bytes as a string.

**Returns:** The string.

```swift
import Foundation
let b = Foundation.Data("hi")
print(b.toString())   // hi
```

### Foundation.Data.toBuffer

```swift
@bounded
```

Returns a freshly sized `Buffer` copy of the stored bytes.

**Returns:** The `Buffer`.

```swift
import Foundation
let b = Foundation.Data("hi")
print(b.toBuffer().count())   // 2
```

### Foundation.Data.subdata

```swift
@bounded
```

Returns a slice of `count` bytes starting at 0-based `from`.

**Parameters**

- `from`: The 0-based starting byte offset.
- `count`: The number of bytes to copy.

**Returns:** A new `Data`.

```swift
import Foundation
let b = Foundation.Data("tork")
print(b.subdata(from: 1, count: 2).toString())   // or
```

### Foundation.Data.base64EncodedString

```swift
func base64EncodedString() -> String
```

Returns the bytes in Base64 (RFC 4648, with padding).

**Returns:** The text.

```swift
import Foundation
let b = Foundation.Data("hi")
print(b.base64EncodedString())   // aGk=
```

### Foundation.Data.hexEncodedString

```swift
func hexEncodedString() -> String
```

Returns the bytes in lower-case hexadecimal.

**Returns:** The text.

```swift
import Foundation
let b = Foundation.Data("hi")
print(b.hexEncodedString())   // 6869
```

### Foundation.Data.description

```swift
@pure @bounded
```

Returns the text `String(b)` gives.

**Returns:** The byte count, as `"2 bytes"`.

```swift
import Foundation
let b = Foundation.Data("hi")
print(String(b))   // 2 bytes
```

### Foundation.Data.#

```swift
@pure @bounded
```

The number of bytes.

```swift
import Foundation
let b = Foundation.Data("hi")
print(#b)   // 2
```

### Foundation.Data.==

```swift
@pure @bounded
```

Whether two `Data` hold the same bytes.

```swift
import Foundation
print(Foundation.Data("a") == Foundation.Data("a"))   // true
```

### Foundation.Data.fromBase64

```swift
func Data.fromBase64(_, _ s: String) -> Data?
```

Decodes Base64 text, written `Data.fromBase64(s)`.

**Parameters**

- `s`: The text.

**Returns:** A new `Data`, or nil when `s` is not Base64.

```swift
import Foundation
print(Foundation.Data.fromBase64("aGk=")!.toString())   // hi
```

### Foundation.Data.fromHex

```swift
func Data.fromHex(_, _ s: String) -> Data?
```

Decodes hexadecimal text, either case, written `Data.fromHex(s)`.

**Parameters**

- `s`: The text.

**Returns:** A new `Data`, or nil when `s` is not hexadecimal.

```swift
import Foundation
print(Foundation.Data.fromHex("6869")!.toString(), Foundation.Data.fromHex("x"))   // hi nil
```

### Foundation.JSONError

```swift
class JSONError
```

The error JSON throws: an instance whose `message` gives the reason and, when decoding, the line and column.

```swift
import Foundation
let (ok, e) = pcall({ Foundation.JSON.decode("[1,") })
print(ok, e is Foundation.JSONError)   // false true
```

### Foundation.JSONError.message

```swift
let message
```

The error's text.

### Foundation.JSONError.description

```swift
@pure @bounded
```

Returns `message`, which `String(e)` gives.

**Returns:** The message.

### Foundation.JSON

```swift
let JSON
```

Encodes values as JSON text and decodes it (RFC 8259); `JSON.null` is a frozen sentinel that encodes as `null`.

```swift
import Foundation
print(try Foundation.JSON.encode([1, "a", Foundation.JSON.null]))   // [1,"a",null]
```

### Foundation.JSON.encode

```swift
func JSON.encode(_, _ value: Any, _ options: { prettyPrinted: Bool?, sortedKeys: Bool? }? = nil) throws -> String
```

Returns a value as JSON text, written `JSON.encode(value, options)`.

A table whose keys are exactly `1...#t`, or that is empty, is an array; one whose keys are all strings is an object. Foundation's `OrderedDictionary` (in order) and `Set` (as an array) encode as their contents.

**Parameters**

- `value`: A number, string, boolean, `JSON.null` or table.
- `options`: A table: `prettyPrinted` (a two-space indent) and `sortedKeys`, both false when omitted.

**Returns:** The text.
**Throws:** A `JSONError` for other key types, a mix of them, a cycle, NaN, an infinity or a function.

```swift
import Foundation
print(try Foundation.JSON.encode([b: 1, a: true], [sortedKeys: true]))   // {"a":true,"b":1}
```

### Foundation.JSON.decode

```swift
func JSON.decode(_, _ text: String) throws -> Any
```

Returns the value of JSON text, written `JSON.decode(text)`.

Objects become tables with string keys and arrays tables with keys `1...n`; `null` becomes `JSON.null` in an array, is left out of an object, and gives nil at the top level.

**Parameters**

- `text`: The text.

**Returns:** The value.
**Throws:** A `JSONError` with the line and column when the text is malformed or nests deeper than 1000 levels.

```swift
import Foundation
print((try Foundation.JSON.decode("{\"a\": [1, 2]}")).a[2])   // 2
```

### Foundation.Path

```swift
class Path
```

A file path, handled lexically: nothing here touches the file system.

```swift
import Foundation
print(Foundation.Path("a//b/").string)   // a/b
```

### Foundation.Path.string

```swift
let string
```

The path as a string.

### Foundation.Path.init

```swift
@pure @bounded
```

Creates a path; repeated `/` are collapsed and a trailing `/` removed, except the root.

**Parameters**

- `s`: A string or a `Path`.

```swift
import Foundation
print(Foundation.Path("/x//y/").string)   // /x/y
```

### Foundation.Path.isAbsolute

```swift
@pure @bounded
```

Returns whether the path starts with `/`.

**Returns:** Whether it is absolute.

```swift
import Foundation
print(Foundation.Path("/a").isAbsolute(), Foundation.Path("a").isAbsolute())   // true false
```

### Foundation.Path.components

```swift
@bounded
```

Returns the components, without the root.

**Returns:** The components.

```swift
import Foundation
print(Foundation.Path("/a/b").components().joined(separator: ","))   // a,b
```

### Foundation.Path.lastComponent

```swift
@pure @bounded
```

Returns the last component.

**Returns:** It, or nil for `/` and the empty path.

```swift
import Foundation
print(Foundation.Path("/a/b.txt").lastComponent())   // b.txt
```

### Foundation.Path.pathExtension

```swift
@pure @bounded
```

Returns what follows the last `.` of the last component.

**Returns:** The extension, or nil (none for `.hidden`).

```swift
import Foundation
print(Foundation.Path("a/b.tar.gz").pathExtension())   // gz
```

### Foundation.Path.stem

```swift
@pure @bounded
```

Returns the last component without its extension.

**Returns:** The stem, or nil.

```swift
import Foundation
print(Foundation.Path("a/b.txt").stem())   // b
```

### Foundation.Path.appending

```swift
@pure @bounded
```

Returns a new path with components added.

**Parameters**

- `parts`: Strings or `Path`s.

**Returns:** The new path.

```swift
import Foundation
print(Foundation.Path("/a").appending("b", "c").string)   // /a/b/c
```

### Foundation.Path.removingLastComponent

```swift
@pure @bounded
```

Returns the parent path: `"."` for a relative single component, `/` for `/`.

**Returns:** The parent.

```swift
import Foundation
print(Foundation.Path("/a/b").removingLastComponent().string)   // /a
```

### Foundation.Path.lexicallyNormalized

```swift
@bounded
```

Returns the path with `.` removed and `x/..` folded; leading `..` are kept on relative paths.

**Returns:** The normalized path.

```swift
import Foundation
print(Foundation.Path("a/./b/../c").lexicallyNormalized().string)   // a/c
```

### Foundation.Path.description

```swift
@pure @bounded
```

Returns the path's string, which `String(p)` gives.

**Returns:** The string.

### Foundation.Path.==

```swift
@pure @bounded
```

Whether two paths have the same string.

```swift
import Foundation
print(Foundation.Path("a/") == Foundation.Path("a"))   // true
```

### Foundation.Path...

```swift
@pure @bounded
```

Concatenates a path or string with another; the result is a string.

```swift
import Foundation
print(Foundation.Path("a") .. "/b")   // a/b
```

### Foundation.Result

```swift
enum Result
```

A success with a value, or a failure with an error; `switch r { case .success(let v): ... case .failure(let e): ... }` matches the cases.

`Result.success(v)` and `Result.failure(e)` make one, and `Result.catching(body)` gives `.success(body())`, or `.failure(error)` when `body` throws.

```swift
import Foundation
let r = Foundation.Result.catching({ throw "no" })
print(r.isSuccess(), String(r))   // false failure(no)
```

### Foundation.Result.success

```swift
case success(Any)
```

The case of a success, with its value.

```swift
import Foundation
print(try Foundation.Result.success(1).get())   // 1
```

### Foundation.Result.failure

```swift
case failure(Any)
```

The case of a failure, with its error.

```swift
import Foundation
print(pcall({ Foundation.Result.failure("e").get() }))   // false e
```

### Foundation.Result.get

```swift
@bounded
```

Returns the value of a success.

**Returns:** The value.
**Throws:** The error of a failure.

```swift
import Foundation
print(try Foundation.Result.success(5).get())   // 5
```

### Foundation.Result.getOrElse

```swift
@pure @bounded
```

Returns the value of a success, or `fallback` for a failure.

**Parameters**

- `fallback`: The value to return on failure.

**Returns:** The success value or `fallback`.

```swift
import Foundation
print(Foundation.Result.failure("e").getOrElse(0))   // 0
```

### Foundation.Result.isSuccess

```swift
@pure @bounded
```

Returns whether this is a success.

**Returns:** Whether it is `.success`.

```swift
import Foundation
print(Foundation.Result.failure("e").isSuccess())   // false
```

### Foundation.Result.isFailure

```swift
@pure @bounded
```

Returns whether this is a failure.

**Returns:** Whether it is `.failure`.

```swift
import Foundation
print(Foundation.Result.failure("e").isFailure())   // true
```

### Foundation.Result.value

```swift
@pure @bounded
```

Returns the value of a success, or nil for a failure.

**Returns:** The value, or nil.

```swift
import Foundation
print(Foundation.Result.success(5).value(), Foundation.Result.failure("e").value())   // 5 nil
```

### Foundation.Result.error

```swift
@pure @bounded
```

Returns the error of a failure, or nil for a success.

**Returns:** The error, or nil.

```swift
import Foundation
print(Foundation.Result.failure("e").error(), Foundation.Result.success(5).error())   // e nil
```

### Foundation.Result.map

```swift
func map(_ f: Any) -> Result
```

Returns a success with a function of its value; a failure is returned as it is.

**Parameters**

- `f`: The transform of the value.

**Returns:** The new `Result`.

```swift
import Foundation
print(try Foundation.Result.success(2).map({ (x) in x * 10 }).get())   // 20
```

### Foundation.Result.mapError

```swift
func mapError(_ f: Any) -> Result
```

Returns a failure with a function of its error; a success is returned as it is.

**Parameters**

- `f`: The transform of the error.

**Returns:** The new `Result`.

```swift
import Foundation
print(String(Foundation.Result.failure("e").mapError({ (e) in e .. "!" })))   // failure(e!)
```

### Foundation.Result.flatMap

```swift
func flatMap(_ f: Any) -> Result
```

Returns a function's `Result` of a success's value; a failure is returned as it is.

**Parameters**

- `f`: The transform, returning a `Result`.

**Returns:** Its result, or this failure.

```swift
import Foundation
let R = Foundation.Result
print(try R.success(2).flatMap({ (x) in R.success(x + 1) }).get())   // 3
```

### Foundation.Result.flatMapError

```swift
func flatMapError(_ f: Any) -> Result
```

Returns a function's `Result` of a failure's error; a success is returned as it is.

**Parameters**

- `f`: The recovery transform, returning a `Result`.

**Returns:** This success, or `f(error)`.

```swift
import Foundation
let R = Foundation.Result
print(try R.failure("e").flatMapError({ (_) in R.success(9) }).get())   // 9
```

### Foundation.Result.description

```swift
@pure @bounded
```

Returns the text `String(r)` gives.

**Returns:** The case and its value, as `success(5)`.

```swift
import Foundation
print(String(Foundation.Result.success(5)))   // success(5)
```

### Foundation.Duration

```swift
class Duration
```

A length of time, in seconds; durations add, subtract, scale by numbers, divide and compare.

```swift
import Foundation
let D = Foundation.Duration
print(String(D.seconds(1) + D.milliseconds(500)))   // 1.5 seconds
```

### Foundation.Duration.seconds

```swift
let seconds
```

The length, in seconds, a stored field.

```swift
import Foundation
print(Foundation.Duration.milliseconds(250).seconds)   // 0.25
```

### Foundation.Duration.+

```swift
@pure @bounded
```

The sum of two durations.

### Foundation.Duration.-

```swift
@pure @bounded
```

The difference of two durations.

### Foundation.Duration.-

```swift
@pure @bounded
```

The duration negated.

```swift
import Foundation
print(String(-Foundation.Duration.seconds(2)))   // -2 seconds
```

### Foundation.Duration.*

```swift
@pure @bounded
```

A duration scaled by a number, on either side.

```swift
import Foundation
print(String(Foundation.Duration.seconds(2) * 3))   // 6 seconds
```

### Foundation.Duration./

```swift
@pure @bounded
```

A duration divided by a number, which is a duration, or by a duration, which is a number.

```swift
import Foundation
let D = Foundation.Duration
print(D.seconds(6) / D.seconds(2), String(D.seconds(6) / 4))   // 3 1.5 seconds
```

### Foundation.Duration.==

```swift
@pure @bounded
```

Whether two durations are the same length.

### Foundation.Duration.<

```swift
@pure @bounded
```

Whether a duration is shorter than another.

```swift
import Foundation
let D = Foundation.Duration
print(D.milliseconds(1) < D.seconds(1))   // true
```

### Foundation.Duration.<=

```swift
@pure @bounded
```

Whether a duration is at most as long as another.

### Foundation.Duration.description

```swift
@pure @bounded
```

Returns the text `String(d)` gives.

**Returns:** The seconds, or milliseconds below one second, as `"1.5 seconds"` or `"250.0 milliseconds"`.

```swift
import Foundation
print(String(Foundation.Duration.milliseconds(250)))   // 250.0 milliseconds
```

### Foundation.Duration.seconds

```swift
@pure @bounded
```

Makes a duration of seconds, written `Duration.seconds(n)`.

**Parameters**

- `n`: The seconds.

**Returns:** The duration.

### Foundation.Duration.milliseconds

```swift
@pure @bounded
```

Makes a duration of milliseconds, written `Duration.milliseconds(n)`.

**Parameters**

- `n`: The milliseconds.

**Returns:** The duration.

### Foundation.Duration.microseconds

```swift
@pure @bounded
```

Makes a duration of microseconds, written `Duration.microseconds(n)`.

**Parameters**

- `n`: The microseconds.

**Returns:** The duration.

```swift
import Foundation
print(Foundation.Duration.microseconds(2000).seconds)   // 0.002
```

### Foundation.Duration.nanoseconds

```swift
@pure @bounded
```

Makes a duration of nanoseconds, written `Duration.nanoseconds(n)`.

**Parameters**

- `n`: The nanoseconds.

**Returns:** The duration.

```swift
import Foundation
print(Foundation.Duration.nanoseconds(1e9).seconds)   // 1
```

### Foundation.Duration.measure

```swift
@effect(Clock)
```

Runs a function and returns the elapsed time it took, from `OS.clock`, written `Duration.measure(body)`.

**Parameters**

- `body`: The function.

**Returns:** The duration.

```swift
import Foundation
print(Foundation.Duration.measure({ }).seconds >= 0)   // true
```

### Foundation.Date

```swift
class Date
```

A point in time: seconds since 1970-01-01 UTC. A date plus a `Duration` is a date; a date minus a date is a `Duration`.

```swift
import Foundation
let d = Foundation.Date(0)
print(String(d + Foundation.Duration.seconds(60)))   // 1970-01-01T00:01:00Z
```

### Foundation.Date.timeIntervalSince1970

```swift
let timeIntervalSince1970
```

The seconds since 1970-01-01 UTC, a stored field.

### Foundation.Date.init

```swift
@pure @bounded
```

Creates a date from seconds since 1970-01-01 UTC.

**Parameters**

- `timeIntervalSince1970`: The seconds since 1970-01-01 UTC.

```swift
import Foundation
print(Foundation.Date(86400).components()!.day)   // 2
```

### Foundation.Date.timeIntervalSince

```swift
@pure @bounded
```

Returns the seconds from another date to this one.

**Parameters**

- `other`: The other date.

**Returns:** The seconds, negative when `other` is later.

```swift
import Foundation
print(Foundation.Date(10).timeIntervalSince(Foundation.Date(4)))   // 6
```

### Foundation.Date.addingTimeInterval

```swift
@pure @bounded
```

Returns a date some seconds later.

**Parameters**

- `s`: The seconds; negative for earlier.

**Returns:** The new `Date`.

```swift
import Foundation
print(Foundation.Date(0).addingTimeInterval(5).timeIntervalSince1970)   // 5
```

### Foundation.Date.components

```swift
@pure @bounded
```

Returns the calendar fields of the date in UTC.

**Returns:** A table `[year, month, day, hour, minute, second, weekday]`, `weekday` 1 for Sunday, or nil for non-finite timestamps.

```swift
import Foundation
let c = Foundation.Date(0).components()!
print(c.year, c.month, c.weekday)   // 1970 1 5
```

### Foundation.Date.description

```swift
@pure @bounded
```

Returns the date in ISO 8601, UTC, which `String(d)` gives.

**Returns:** The text, as `"1970-01-01T00:00:00Z"`.

```swift
import Foundation
print(String(Foundation.Date(0)))   // 1970-01-01T00:00:00Z
```

### Foundation.Date.+

```swift
@pure @bounded
```

A date plus a `Duration`.

### Foundation.Date.-

```swift
@pure @bounded
```

A date minus a date, which is a `Duration`, or minus a `Duration`, which is a date.

```swift
import Foundation
let DT = Foundation.Date
print(String(DT(90) - DT(30)))   // 60 seconds
```

### Foundation.Date.==

```swift
@pure @bounded
```

Whether two dates are the same time.

### Foundation.Date.<

```swift
@pure @bounded
```

Whether a date is earlier than another.

```swift
import Foundation
print(Foundation.Date(1) < Foundation.Date(2))   // true
```

### Foundation.Date.<=

```swift
@pure @bounded
```

Whether a date is not later than another.

### Foundation.Date.now

```swift
@bounded
```

Returns the current wall-clock date from `OS.time()`, written `Date.now()`.

**Returns:** The current `Date`.

```swift
import Foundation
print(Foundation.Date.now().timeIntervalSince1970 > 0)   // true
```

### Foundation.NumberFormatter

```swift
class NumberFormatter
```

Formats numbers with a set number of fraction digits, grouping and a percent style; set its fields, then call `string(from:)`.

```swift
import Foundation
let f = Foundation.NumberFormatter()
f.usesGroupingSeparator = true
print(f.string(from: 1234567.891))   // 1,234,567.891
```

### Foundation.NumberFormatter.minimumFractionDigits

```swift
var minimumFractionDigits
```

The fewest fraction digits written; 0 by default.

### Foundation.NumberFormatter.maximumFractionDigits

```swift
var maximumFractionDigits
```

The most fraction digits written, rounding; 3 by default.

### Foundation.NumberFormatter.usesGroupingSeparator

```swift
var usesGroupingSeparator
```

Whether the whole part is grouped by thousands; false by default.

### Foundation.NumberFormatter.groupingSeparator

```swift
var groupingSeparator
```

The text between groups; `","` by default.

### Foundation.NumberFormatter.decimalSeparator

```swift
var decimalSeparator
```

The text before the fraction; `"."` by default.

### Foundation.NumberFormatter.numberStyle

```swift
var numberStyle
```

`"decimal"` (the default) or `"percent"`, which multiplies by 100 and adds `%`.

### Foundation.NumberFormatter.string

```swift
@bounded
```

Returns a number formatted, written `f.string(from: x)`.

**Parameters**

- `value`: The number.

**Returns:** The text.

```swift
import Foundation
let f = Foundation.NumberFormatter()
f.numberStyle = "percent"
f.maximumFractionDigits = 1
print(f.string(from: 0.125))   // 12.5%
```

### Foundation.DateFormatter

```swift
class DateFormatter
```

Formats and parses dates with a pattern: `yyyy`, `yy`, `MM`, `M`, `MMM` (Jan), `dd`, `d`, `HH`, `H`, `mm`, `ss` and `EEE` (Mon); text in `'...'` is literal.

```swift
import Foundation
let f = Foundation.DateFormatter()
f.dateFormat = "EEE, d MMM yyyy"
print(f.string(from: Foundation.Date(0)))   // Thu, 1 Jan 1970
```

### Foundation.DateFormatter.dateFormat

```swift
var dateFormat
```

The pattern; `"yyyy-MM-dd HH:mm:ss"` by default.

### Foundation.DateFormatter.timeZone

```swift
var timeZone
```

`"UTC"` (the default) or `"local"` for formatting and parsing.

### Foundation.DateFormatter.string

```swift
@effect(Clock)
```

Returns a date formatted with the pattern, written `f.string(from: date)`.

**Parameters**

- `date`: The date.

**Returns:** The text.

```swift
import Foundation
print(Foundation.DateFormatter().string(from: Foundation.Date(0)))   // 1970-01-01 00:00:00
```

### Foundation.DateFormatter.date

```swift
@effect(Clock)
```

Parses text with the pattern, written `f.date(from: text)`.

Validates calendar fields (including month lengths and leap years).

**Parameters**

- `text`: The text.

**Returns:** The date, or nil when the text does not match the pattern or represents an invalid calendar date.

```swift
import Foundation
let f = Foundation.DateFormatter()
f.dateFormat = "yyyy-MM-dd"
print(f.date(from: "1970-01-02")!.timeIntervalSince1970, f.date(from: "x"))   // 86400 nil
```

### Foundation.ISO8601DateFormatter

```swift
class ISO8601DateFormatter
```

Formats and parses ISO 8601 dates, as `2026-10-19T12:00:00Z`.

```swift
import Foundation
print(Foundation.ISO8601DateFormatter().date(from: "1970-01-01T01:00:00+01:00")!.timeIntervalSince1970)   // 0
```

### Foundation.ISO8601DateFormatter.string

```swift
@pure @bounded
```

Returns a date in ISO 8601, UTC, written `f.string(from: date)`.

**Parameters**

- `date`: The date.

**Returns:** The text.

```swift
import Foundation
print(Foundation.ISO8601DateFormatter().string(from: Foundation.Date(0)))   // 1970-01-01T00:00:00Z
```

### Foundation.ISO8601DateFormatter.date

```swift
@pure @bounded
```

Parses ISO 8601 text, written `f.date(from: text)`; accepts `Z` or an offset (`+02:00`, `+0200`) and fractional seconds.

Validates calendar fields (month lengths, leap years) and numeric timezone offset ranges.

**Parameters**

- `text`: The text.

**Returns:** The date, or nil when the text is malformed or out of range.

```swift
import Foundation
print(Foundation.ISO8601DateFormatter().date(from: "1970-01-01T00:00:01.5Z")!.timeIntervalSince1970)   // 1.5
```

### Foundation.ByteCountFormatter

```swift
class ByteCountFormatter
```

Formats byte counts in decimal units: `999 bytes`, `1.2 KB`, `3.4 MB`, `1 GB`.

```swift
import Foundation
print(Foundation.ByteCountFormatter().string(fromByteCount: 1200))   // 1.2 KB
```

### Foundation.ByteCountFormatter.string

```swift
@pure @bounded
```

Returns a byte count formatted, written `f.string(fromByteCount: n)`.

**Parameters**

- `count`: The bytes.

**Returns:** The text, with one fraction digit at most.

```swift
import Foundation
print(Foundation.ByteCountFormatter().string(fromByteCount: 1))   // 1 byte
```

### Foundation.UUIDError

```swift
class UUIDError
```

The error `UUID.parse` throws for malformed UUID text.

```swift
import Foundation
let (ok, e) = pcall({ Foundation.UUID.parse("not-a-uuid") })
print(ok, e is Foundation.UUIDError)   // false true
```

### Foundation.UUIDError.message

```swift
let message
```

The error's text.

### Foundation.UUIDError.description

```swift
@pure @bounded
```

Returns `message`, which `String(e)` gives.

**Returns:** The message.

### Foundation.UUID

```swift
class UUID
```

A UUID with normalized uppercase text; `UUID()` generates version 4, `UUID.fromString(s)` returns `UUID?`, and `UUID.parse(s)` throws `UUIDError`.

```swift
import Foundation
let u = Foundation.UUID()
print(#u.uuidString)   // 36
```

### Foundation.UUID.uuidString

```swift
let uuidString
```

The text form, upper case, a stored field.

### Foundation.UUID.init

```swift
@effect(Random)
```

Generates a new version 4 UUID using the global random generator.

```swift
import Foundation
print(#Foundation.UUID().uuidString)   // 36
```

### Foundation.UUID.description

```swift
@pure @bounded
```

Returns `uuidString`, which `String(u)` gives.

**Returns:** The text.

### Foundation.UUID.==

```swift
@pure @bounded
```

Whether two UUIDs have the same normalized text.

```swift
import Foundation
let s = "E621E1F8-C36C-495A-93FC-0C247A3E6E5F"
print(Foundation.UUID.fromString(s.lowercased())! == Foundation.UUID.fromString(s)!)   // true
```

### Foundation.UUID.fromString

```swift
@pure @bounded
```

Parses 8-4-4-4-12 hexadecimal UUID text, accepting either case, written `UUID.fromString(s)`.

**Parameters**

- `s`: The text to parse.

**Returns:** A normalized `UUID`, or nil when `s` is invalid.

```swift
import Foundation
print(Foundation.UUID.fromString("e621e1f8-c36c-495a-93fc-0c247a3e6e5f")!.uuidString)   // E621E1F8-C36C-495A-93FC-0C247A3E6E5F
```

### Foundation.UUID.parse

```swift
@bounded
```

Parses 8-4-4-4-12 hexadecimal UUID text, throwing `UUIDError` when invalid, written `UUID.parse(s)`.

**Parameters**

- `s`: The text to parse.

**Returns:** A normalized `UUID`.
**Throws:** A `UUIDError` when `s` is not a valid UUID string.

```swift
import Foundation
print((try Foundation.UUID.parse("e621e1f8-c36c-495a-93fc-0c247a3e6e5f")).uuidString)   // E621E1F8-C36C-495A-93FC-0C247A3E6E5F
```

<!-- tork doc end -->
