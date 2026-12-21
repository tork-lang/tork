# Collections

Raw tables are the standard array and dictionary representation. Array
literals and `Array(repeating:count:)` create arrays. There is no Array copy
initializer or Foundation Array/Dictionary wrapper. To copy array elements,
iterate `for (i, x) in input.enumerated()` into a fresh array, or map the
identity function. `copy()` retains its existing full-table/metatable behavior.
Ordinary table equality remains identity; use `contentsEqual` to compare
stored contents explicitly. Table-method lookup retains its existing fallback:
a stored key named like a method wins, and metatables keep their existing rules.

## Array operations

All new sequence methods traverse contiguous numeric keys starting at Double
key 1 and stop at the first stored nil; unrelated hash entries are ignored.
Use normal `for (i, x) in a.enumerated()` syntax for indexed iteration. There
is no separate enumerated method or saved-iterator workaround.

| Operation | Contract |
|---|---|
| `map(f)` | New raw array, callback receives each element; retains input indices, so nil results leave holes |
| `compactMap(f)` | New raw array, packs non-nil callback results |
| `flatMap(f)` | New raw array, concatenates the contiguous sequences returned by the callback |
| `filter(f)` | New raw array of elements accepted by the predicate |
| `reduce(initial, f)` | Callback receives accumulator and element, returns the next accumulator |
| `forEach(f)` | Calls the callback with each element, returns no value |
| `allSatisfy(f)` | True if all elements satisfy the predicate, including an empty sequence |
| `first()`, `last()` | The first/last sequence element, or nil |
| `lastIndex(value)` | Last matching sequence position, or nil |
| `containsWhere(f)`, `firstIndexWhere(f)`, `firstWhere(f)`, `lastIndexWhere(f)`, `lastWhere(f)` | Explicit predicate searches; callback receives the element |
| `reversed()` | New raw array in reverse sequence order |


Existing core contains/firstIndex search for values, including functions;
they never execute an element as a predicate. Existing append/remove/sort,
copy/count and other core methods keep their contracts. `#a` and `a.count()`
remain distinct: count walks all stored keys, including hash entries. New
callback-based operations retain ordinary suspension, effects and errors.
Array results have no source metatable or unrelated hash entries.

## Dictionary operations

These methods traverse every stored array and hash entry in the existing
unspecified raw order, bypassing __iter and __index. They do not guess a
collection's intended domain from its shape.

| Operation | Contract |
|---|---|
| `keys()`, `values()` | Fresh raw arrays of all stored keys/values |
| `mapValues(f)` | New raw table with the same keys; callback receives each value; nil removes the result entry |
| `filterEntries(f)` | New raw table; predicate receives key and value |
| `forEachEntry(f)` | Callback receives key and value; no result |
| `merge(other, uniquingKeysWith:)` | Mutates the receiver; conflict callback receives old/new values; new value wins when omitted; nil removes that entry |
| `updateValue(value, forKey:)`, `removeValue(forKey:)` | Mutate one raw key and return its previous value; nil removes it |
| `contentsEqual(other)` | Explicit shallow comparison of all stored entries |

Mutation respects readonly tables and bypasses __newindex. Results are new
raw tables without source metatables. Counts are computed from stored entries;
there is no cached count or wrapper representation.

## Shallow contents equality

Both operands must be tables with exactly the same raw key set. Int and
Double keys remain distinct. Each corresponding value is compared as
`leftValue == rightValue` using ordinary equality, including its effects and
errors. Traversal and key lookup bypass __iter and __index, and the operands'
top-level __eq is not called. Metatables are not compared. Nested tables are
ordinary values: shared references can compare equal, distinct tables do not
become deeply equal, and cycles cause no recursive walk. Even the same table
is walked, so stored NaN values do not receive an identity shortcut. Expected
cost is O(n + m), excluding user-defined equality work. Normal method lookup
occurs before the comparison; the comparison itself uses raw traversal and
lookup.

Optional Foundation Set, Deque and OrderedDictionary retain their distinct
representations and guarantees. Their methods that return arrays now return
raw arrays. JSON remains an optional Foundation facility and encodes raw
arrays/dictionaries directly; ordered dictionaries and sets retain their
existing JSON hooks.

Random selection and permutation belong to the Math battery:
`Math.shuffle(table, generator?)`, `Math.shuffled(table, generator?)` and
`Math.randomElement(table, generator?)`. They require `import Math`; no
table-method forms remain.
