# Values and memory

## Values

### Layout

A value is 16 bytes:

```c
typedef struct tk_Value {
    union {
        double       num;
        int64_t      i64;
        void        *ptr;      /* light userdata */
        struct tki_Obj *obj;   /* any collectable object */
        float        vec[2];   /* vector x, y */
        int          b;        /* boolean */
    } u;
    union {
        float        vz;       /* vector z */
        uint32_t     ltag;     /* light userdata tag */
    } x;
    uint8_t  tag;
    uint8_t  pad[3];
} tk_Value;
```

Rationale:

- 16 bytes keeps a value in two machine words, so register moves are two loads
  and two stores, and tables pack two values per 32-byte node.
- The type tag is a separate byte, not NaN-boxing. NaN-boxing would make
  doubles cheaper to store but makes `int64` and vectors impossible to hold
  inline, and both are core types.
- A vector holds three floats inline. Vector math never allocates.

### Type tags

| Tag | Type | Collectable |
|---|---|---|
| 0 | nil | no |
| 1 | boolean | no |
| 2 | number (double) | no |
| 3 | integer (int64) | no |
| 4 | vector (3 × float) | no |
| 5 | light userdata (pointer + 32-bit tag) | no |
| 6 | string | yes |
| 7 | table | yes |
| 8 | function (Tork closure or C function) | yes |
| 9 | userdata | yes |
| 10 | buffer | yes |
| 11 | thread | yes |

Internal object kinds that never appear in a value: function prototype (12),
upvalue box (13), dead key (14), namecall sentinel (15).

`tag >= 6` is the "collectable" test. `nil` is tag 0 so a zeroed value is nil,
and a zeroed register file is valid.

## Objects and memory

### Object header

Every collectable object starts with a 4-byte header:

```c
typedef struct tki_Obj {
    uint8_t kind;      /* type tag or internal kind */
    uint8_t gcbits;    /* color and GC flags */
    uint8_t sclass;    /* allocator size class, or 0xFF for a large block */
    uint8_t memcat;    /* host memory category */
} tki_Obj;
```

There is no `next` pointer. The collector finds objects by walking allocator
pages ([Allocator](#allocator)), so the header stays at 4 bytes instead of 16. The remaining
bytes up to 8-byte alignment are used by each object for its own small fields.

### Allocator

The host supplies one function:

```c
typedef void *(*tk_Alloc)(void *ud, void *ptr, size_t osize, size_t nsize);
```

The runtime does not call it for every object. Small objects come from pages:

- **Size classes.** Requests are rounded up to one of a fixed set of classes:
  multiples of 8 bytes up to 128, then steps of 16 up to 256, 32 up to 512
  and 64 up to 1 KB, so internal waste stays low in every range. The classes are
  tuning data, not part of the format.
- **Pages.** A page is a 16 KB block from the host (32 KB for size classes
  over 512 bytes) holding objects of one size class. It keeps a free list threaded through its free slots and a count of
  live objects. Pages with free slots are on a per-class list.
- **Large blocks.** Anything over 1 KB goes straight to the host, prefixed by
  a 16-byte record linking it into the large-block list for sweeping.
- **Release.** An emptied block page stays in its class for reuse. The
  collector returns it to the host when it finds it still empty one cycle
  later, unless it is the only page of its class. An
  object page a sweep empties is kept while that sweep has kept less than
  320 KB of them, and returned at once otherwise, never the only page of its
  class. A full
  collection returns the empty pages, keeping one in each class that holds
  nothing.
- **First page.** The first page a size class ever gets, block or object,
  is a quarter of the normal size.
- **Non-GC memory** (table arrays and nodes, stacks, prototype code) is
  accounted per memory category. Blocks up to 1 KB come from size-class pages
  on page lists of their own, which the sweep never walks, and are freed
  explicitly with their size; larger blocks go to the host directly. Their emptied pages are released as in **Release**. A block whose class has no page yet, or one full
  page, takes a free slot of the next larger class that has one, up to
  twice its size, so neither the first block of a class nor the first after
  its first page costs a page.

A memory category is a byte the host sets per thread (`tk_setmemcat`). Each
allocation is charged to the current category, so a host can account memory
per script. The host can cap total heap size with `tk_Config.heap_limit`; an allocation over the cap raises "not enough memory" as an
ordinary error.

**Memory cage**. After `tk_setmemorycage(L, alloc,
ud)`, called right after `tk_newstate`, every object page and every large
object comes from the cage's allocator, with type `TK_TNONE` for a page
and the object's type for a large object; table parts, stacks, code and
the other non-GC blocks stay with the state's allocator. Pages made before
the cage are flagged as the host's and go back there. The heap limit
counts both.

**Allocation callbacks**. `tk_Callbacks.onallocate`
hears of every object after it is made (a userdata once its tag is set)
and every non-GC block, with the block's old size when it grew in place;
`onfree` hears of each before it is freed. The fast paths never test
them: each page list has a fast head the fast path takes from, which
`tk_callbacks` clears (arming the list), so every allocation goes to the
slow path that reports it; the end of a collection cycle restores the
fast heads when both callbacks are unset. A host therefore sets them
through a pointer from a fresh `tk_callbacks` call.

### Accounting

The state keeps total bytes, bytes per category, and GC debt ([Garbage collector](gc.md)). All of them
are updated with plain additions on the allocation path.
