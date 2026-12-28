# Tables

## Layout

```c
typedef struct tki_Node {
    tk_Value val;
    tk_Value key;      /* key.tag == NIL means empty; the bytes after the tag hold the chain link */
} tki_Node;

typedef struct tki_Table {
    tki_Obj  h;
    uint8_t  flags;      /* readonly, safe-env, metamethod-absent bits */
    uint8_t  lgcap;      /* log2 of node capacity, 0 when there is no hash part */
    uint16_t pad;
    uint32_t asize;      /* array part capacity */
    uint32_t acount;     /* hint: last known used length of the array part */
    tk_Value *array;     /* number keys 1, 2, ..., asize (key k in slot k - 1) */
    tki_Node *nodes;     /* 1 << lgcap nodes */
    struct tki_Table *meta;
    tki_Obj  *gclist;    /* gray list link */
} tki_Table;
```

A table is 48 bytes on 64-bit and 32 on wasm32. The free-node cursor of the
hash part ([Hash part](#hash-part)) lives in the table's spare 16 bits for hash parts up to
2^15 nodes, and in an 8-byte prefix of larger node arrays, so small hash parts fit a small size class.

## Hash part

- **Chaining inside the node array**. Capacity is a power
  of two. Each key has a main position, `hash & (capacity - 1)`; keys that
  collide are linked into a chain through the 26-bit link stored in the
  key's spare bytes (an offset to the next node, modulo capacity, 0 at the
  end). A new key takes its main position when that node is free. When it
  is taken by a key that is not in its own main position, that key moves to
  a free node and the new key takes its place; otherwise the new key goes to
  a free node linked after the main position. Free nodes are found by a
  cursor that moves down from the top. The hash part grows only when it has
  no free node, so it fills to 100%.
- **Shared nil and empty node.** A table with no hash part points at one
  shared read-only empty node, and a missing key reads one shared nil
  value. Both are read on every such lookup, so each is aligned to its own
  64-byte cache line with GCC and Clang (other compilers keep their default).
  Otherwise their placement follows whatever data the linker puts before
  them, and an unrelated change elsewhere moved `spectralnorm` by several
  percent.
- **Deletion.** Setting a value to nil leaves the key in place as a dead key,
  still in its chain, so `next` can continue an in-progress traversal. The
  collector marks a dead key's tag as dead so it never touches the key's
  object again. Dead keys are dropped on the next resize.
- **Hashing.** Strings use their stored hash. Numbers, integers, booleans and
  pointers go through one 64-bit mixing function. An integer key
  and a number key are different keys (`t[1i]` and `t[1]` are different
  slots), and integer keys always live in the hash part. `NaN` cannot be a
  key.

## Array part

- Holds number keys with whole values `1...asize` (doubles such as `1`, `2`,
  `3`; not `Int` values, which are hash keys); key `k` lives at
  `array[k - 1]`. A lookup converts the double minus one
  to an unsigned index, checks that the conversion was exact and that the
  index is below `asize` (which also rejects keys below 1 and fractional
  keys), and loads. Constant indices
  (`TGETN`) skip the conversion. Assigning to key `asize + 1` grows the array part by doubling, so
  append is amortized O(1) with no hash insert.
- The array part holds at most 2^30 slots, or fewer where their bytes
  would not fit a `size_t` (2^28 - 1 on 32-bit targets such as wasm32).
  Growth stops there; later keys go to the hash part, and a resize past
  the limit raises "not enough memory".
- When the hash part resizes, whole-number keys are counted by power-of-two ranges
  and moved into the array part when that part would be more than half full.
- `#t` is a count `n` with `t[n]` non-nil and `t[n + 1]` nil (0 for an empty
  array part). It uses `acount` as a starting hint and checks those two
  slots; when the hint is wrong it searches the array part with a binary
  search and corrects the hint. Typical cost is two loads.

## Field caches

`t.name`, `t.name = v` and method calls with a constant name use an inline
cache:

- Each such instruction carries the cache in its second word: the key's
  constant index and a node index (16 bits each), rewritten in place on a
  miss.
- On execution, if `nodes[index & mask].key` is the same string pointer as the
  instruction's key, the value is read or written directly. Otherwise the
  normal probe runs and the entry is updated.
- For method calls that miss on the object and hit through `__index`, the
  entry stores the node index in the `__index` table. The common case of a
  class method costs: a probe miss check on the instance, one compare and
  one load on the class table. A method call on a vector whose metatable's
  `__index` is a table supplied by a host uses
  the same entry in that table.
- A method call on a table without a metatable that misses on the table
  uses the entry in the state's table-method table
  ([Table methods](../language/values.md#table-methods)): `xs.append(v)`
  costs a probe miss on `xs`, one compare and one load. A table with a
  metatable reaches the table methods only after the full `__index` lookup
  finds nothing.

Prototypes are owned by one state, so caches need no synchronization.

## Metatables

- A table's `meta` pointer refers to its metatable.
- `flags` holds one "known absent" bit for each of the fast-checked
  metamethods (`__index`, `__newindex`, `__len`, `__eq`, `__call`, `__iter`).
  A bit is set the first time a lookup finds the metamethod missing, and all
  bits are cleared when the metatable is modified. Most metamethod checks are
  then one bit test.
- Class instances are made by `TOBJ`, which marks them (an
  object header bit): a store into one of their type's stored properties,
  named in a hidden `__fields` table or a constructor's frozen field template
  along the type chain, is raw and never calls `__newindex`, including when
  the template's value is nil. Type tables keep
  their constructor and parent in a small metatable of their own (`__call`,
  `__index`).
- A struct's instances are typed objects too, marked by the `flags` bit that
  marks a safe environment on other tables: a struct cannot be an environment.
  `COPY` tests the type tag and that bit, and copies the object with the
  structs in it. `==` without an `__eq` compares two such instances of one
  type property by property, and a new key that is one raises an error. Both
  walks stop at 200 nested structs. A struct's own keys are fixed: a new one
  raises an error, and the collector keeps those whose value is nil.
- An unseen parent's literal defaults come from the template referenced by
  its canonical constructor's first `TOBJ`; a breakpoint at that instruction
  is decoded through the saved original opcode. Before exposing the type's
  metatable through `tk_getmetatable`, the runtime caches this same template
  in that metatable's `__fields`. Before replacing the metatable through
  `tk_setmetatable`, it retains the template on the type table instead. This
  preserves defaults after constructor or metatable mutation. Cached frozen
  layouts use the same non-GC header bit as typed objects, distinguished by
  being read-only; ordinary field-membership tables remain valid.
- Default filling follows the type's retained `__super` references, including
  through a type whose metatable has been replaced. Method lookup and `is`
  continue to follow the metatable chain. The `__super` name is already
  interned by a class declaration with a parent; filling needs no additional
  fixed name in the state.
- When filling a newly cloned instance from unseen ancestors, nil fields
  temporarily hold the instance itself, so adding later keys cannot discard
  their slots or let a farther ancestor replace them. Those sentinels are
  reset to nil before initialization or a collection safe point.
- Metamethods supported: `__index`, `__newindex`, `__call`, `__namecall`,
  `__concat`, `__unm`, `__add`, `__sub`, `__mul`, `__div`, `__idiv`, `__mod`,
  `__pow`, `__len`, `__eq`, `__lt`, `__le`, `__iter`, `__tostring`, `__mode`,
  `__metatable`, `__name`, `__type`. There is no `__gc` metamethod; `deinit` uses the
  finalizer mechanism instead ([Finalization](gc.md#finalization)).

## Read-only tables and safe environments

- The read-only flag is set by a `let` table literal (`TNEW`'s read-only bit,
  `TCLONER` or `TSEAL`, [Constant tables](../language/variables.md#constant-tables)),
  by the loader on exported type tables, and by the host's `tk_freeze`. Every
  write path checks it, which
  costs one bit test on the slow path only (the fast path checks flags as a
  whole).
- **Opaque frozen records.** The `Task` scheduler stores per-task internal
  fields in a frozen table whose `asize` is 0 while `array` holds the hidden
  slots and `acount` records the allocated slot count. Because `asize == 0`,
  all script and C-API table operations (`t[1]`, `rawGet`, `next`/`pairs`,
  `#t`) treat the handle as an empty frozen table, while the GC traces and
  frees all `acount` slots directly.
- A sandboxed environment is marked "safe" when it is created from frozen
  libraries ([Sandbox and interrupts](../embedding/sandbox.md)). While it is safe, `import`-style global lookups
  (`Bit32.bitNot`) are resolved once and cached in the prototype, and calls to known builtins use the builtin-call instruction ([Builtin calls](instructions.md#builtin-calls)).
  The safe flag is cleared by a store that adds a key visible through the
  environment's `__index` chain (it would shadow a library or builtin) and by
  a change of its metatable; other new globals keep it.
