# Functions and the instruction set

## Prototypes and closures

A prototype holds:

- the code array (32-bit words);
- the constant array (values, plus import paths, table templates and the
  jump maps of `JTABLE`, which live in the prototype's block as sorted
  key-offset arrays searched in binary: numbers by value, strings by hash,
  then by address, so that strings of different hashes are in the same
  order in every state with the same hash seed);
- nested prototypes;
- upvalue descriptors: for each upvalue, whether it comes from the parent's
  register (and which) or the parent's upvalue (and which), and whether it is
  a by-value capture of a `let`;
- `nparams`, `maxregs` (at most 255), a vararg flag, an async flag (used by
  the debugger and the type checker only), a flag for a function that binds
  by label ([Calls with labels](#calls-with-labels));
- the call labels: for each `CALL` whose arguments have labels, their labels;
- debug data: name, line table, optional local names.

A closure is a prototype pointer plus its upvalues. Upvalue descriptors live in
the prototype, not in instructions after `CLOSURE`, so creating a closure is
one instruction that walks the descriptor list.

An upvalue box is open (pointing into a thread's stack) or closed (holding its
own value). Open boxes for a thread are kept in a list sorted by stack slot.
`let` values that are never reassigned are captured by value and need no box.

C functions are objects holding a function pointer, a name, and optional
upvalues.

## Encoding

Every instruction is one or two 32-bit words. The opcode determines the
length, so no word ever needs to be decoded to find the next instruction.

```
word 0:   bits 0..7   opcode
          bits 8..15  A    (usually the destination register)
          then either
          bits 16..23 B and bits 24..31 C      (format ABC)
          bits 16..31 D, unsigned or signed    (format AD)
          bits 8..31  E, signed                (format E, long jumps)
word 1:   32-bit operand (constant index, jump offset, or a
          packed pair), only for two-word opcodes
```

Jump offsets are counted in words, relative to the word after the instruction.

## Instruction set

The set is grouped by job. `R(x)` is a register, `K(x)` a constant, `U(x)` an
upvalue. Two-word instructions are marked ².

**Loads and moves**

| Op | Meaning |
|---|---|
| `MOV A B` | `R(A) = R(B)` |
| `COPY A B` | `R(A) = R(B)`, or a copy of it when it is a struct instance ([Metatables](tables.md#metatables)); emitted where a value gets a new home and may be a struct |
| `KNIL A B` | `R(A)..R(A+B) = nil` |
| `KBOOL A B C` | `R(A) = (B != 0)`; if `C`, skip the next instruction |
| `KNUM A D` | `R(A) = D` as a double (small integers) |
| `KCONST A D` | `R(A) = K(D)` |
| `KCONSTX A` ² | `R(A) = K(word1)` for constant arrays over 65535 entries |

**Upvalues and environment**

| Op | Meaning |
|---|---|
| `UGET A B` | `R(A) = U(B)` |
| `USET A B` | `U(B) = R(A)` |
| `UCLOSE A` | close open upvalues at or above `R(A)` |
| `GGET A` ² | `R(A) = env[K(word1.key)]`, cached in `word1.node` |
| `GSET A` ² | `env[K(word1.key)] = R(A)` |
| `GPATH A D` | `R(A)` = resolved import path `K(D)` (e.g. `Bit32.bitNot`), cached in the prototype while the environment is safe |

**Tables**

| Op | Meaning |
|---|---|
| `TNEW A B C` ² | new table; `B` = log2 hash size hint, `word1` = array size hint; `C = 1`: read-only (a `let` array literal, filled by `TFILL`, which stores raw slots) |
| `TCLONE A D` | new table copied from template constant `K(D)` (constant shape literals) |
| `TCLONER A D` | `TCLONE`, read-only: a `let` literal of a constant shape |
| `TSEAL A` | makes the table `R(A)` read-only: a `let` literal with computed keyed values once built, and each module-level `let` literal before the module's chunk returns ([Constant tables](../language/variables.md#constant-tables)) |
| `TOBJ A B C` ² | new table from template `K(word1)` with metatable `R(B)`; `C = 0`: known layout, no finalizer; `C = 1`: known finalizer; `C = 2`: copy unseen ancestors' defaults and check for a finalizer |
| `TGET A B C` | `R(A) = R(B)[R(C)]` |
| `TSET A B C` | `R(B)[R(C)] = R(A)` |
| `TGETN A B C` | `R(A) = R(B)[C + 1]` (constant index 1..256; `C` is the array slot) |
| `TSETN A B C` | `R(B)[C + 1] = R(A)` |
| `TGETF A B` ² | `R(A) = R(B)[K(word1.key)]` with the field cache in `word1.node` |
| `TGETC A B C`, `TGETNC A B C`, `TGETFC A B` ² | `TGET`, `TGETN`, `TGETF`, then `COPY` of `R(A)`: a load that gives the value a new home (`var p = a.pos`) costs one instruction |
| `TSETF A B` ² | `R(B)[K(word1.key)] = R(A)` with field cache |
| `TFILL A B C` ² | `R(A)[word1 + 1 + i] = R(A + 1 + i)` for `i < B` (list literals; `word1` is the first array slot); `C = 0` means up to the top |

**Calls**

| Op | Meaning |
|---|---|
| `SELF A B` ² | `R(A+1) = R(B)`; `R(A) = R(B)[K(word1.key)]`, with method cache; on a table where that is nil, the table method of that name ([Table methods](../language/values.md#table-methods)) |
| `CALL A B C` | call `R(A)` with `B - 1` arguments, keep `C - 1` results (`0` = variable) |
| `RET A B` | return `B - 1` values from `R(A)` (`0` = up to the top) |
| `BUILTIN A B C` ² | if the callee in `R(A)` is still builtin `word1.id` (any function when word 1 has `TK_BIANY`, [Builtin calls](#builtin-calls)), run it inline on `B - 1` arguments; otherwise fall through to the `CALL` that follows |
| `VARARG A B` | copy `B - 1` varargs to `R(A)` (`0` = all); one that is a struct is copied |

**Arithmetic** (the double fast path first; then, out of line, vectors, two
integers ([Values](../language/values.md)), metamethods, and the error. The
integer case is never reached by `Double` code, so it executes the same
instructions as before. Ordered comparisons test two integers after two
numbers, in the same out-of-line path.)

| Op | Meaning |
|---|---|
| `ADD SUB MUL DIV MOD POW IDIV A B C` | `R(A) = R(B) op R(C)` |
| `ADDK SUBK MULK DIVK MODK POWK IDIVK A B C` | `R(A) = R(B) op K(C)` |
| `RSUBK RDIVK A B C` | `R(A) = K(C) op R(B)` |
| `NEG A B` | `R(A) = -R(B)` |

There are no bit-operation opcodes, because Tork has no bitwise operators. `Bit32` functions run through `BUILTIN` ([Builtin calls](#builtin-calls)), which
gives them register-based fast paths; the `Int` functions are ordinary
calls.

**Other operators**

| Op | Meaning |
|---|---|
| `NOT A B` | `R(A) = not R(B)` |
| `LEN A B` | `R(A) = #R(B)` |
| `CAT A B C` | `R(A) = R(B) .. ... .. R(C)` in one pass, converting numbers as `String(x)` does; used for `..` chains |
| `ICAT A B C` | the same, converting every piece as `String(x)` does; string interpolation |
| `ISTYPE A B C` | `R(A) = (tag of R(B) == C)` |
| `ISA A B C` | `R(A)` = whether type table `R(C)` is on the chain of `R(B)`: its metatable, then each type's parent (the `__index` of the type table's own metatable) |

**Branches** (every compare-and-branch is fused)

| Op | Meaning |
|---|---|
| `JMP E` | unconditional forward jump |
| `LOOP E` | backward jump; checks the interrupt flag |
| `JT A D` / `JF A D` | jump if `R(A)` is truthy / falsy |
| `JNIL A D` / `JNNIL A D` | jump if `R(A)` is nil / not nil (`??`, `?.`, `if let`) |
| `JEQ A B` ² / `JNE A B` ² | compare `R(A)` and `R(B)`, jump by `word1` |
| `JLT A B` ² / `JLE A B` ² / `JNLT A B` ² / `JNLE A B` ² | ordered compare and jump: less, less-or-equal, not less, not less-or-equal; `>` and `>=` swap the operands |
| `JEQK A` ² / `JNEK A` ² | compare `R(A)` with constant `word1.k`, jump by `word1.off` |
| `JTABLE A D` | jump table: the jump map `K(D)` holds an offset for each string or number key (dense `switch`); no match falls through |

**Loops**

| Op | Meaning |
|---|---|
| `NFORPREP A D` | numeric loop setup over `R(A)` (start), `R(A+1)` (limit), `R(A+2)` (step); the low bit of `D` selects an exclusive limit (`..<`); jumps past the loop when it runs zero times |
| `NFORLOOP A D` | step, test, jump back; checks the interrupt flag |
| `RFORPREP A D` / `RFORLOOP A D` / `RFORLOOPX A D` | the same for ranges (`a...b`, `a..<b`), whose step is always 1: no step register, no step sign test; `RFORLOOPX` is the exclusive bound. Every range loop uses them ([Instruction set](#instruction-set)'s rule on specialized instructions) |
| `AFORPREP A D` / `AFORLOOP A D` | array-part iteration: `for x in xs` and `enumerated()`; an element that is a struct is copied |
| `GFORPREP A D` / `GFORLOOP A D` | general iteration over tables, `__iter`, or iterator functions; a table's value that is a struct is copied |

**Closures, errors, misc**

| Op | Meaning |
|---|---|
| `CLOSURE A D` | `R(A)` = new closure of child prototype `D` |
| `VARPACK A` | `R(A)` = a new 1-based array table holding the frame's varargs |
| `TRY A D` | install an in-frame error handler: on error, the error value goes to `R(A)` and execution continues at `D` |
| `ENDTRY` | remove the handler installed by the matching `TRY` |
| `THROW A` | raise `R(A)` unchanged (`throw`) |
| `UNWRAP A` | raise "unexpectedly found nil" if `R(A)` is nil (`x!`) |
| `BREAK` | patched over an instruction's opcode byte for a breakpoint or while a thread single-steps; the prototype keeps the opcodes underneath, and the handler runs the `debugbreak` or `debugstep` hook, then that instruction ([Debugging](../embedding/c-api.md#debugging)). Never compiled |
| `COVERAGE E` | counts its runs in `E`, up to its maximum; one before each statement at coverage level 1, and before each expression too at level 2 (`tkc_Options.coverage`, [Debugging](../embedding/c-api.md#debugging)) |
| `NOP` | no operation |

That is about 80 opcodes, fitting the 8-bit field with room to grow. The exact
operands of each are in `libtork/src/bytecode/tk_opcodes.h`: word 1 of field, global and `SELF` instructions holds the key's
constant index and the cached node index (16 bits each),
and the loop instructions
keep their mode (exclusive limit, `enumerated()`) in bit 0 of `D`.
Superinstructions are added only when a benchmark shows a measured win on
general code, never for a single benchmark pattern.

## Interpreter

- One function, `tki_execute`, runs Tork-to-Tork calls without recursing in C.
  A call pushes a frame record and continues in the same loop; a return pops
  it. C recursion happens only for C functions and metamethods.
- Dispatch is a `switch` in standard C99. With GCC or Clang, a `#ifdef` path
  uses a label table so each handler ends with its own indirect jump. The
  label table is aligned to 64 bytes. Otherwise its cache-line placement
  follows whatever data the linker puts before it, and an unrelated change
  elsewhere in the binary could move the interpreter's speed by several
  percent (measured: 7% on `spectralnorm`).
- The program counter, register base and constant base are locals in the loop.
  They are written back to the frame only before something that can raise an
  error or reallocate the stack.
- Handlers put the expected case first: `ADD` checks both tags for double and
  computes immediately; everything else goes to an out-of-line slow path.
- The interrupt flag is a bitmask in the state, read only by
  `LOOP`, `NFORLOOP`, `RFORLOOP`, `RFORLOOPX`, `AFORLOOP`, `GFORLOOP`, calls,
  and long string operations. Straight-line code
  never checks it.
- No per-instruction checks of anything else: no step counter, no debugger
  test, no GC test. GC work happens inside allocation ([Pacing](gc.md#pacing)). Debugger
  breakpoints patch `BREAK` into the code, and so does single-stepping
  ([Debugging](../embedding/c-api.md#debugging)). Normal dispatch pays nothing for either.

## Builtin calls

The compiler emits `BUILTIN` before a `CALL` when the callee is a known library
function reached through a safe environment: the `Bit32` and
`Vector` functions with a fast form, and the `String` and `Buffer` members and
methods that have one (`TK_BUILTINS` in `tk_opcodes.h`).
The builtin runs on registers directly with no frame. If the environment is
no longer safe or the callee was replaced, `BUILTIN` does nothing and the
following `CALL` runs normally. A call of a host's vector constructor
(`tkc_Options.vectorctor`) sets the `TK_BIANY` bit in word 1: it runs
`Vector`'s builtin whatever function the callee is, as long as the
environment is safe.

- **Paths.** A builtin is reached as `lib.name` (`Bit32.bitNot(x)`), as a type
  value's static member (`String.bytes(65)`, `Int.exactly(x)`), or as a type
  value itself (`Int(x)`, `Double(x)`): those callees are tables, so the
  check compares the callee's tag and object with the registered ones.
- **Methods.** A method call whose name is a library method with a fast form
  (`b.readUInt32(at: o)`, `s.bytes(from: i)`) gets `BUILTIN` after its
  `SELF`. `SELF` loads the method and puts the receiver first, which is
  where the fast version expects it, and the same check keeps any other
  receiver correct: its method is not the registered function, so the
  `CALL` runs. When two types share a method name, only the first in
  `TK_BUILTINS` has the fast path.
- **`SELF` on strings and buffers** reads the type's method table (the
  `__index` of its metatable) through the same per-instruction cache as
  vectors.

Global functions such as `type` are ordinary calls. `type` returns one
string per type name, made once per state and kept fixed, so a call interns
nothing.

## Calls with labels

A call whose arguments have labels compiles to a plain `CALL`: no instruction
is added ([Argument labels](../language/functions.md#argument-labels)). When
the compiler knows the callee, it has placed the arguments already and keeps
nothing. Otherwise the labels go into the prototype's call labels: the word
offset after the `CALL`, then for each argument up to the last labeled one,
its label or none ([Bytecode file format](bytecode-format.md)). The loader
keeps them in one block per prototype, sorted by offset, with room for a
cache in each entry.

- **Callees.** A prototype in which a parameter with a default value is
  followed by a labeled parameter has the flag `TK_PF_NAMED`, and its name
  lists its labels (`text(_:style:color:width:)`). `CALL`'s fast path already
  tests the callee's flags for `TK_PF_VARARG`; the same test, with both bits
  in the mask, takes named callees off it, so other calls pay nothing. A
  named Tork callee binds in `tki_bindcall`, and `CALL` then pushes its frame
  as on the fast path. A host function binds by label when its name contains
  `(`; `tki_precall` reads that from a bit in the closure, set on its first
  call, so registering functions never scans names. A callee reached
  through `__call` binds in `tki_precall` too.
- **Binding.** In `tki_precall`, a named callee binds only when the calling
  frame is a Tork frame stopped at a `CALL` whose `A` register holds the
  callee; any other call (from C, a metamethod, a hook) passes its arguments
  in order. It finds the call's entry by binary search on the offset. With
  labels, each labeled argument goes to the parameter with its label and the
  others, in order, to the parameters without one; a label that matches no
  parameter counts as none; the places in between are set to nil. Without an
  entry, the arguments stay in order.
- **Cache.** The places are matched by name once per call site and callee and
  kept in the entry, with the callee's identity: the prototype's id (unique
  in its state, so a reloaded function never matches a stale entry) or the
  host function's name address. A call site that keeps calling the same
  function only moves values: in place, from the last, when the labels are in
  their parameters' order, else through a copy above the arguments.
- **`__call`.** A callee reached through `__call` binds with the called value
  as its first, unlabeled argument, the place `__call` gives it. A class's
  constructor is its type's `__call`, so `Shapes.Vec2(y: 2)` binds `y` from
  another module. A `__namecall` method passes its arguments in order.

## Protected regions

`TRY` pushes a handler record (target offset, error register, frame depth,
stack top) onto a per-thread handler stack. Raising an error inside the frame
unwinds to the innermost handler: it closes upvalues above the region, resets
the stack top, stores the error value, and jumps to the target. This is done
with one `setjmp` per protected entry from C (`tk_pcall`) and per `tki_execute`
entry, not per `TRY`. Inside the interpreter, a raise from a Tork frame
returns to the loop through that single jump buffer, and the loop dispatches
to the handler record. Under wasm, `setjmp`/`longjmp` compile to WebAssembly
exception handling; keeping the jump buffers this few also keeps Emscripten's
JavaScript fallback usable.

Math belongs to an optional battery and uses ordinary calls. Its former builtin
entries are removed, with no compiler recognition or fast implementation.
