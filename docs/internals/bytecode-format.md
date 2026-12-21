# Bytecode file format

All integers are little-endian. Variable-length integers use 7 bits per byte
with the high bit as continuation.

The loader keeps small string and prototype lookup arrays on the C stack.
It initializes the reader's control fields and type map, then fills each
lookup array before referencing it; those scratch arrays need no initial
zero fill, just as the heap arrays used for larger chunks do not.

```
header      4-byte magic ("TORK" by default), format version u8, flags u8
profile     1-byte profile fingerprint (present only when flags & TK_BF_PROFILED)
nonce       12 bytes (present only when flags & TK_BF_ENCRYPTED)
strings     varint count, then for each: varint length, bytes
protos      varint count, then each prototype (children before parents)
main        varint index of the main prototype
```

Header `flags` bits:

- `TK_BF_STRIPPED` (`0x01`): prototype debug names, line tables, and local/upvalue
  names were stripped (`tkc_Options.strip`). Prototypes with `TK_PF_NAMED` retain
  only their label list suffix `"(label1:_:)"` so dynamic labeled calls continue
  to bind; all other prototypes store name index `0`, `linedefined = 0`, and
  `nlineinfo = 0`.
- `TK_BF_ENCRYPTED` (`0x02`): the 12-byte nonce follows the header (and profile
  fingerprint if set); the entire remaining chunk body (`strings`, `protos`,
  constant pools, code words, call-label tables, and `main`) is encrypted at
  rest with ChaCha20 (counter `0`) using the build profile's key (or
  `tk_Config.bytecode_key`).
- `TK_BF_PROFILED` (`0x04`): a 1-byte profile fingerprint follows the header and
  must match `TORK_PROFILE_FP`.

When `libtork` is built with `TORK_PROFILE_HEADER` defined to a generated build
profile header (`tork build --profile`), the header magic bytes, opcode enum
order, instruction `word 0` bit-lane layout, constant kind tags, and builtin IDs
follow that profile, and the runtime disassembler tables (`tk_disasm`, opcode
and builtin name tables) are omitted from the binary. Bytecode built for a
different profile fails to load with a version or format error.

A prototype:

```
maxregs u8, nparams u8, flags u8 (vararg, has-try, async, exports, debug,
        named, call labels), nupvals u8
upvalue descriptors   nupvals × u8 pairs (source kind, index)
code                  varint word count, words
constants             varint count, each: kind u8 + payload
                      (nil, false, true, number f64, integer i64, vector 3×f32,
                       string index, table template [field string indices + values],
                       import path [string indices],
                       jump map [keys + zigzag word offsets])
children              varint count, prototype indices
call labels           with the call-labels flag: varint count, each: varint
                      word offset after its CALL (from the previous one's),
                      varint 2n + r, n × varint label string index + 1
                      (0 = no label)
debug                 varint name string index + 1 (0 = none), varint first line,
                      varint line table size, line table, and with the debug flag:
                      varint local count, each: varint name string index + 1,
                        varint register, varint first word, varint word count,
                      varint upvalue name count (0 or nupvals), each: varint
                        string index + 1 (0 = none)
```

**Local and upvalue names.** Written only at debug level 2
(`tkc_Options.debuginfo`), which sets the
prototype's debug flag; without it the prototype has nothing after its
line table. A local is live in its register over words first..<first + count;
`tk_getlocal` numbers the locals live at an instruction in the order of
their first words ([Debugging](../embedding/c-api.md#debugging)). The loader keeps them in a block of their own,
so prototypes without them pay nothing.

**Call labels.** Written for the `CALL`s whose arguments have labels and
whose callee the compiler did not bind itself
([Calls with labels](instructions.md#calls-with-labels)). The count `n`
stops at the last labeled argument. `r` is 1 when a receiver (a method
call's object, or the new object an initializer gets) comes before those
arguments; it has no label and is not counted. The named flag marks a function that binds by label; its name
string lists its labels.

**Line table.** One byte per instruction holding the zigzag-encoded line
delta from the previous instruction (escape value 0xFF followed by a varint
for large deltas), counted from the line the function starts on. On the first
line lookup the runtime records, for every 256 words, the first instruction
there with its line, so a lookup scans at most 256 entries and loading never
pays for it.

**Failed compiles.** A buffer whose first byte is 0 holds a compile error
message instead of bytecode; `tk_load` pushes the message and returns
`TK_ERRSYNTAX` ([Functions](../embedding/c-api.md#functions)).

The format version is 1 until Tork is released: the instruction set and the
format change without a new version, and bytecode from another build of Tork
is not compatible.
