# Strings

```c
typedef struct tki_String {
    tki_Obj  h;
    uint8_t  flags;     /* string flags (such as orphan) */
    uint8_t  pad;
    int16_t  atom;      /* cached metamethod / reserved index */
    uint32_t hash;
    uint32_t len;
    struct tki_String *chain;   /* intern table bucket chain */
    char     data[];            /* len bytes plus a terminating 0 */
} tki_String;
```

- **All strings are interned.** Equality is pointer equality. A string used as
  a table key needs no hashing at lookup time.
- **Hash.** A seeded multiply-rotate hash over every byte, 8 bytes per step. The seed comes from the host at state creation
  (`tk_Config.hash_seed`); a host that runs untrusted scripts should pass a
  random seed.
- **Intern table.** A power-of-two bucket array with chains, resized at a load
  factor of 1. Strings are swept from it during the GC's sweep phase. When a
  sweep leaves it under a quarter full, the end of that sweep halves it in
  steps, moving a few hundred upper buckets onto their lower halves at a time
  (lookups follow the moved buckets), so no step rehashes the whole table; a
  full collection shrinks it to fit at once.
- **Building strings.** Concatenation and formatting write into a per-state
  scratch buffer and intern the result once. No intermediate strings.

The string metatable's `__index` is the string method table (not a global),
so `s.uppercased()` works by method lookup, cached per instruction
([String methods](../library/README.md#string-methods)).
