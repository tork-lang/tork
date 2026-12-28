# Ahead-of-time compiler (`tork build --aot`)

`tork build --aot` is Tork's umbrella Ahead-Of-Time compilation mode (as
opposed to bytecode VM execution). It lowers Tork scripts and packages through
a shared TIR optimization pipeline and dispatches to a pluggable backend
selected with `--backend=<name>` (default: `c` / `tork2c`).

The default **`tork2c`** backend (`--backend=c`, alias `--backend=tork2c`)
emits portable ISO C99 (`Tork → TIR → C99`) with zero LLVM dependency and
builds native executables (via `cc` or `--cc=ftlc`), static or shared
libraries, Apple XCFrameworks, Emscripten WebAssembly modules, or zero-POSIX
C99 projects for consoles and custom game engines. Future direct compilers
(such as `--backend=llvm` or `--backend=native`) slot beneath the same `--aot`
umbrella and TIR pipeline without naming collisions.

Error messages and `Debug.traceback` give the same `file:line` as `tork run`
(`--strip` leaves them out). A function compiled to a direct C call has no frame
of its own, so a traceback shows its line under its caller.

Compiled code runs with the **exact same semantics** as `tork run` — tables,
closures, metatables, coroutines, `async`/`await`, `do`/`catch`, `deinit`,
sandboxes, and labeled calls — while automatically specializing typed hot paths
into unboxed structs, scalar loops, packed containers, and direct C calls.

```sh
# Standalone native executable (default backend: c / tork2c)
tork build --aot -O 2 main.tork -o app
tork build --aot --backend=c -O 2 main.tork -o app

# Compile with FTLC whole-program C backend
tork build --aot --backend=c --cc=ftlc -O 2 main.tork -o app

# Inspect the lowered TIR or generated C99
tork disasm --tir main.tork
tork build --aot --emit-c build/c_out main.tork

# Locked release build (no compiler, no bytecode, no loadString)
tork build --aot --release -O 2 -o dist/
```

---

## Architecture

```
  .tork source
       │
       ▼  libtork compiler + tkt_Checker facts
   TIR (SSA-friendly CFG IR, basic blocks, TRY handlers, types, effects)
       │
       ├──► Effect & yield analysis (coro state machines, bounded loop pruning)
       ├──► Specialization (unboxed scalars, Dual-ABI, structs, packed arrays,
       │                    flat classes, string/map containers, <math.h> & host C calls)
       ├──► Loop analysis (int64 counters, BCE, guarded accumulators, StrBuf)
       ├──► @forbid(Alloc) verification & --report=alloc
       │
       ▼  AotBackend dispatch (--backend=c / tork2c; future: llvm, native)
  tork2c (toolchain/aot/backends/tork2c/)
       │
       ├──► Portable ISO C99 (mod_*.c, tork_aot.h, optional C99/C11 host header)
       └──► cc shard cache | --cc=ftlc | target kit & packager
              ▼
  exe | lib | shared | xcframework | web-wasm32 | portable-c99 c-project
```

- **Zero VM changes.** AOT links against the standard `libtork` runtime plus a
  small support library (`libtork_aot.a`). Dynamic values, GC, coroutines, and
  host C-API modules share the same `tk_State` so AOT code and VM code
  interoperate seamlessly.
- **No AOT-only annotations.** Fast unboxed code, finite `for`-loop fast paths,
  packed `struct` arrays, and C host header calls all happen automatically.
  Safety attributes like `@pure`, `@bounded`, and `@forbid(Alloc)` remain purely
  optional static checks.

---

## Automatic specialization and Dual-ABI

When functions carry concrete parameter or return types (`Double`, `Int`,
`Bool`, `Vector`, `struct`, `[MyStruct]`), the AOT specializer lowers them
automatically:

- **Unboxed locals and arithmetic:** `Double` → `double`, `Int` → `int64_t`
  (two's-complement wrapping semantics preserved), `Bool` → `int`,
  `Vector` → 12-byte `tka_Vec3`.
- **Dual-ABI gradual typing:** Every eligible function emits both a typed C
  fast path (`pN_fast(...)`, `static inline` for pure/small leaves) and a boxed
  VM fallback (`pN_boxed(tk_State *L)`). Typed AOT callers invoke `pN_fast`
  directly; dynamic `Any` or VM callers enter a thin tag-guard thunk that
  dispatches to `pN_fast` when runtime tags match and falls back to `pN_boxed`
  otherwise (preserving metamethods and error messages).
- **Direct `<math.h>` lowering:** Unshadowed `Math.sin`, `Math.cos`,
  `Math.sqrt`, `Math.abs`, `Math.floor`, `Math.ceil`, `Math.round`, `Math.min`,
  `Math.max`, `Math.clamped`, `Math.atan2`, etc. lower straight to `<math.h>`
  calls guarded by `TKI_TF_SAFEENV`.
- **Automatic bounded-loop fast paths:** Finite numeric `for` loops
  (`for i in 1...n`, `for i in 1..<n`) in non-recursive functions automatically
  omit loop interrupt polls and compile as flat fast-ABI C99 functions with zero
  annotations. Unbounded `while`/`repeat` loops continue polling
  `g->interruptreq` by default so sandboxes can interrupt runaway loops (pass
  `--interrupts=off` to omit all loop checks in trusted release builds).
- **Whole-number recursion:** A recursive function that only computes and
  compares `Double`s (`fib`, a factorial) first runs on 64-bit integers. Every
  result is checked: one past 2^53, or a zero with a sign, starts the call over
  with `Double`s, so the answer is always the one `Double`s give.
- **Zero-cost coroutines:** Non-yielding functions compile as ordinary C99
  functions with no state machine or `switch` dispatch. Yielding functions
  emit a resumable continuation state machine (`pN_cont`) that integrates with
  `Task` and `Coroutine`.

Pass `--no-specialize` to disable specialization and emit uniform boxed
`tk_Value` C99 code for debugging or parity comparison.

---

## Value types (`struct`) and packed arrays (`[MyStruct]`)

Use `struct` for flat, fixed-layout value types (game entities, physics
particles, vectors, transforms):

```swift
struct Vec2 {
    var x: Double = 0.0
    var y: Double = 0.0
}

struct Bullet {
    var pos: Vec2 = Vec2(x: 0.0, y: 0.0)
    var vx: Double = 1.5
    var vy: Double = -0.25
    var dmg: Int = 10i
    var active: Bool = true
}

func stepBullets(_ bs: [Bullet], _ count: Double, _ dt: Double) {
    for i in 1...count {
        bs[i].pos.x += bs[i].vx * dt
        bs[i].pos.y += bs[i].vy * dt
    }
}
```

What a `struct` can declare, when it is copied and what is constant are rules of
the language, the same in the VM and in AOT: see
[`struct`](../language/types.md#struct). This section covers how AOT stores
them:
- **Copies:** a copy whose type is known is a C struct assignment; otherwise the
  value is tested at run time and copied if it is a struct.
- **Stack allocation in AOT:** Local `struct` values compile directly to C99
  `typedef struct` stack variables with zero heap allocation and C11
  `_Static_assert` layout verification. A struct is a heap object, as in the VM,
  where untyped code uses it, and in the functions that build one whose default
  has to run (`var seed: Double = roll()`); constant defaults, nested ones
  included, keep it on the stack.
- **Contiguous packed arrays:** Typed `[Bullet]` arrays lower to contiguous
  packed C99 buffers (`tka_PackedArr`, one contiguous allocation for all
  elements) with direct in-place indexed field access (`bs[i].pos.x += ...`),
  `append`, `#bs`, `removeLast`, `removeAll` and `sort`. Every other
  [table method](../language/values.md#table-methods) works too, through a
  lookup by name; those that return a new array, such as `map` and `filter`,
  return an ordinary table. Passing `[Bullet]` across an
  `Any` boundary works transparently through the packed buffer's metamethods:
  untyped code gets a boxed element, and what it writes through a path
  (`xs[i].x = 1`, `xs[i].move()`) is stored back in the buffer.
  - A store past the end grows the array and fills the gap with zeros, where the
    VM keeps a sparse table. A gap of more than 16,777,216 elements, an index
    below 1, or one that is not a whole number is a runtime error.
  - A read past the end gives nil, as in the VM, where the code tests the result:
    `xs[i] == nil`, `if let v = xs[i]`, `xs[i] ?? 0`, `while xs[i] != nil`. Any
    other read past the end is a runtime error, where the VM goes on with nil.
  - An array may grow while a loop or a path uses it, under any name: elements
    are looked up again after a call that may have moved them.
  - It holds only what fits its type: storing an element with a property of
    another type is a runtime error, and so is `xs[i] = nil` before the last
    element. `xs[#xs] = nil` removes the last one, as in the VM.
  - It is not a table to code that asks: `type(xs)` is `"userdata"`, `xs is Table`
    is false, and functions that take the table itself, such as `pairs(xs)` and
    `JSON.encode(xs)`, reject it. `xs.copy()` gives an ordinary table.

---

## Zero-GC budgets (`@forbid(Alloc)`)

AOT automatically avoids heap allocations in specialized scalar and `struct`
loops. If you want the compiler to **enforce** that a frame-update function can
never accidentally allocate on the GC heap, add `@forbid(Alloc)`:

```swift
struct Particle {
    var x: Double = 0.0
    var vx: Double = 1.0
}

@forbid(Alloc)
func stepAll(_ ps: [Particle], _ n: Double, _ dt: Double) {
    for i in 1...n {
        ps[i].x += ps[i].vx * dt
    }
}
```

Both `tork check` (`E1179`) and `tork build --aot` verify that no table/array
literal, boxed `class` allocation, string concatenation, closure capture, or
allocating helper is reachable from a `@forbid(Alloc)` function. AOT also rejects
what always grows an array: `append` and `xs[#xs + 1] = v`. A store at another
index is allowed, and still grows the array when the index is past its end. With
`--no-specialize` structs are heap objects and calls are dynamic, so code that
relies on their direct form is rejected.

---

## Direct C99 host bindings (`--extern-header`)

Host modules written in C work automatically in AOT through the standard VM
C-API (`tk_CFunction`) without any extra setup.

For hot engine functions called thousands of times per frame, pass your host C
header via `--extern-header <host.h>`. AOT scans the header and automatically
lowers matching C prototypes to direct zero-marshal C99 calls — with **zero
annotations** in your `.tork` or `types.tork` files:

```c
/* host_extern.h */
#include "tork.h"

/* Standard C snake_case automatically matches Module.camelCase:
   arena_heal        -> Arena.heal
   arena_set_wave    -> Arena.setWave
   arena_enemy_count -> Arena.enemyCount
   Leading tk_State *L is auto-detected! */
void arena_heal(tk_State *L, double amount);
void arena_set_wave(tk_State *L, double wave);
double arena_enemy_count(tk_State *L);

/* Plain C functions without tk_State *L also work automatically:
   math_fast_noise -> Math.fastNoise (or global fast_noise -> fastNoise). */
double fast_noise(double x, double y);

/* Optional macro when your C function has an unrelated C symbol name: */
TORK_HOST(Arena, shake) void engine_camera_shake(tk_State *L, double amount);
TORK_HOST_GLOBAL(logTick) void custom_log_tick(int64_t frame);
```

How auto-discovery works:
1. **Standard C `snake_case` naming:** `module_member_name(...)` automatically
   binds to `Module.memberName`, and top-level `member_name(...)` binds to
   global `memberName`.
2. **Optional C-side mapping macros:** `TORK_HOST(Mod, member)` and
   `TORK_HOST_GLOBAL(member)` (empty macros defined in `tork.h`) bind any
   arbitrary C symbol name without leaking C linker names into Tork code.
3. **Automatic `tk_State *` detection:** If the first C parameter is
   `tk_State *` (or `struct tk_State *`), AOT automatically passes `L` as the
   hidden first argument while Tork callers pass only the Tork arguments.
   A function that takes only `tk_State *` and returns `int` has the shape of a
   `tk_CFunction`, so it is not bound directly unless `TORK_HOST` names it.
4. **Supported direct ABI types:** `double` (`Double`), `int64_t`/`tk_Integer`
   (`Int`), `bool`/`_Bool` (`Bool`), `int` (a number, unless `types.tork`
   declares it `Bool` or `Int`), `const char *` (`String`, with runtime tag
   guard), `tka_Vec3` (`Vector`), and `void` return.
5. **Safe cross-checking:** When a `types.tork` host definition file is present,
   AOT verifies parameter counts and types and inherits `@pure`/`@nothrow`.
   Optional parameters, multi-return functions, or non-scalar C prototypes
   stay on the standard VM C-API bridge automatically.

The header is looked up as given, then next to the source file. `--emit-c` and
C project output get a copy of it and of the files it includes from its folder.

Inspect resolved direct C calls with:

```sh
tork disasm --tir --extern-header swarm_extern.h swarm.tork
```

---

## Exporting Tork to C, C++, Swift, or Rust (`--emit-header`)

Build a Tork library with `--kind lib` (or `--kind shared` / `--kind xcframework`)
and `--emit-header <out.h>` to generate a self-contained C99/C11 host header:

```sh
tork build --aot -O 2 --kind lib --emit-header sim.h sim.tork -o libsim.a
```

The generated header contains:
- `typedef struct tork_<Name>` definitions for every `public struct` and the
  structs inside it, complete with C11 `_Static_assert(sizeof(...))` and
  `offsetof(...)` layout checks;
- Direct typed C99 entrypoints (`tork_<mod>_<func>(...)`) for every eligible
  `public func` (no VM stack marshaling required when calling from C/C++/Swift/Rust);
- The module loader entrypoint (`tork_<mod>_load(tk_State *L, int env_idx)`).

`<mod>` is the file name without `.tork`. When two files of a package have the
same name it is their whole path, as in `tork_Sources_Game_ai_util_<func>`.
A `public func load` gets no entrypoint, because its name is the loader's.

---

## Parallel builds and SHA-256 shard caching

Multi-module packages compile C99 translation units in parallel across CPU
cores and cache compiled `.o` objects under `.build/aot-cache/` (override with
`TORK_AOT_CACHE_DIR`):

- Cache keys hash the target profile, compiler version, optimization/sanitizer
  flags, `tork_aot.h`, `--extern-header` (if any) with the files it includes,
  and the emitted shard C.
- Editing a single `.tork` module recompiles only that module's shard; unchanged
  modules hit the cache directly.
- Control parallelism with `--shards=auto|<N>`, bypass the cache with
  `--no-cache`, or clear cached objects with:

```sh
tork cache clean
```

---

## Multi-target builds, toolchains, and kits

`tork` manages cross-compilation targets, host toolchain detection, and
precompiled runtime kits (`libtork`, `libtork_aot`, `libtorkhost`, batteries):

```sh
# List all 15 canonical target profiles
tork targets [--json]

# Probe installed host/cross compilers (clang, Xcode/iOS SDK, Android NDK, emcc, mingw)
tork doctor [--json] [--write]

# Build, list, or clean cached per-target runtime kits under $TORK_HOME/kits/
tork kit build <target> [--debug|--release|--modding]
tork kit list [--json]
tork kit clean
```

### Canonical target profiles

| Target ID | Platform | Default `--kind` | Supported `--kind` values |
|---|---|---|---|
| `macos-arm64` | macOS Apple Silicon | `exe` | `exe`, `lib`, `shared`, `xcframework` |
| `macos-x64` | macOS Intel | `exe` | `exe`, `lib`, `shared`, `xcframework` |
| `macos` | macOS Universal (`lipo`) | `exe` | `exe`, `lib`, `shared`, `xcframework` |
| `ios-arm64` | iOS Device | `lib` | `lib`, `xcframework` |
| `iossim-arm64` | iOS Simulator | `lib` | `lib`, `xcframework` |
| `ios` | iOS XCFramework (device + sim) | `xcframework` | `lib`, `xcframework` |
| `android-arm64` | Android arm64-v8a | `shared` | `exe`, `lib`, `shared` |
| `android-x64` | Android x86_64 | `shared` | `exe`, `lib`, `shared` |
| `android` | Android multi-ABI | `shared` | `lib`, `shared` |
| `linux-x64` | Linux x86_64 | `exe` | `exe`, `lib`, `shared` |
| `linux-arm64` | Linux aarch64 | `exe` | `exe`, `lib`, `shared` |
| `windows-x64` | Windows x86_64 | | not supported yet |
| `windows-arm64` | Windows ARM64 | | not supported yet |
| `web-wasm32` | WebAssembly (`emcc`) | `web` | `exe`, `lib`, `web` |
| `portable-c99` | Zero-POSIX C99 (consoles/engines) | `c-project` | `c-project` |

On Windows, `tork` runs and builds bytecode; `tork build --aot` can still write
the C sources with `--emit-c`.

### The C compiler

A plain build takes the first of `--cc`, `TORK_AOT_CC`, `CC` and `cc`. A build
with `--target` or `--release` uses the compiler `tork doctor` lists for the
target (Xcode's clang, the NDK's, `emcc`; `CC` or `cc` for a Linux host) and
ignores `--cc` and `TORK_AOT_CC`. `TORK_AOT_CFLAGS` adds flags.

| Tork level | C compiler flags |
|---|---|
| `-O 0` | `-O0 -g` |
| `-O 1` (default) | `-O1` |
| `-O 2` | `-O3` |
| `--release` | `-O3` at any level; `-O` still sets Tork's own optimizer |

### Where the runtime comes from

An installed `tork` carries the C sources of the runtime and the batteries. The
first AOT build writes them to `$TORK_HOME/src/<version>-<hash>/` (`~/.tork` by
default) and compiles them once per target and configuration into a
[kit](#multi-target-builds-toolchains-and-kits), so it only needs a C compiler and takes longer than
the next ones. In a built Tork repository, or with `TORK_REPO_ROOT` set, `tork`
uses that repository's sources and libraries. `tork kit clean` removes the kits
and the sources.

### Build configurations: `--debug`, `--release`, and `--modding`

| Flag | Runtime kit | Compiler & `loadString` | `.tkb` bytecode | Use case |
|---|---|---|---|---|
| `--debug` (default) | debug kit | included | `mode: .hybrid` targets only | Fast iteration, hot reload, full line info |
| `--release` | release kit (`-DTORK_NO_COMPILER`) | **stripped (0 compiler symbols)** | **zero `.tkb`** | Locked production ship (iOS App Store, consoles, desktop) |
| `--release --modding` | modding kit | included (sandboxed `loadString`) | zero `.tkb` for app code | Shipped games with user mod support |

### Portable C99 export (`--target portable-c99 --kind c-project`)

For Nintendo Switch, PS5, Xbox, Unreal, Godot, or custom C/C++ build systems,
export a self-contained zero-POSIX C99 directory with a `CMakeLists.txt` and
`manifest.json`:

```sh
tork build --aot --release --target portable-c99 --kind c-project -o dist/c_project
```

The exported project uses strict ISO C99 with zero POSIX headers and compiles
directly inside any console or engine toolchain.

---

## Hybrid development and live hot reload (`hosts/torkhost/`)

Packages can mix ahead-of-time native targets with hot-reloadable VM targets
inside one `tk_State` using `mode:` in `Package.tork`:

```swift
let package = Package(
    name: "MyGame",
    products: [.executable(name: "game", targets: ["App"])],
    targets: [
        .library(name: "Core", mode: .aot),
        .library(name: "Gameplay", dependencies: ["Core"], mode: .hybrid),
        .executable(name: "App", dependencies: ["Core", "Gameplay"]),
    ]
)
```

- In **`--debug`** builds, `Core` runs as compiled AOT C99 while `Gameplay`
  runs on the VM and can be hot-reloaded live via `tork_host.h`
  (`hosts/torkhost/include/tork_host.h`). Reloading `Gameplay` preserves all
  `Core` AOT state and rolls back cleanly if a reload introduces a syntax or
  runtime error.
- A `.hybrid` executable gets the program's arguments, like any other.
- A library of a package with `.hybrid` targets defines `tork_product_desc()`,
  which describes all its modules, in `--debug` and `--release` builds and in
  exported C projects; the `--emit-header` header declares it. The host passes
  it to `tkh_open_product` and then uses `require`.
- In **`--release`** builds, every `.hybrid` target is automatically compiled
  to AOT C99 with zero embedded bytecode and linked against the compiler-free
  `TORK_NO_COMPILER` kit.

---

## AOT modules in a sandboxed state

An executable from `tork build --aot` does not freeze its globals. A host that
loads AOT modules into a state it has sandboxed ([Sandbox](../embedding/sandbox.md))
meets one limit today: `String(format:)` is slower on a `tk_sandboxthread`. The
compiled code recognises it only in the state's own globals, and otherwise makes
an ordinary call.

`tk_Config.heap_limit` covers compiled code too. The elements of typed arrays,
the hash tables and the string buffers that AOT keeps outside a VM table come
from the state's allocator, so they count towards the limit, `tk_totalbytes` and
the collector's pace.

---

## Spotting allocations, `struct` vs `class`, and large struct copies

Because `struct` (value type, stack/packed in AOT) and `class` (heap reference
type) look nearly identical at call sites, Tork surfaces allocation behavior
across four layers without adding extra annotations to your code:

1. **Editor cues (`tork lsp`):**
   - `struct` declarations and references emit the `"struct"` semantic token
     and `SymbolKind.Struct` in outlines, so editors style value types
     distinctly from `class`.
   - Hovering over a `struct` shows its value layout size in bytes (and notes
     when a `struct` exceeds 64 B and is costly to copy by value in tight
     loops). Hovering over a `class` shows `class (heap reference)` — plus a
     hint when all its fields are scalar/value and it could be a `struct`.
   - Hovering over a function shows whether the checker infers `Alloc` or
     `zero-alloc`.
2. **Opt-in loop allocation lint (`AllocInLoop` / `W1032`):**
   - Off by default; enable in `.torkrc` for gameplay or hot-path directories:

     ```json
     {
       "lint": {
         "AllocInLoop": "warning"
       }
     }
     ```

   - Flags heap allocations inside `for`, `while`, and `repeat` loops: table
     and array literals, string concatenation (`..`, `..=`) and interpolation,
     closures, and `class` (not `struct`) construction — adding a hint when a
     constructed `class` has only scalar/struct fields.
3. **AOT allocation & escape remarks (`tork build --aot --report=alloc`):**
   - Runs after TIR specialization and prints `file:line: note[aot]: ...` for
     every surviving heap allocation inside a loop (highlighting
     `struct`-eligible classes), every `struct` that escaped to a heap box
     (with the exact escape line and reason), and every large `struct`
     (`> 64 B`) copied or passed by value inside a loop, followed by a one-line
     summary:

     ```sh
     tork build --aot -O 2 --report=alloc game.tork -o game
     # game.tork:48: note[aot]: heap allocation of class 'Enemy' inside loop in 'step' (all fields are scalar; consider 'struct')
     # game.tork:53: note[aot]: large struct 'BigMat' (72 B) passed by value inside loop in 'step'
     # game.tork:60: note[aot]: struct 'Token' boxed on heap in 'emit' (passed to dynamic or non-specialized call)
     # game.tork: note[aot]: alloc summary: 1 loop heap allocation(s), 1 boxed struct(s), 1 large struct copy(s) in loops
     ```

4. **Dev-mode frame allocation profiler (`hosts/torkhost/`):**
   - Uses `libtork`'s `onallocate` callback (pure ISO C99, zero overhead when
     detached) to count per-frame GC bytes and allocations by type (`table`,
     `string`, `closure`, `userdata`, `other`) and warn whenever a frame
     exceeds `budget_bytes` (use `0` for strict zero-GC frame budgets):

     ```c
     #include "tork_host.h"

     tkh_FrameProfiler prof;
     tkh_frame_profiler_attach(L, &prof, 0, NULL, NULL); /* warn to stderr if > 0 B */

     tkh_frame_begin(&prof);
     /* call your per-frame Tork tick here */
     tkh_frame_end(L, &prof);

     tkh_frame_profiler_detach(L, &prof);
     ```

---

## Complete flag reference

| Flag | Effect |
|---|---|
| `--aot` | Compiles via `Tork → TIR → C99` |
| `-O 0\|1\|2` | Optimization level of Tork and of [the C compiler](#the-c-compiler) (default 1) |
| `--target <id>` | Target profile from `tork targets` (default: host) |
| `--kind <kind>` | Output kind: `exe`, `lib`, `shared`, `xcframework`, `web`, `c-project` |
| `--debug` / `--release` | Dev build (default) vs locked compiler-free ship build |
| `--modding` | With `--release`, keeps sandboxed `loadString` for user mods |
| `--emit-c <dir>` | Emits generated C99 sources into `<dir>` without linking |
| `--keep-c` | Retains intermediate generated C99 directory alongside the output |
| `--emit-header <file.h>` | Generates C99/C11 host header for `public struct` and `public func` |
| `--extern-header <file.h>` | `#include`s host C header and auto-binds matching C prototypes |
| `--strip` | Leaves out source lines: error messages and `Debug` have no `file:line` |
| `--interrupts=on\|off` | Controls loop-back-edge interrupt polling (`on` default; auto-elided in bounded `for` loops) |
| `--no-specialize` | Disables type/effect unboxing and fast-ABI specialization |
| `--report=alloc` | Prints AOT loop heap allocation, boxed `struct` escape, and large (`> 64 B`) `struct` loop-copy remarks |
| `--shards=auto\|<N>` | Controls parallel C99 shard compilation |
| `--no-cache` | Bypasses the SHA-256 shard object cache |
| `-o <path>` | Output file or directory path |
