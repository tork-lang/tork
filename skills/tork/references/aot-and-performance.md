# AOT Compiler (`--aot` / `tork2c`), `struct` Layouts, C Interop & Allocation Visibility

`tork build --aot` compiles Tork programs ahead of time into native binaries, libraries, WebAssembly, or portable C99 projects. `--aot` is the umbrella ahead-of-time mode; code generation is pluggable via `--backend`:

- **Default backend (`--backend c` / `--backend tork2c`):** The `tork2c` backend (`toolchain/aot/backends/tork2c/`) lowers canonical Tork chunks through TIR into portable ISO C99 (`Tork -> TIR -> C99`), linked against `libtork` and `libtork_aot.a` (`toolchain/aot/`).
- **C compiler selection (`--cc`):** Defaults to the platform C99 compiler (`cc`/`clang`/`gcc`). Pass `--cc ftlc` for whole-program native executables (`--kind exe`) using the FTLC C compiler when available (`tork doctor` lists installed backends and C compilers).

There are **zero AOT-only annotations**: scalar unboxing, flat closed classes, packed arrays, loop string builders, specialized local maps, bounded-loop fast paths, and direct C host calls happen automatically from ordinary Tork types and C headers.

---

## 1. Automatic AOT Optimizations (No Special Annotations)

- **Scalar unboxing & Dual-ABI:** Concrete `Double` -> `double`, `Int` -> `int64_t` (wrapping arithmetic preserved), `Bool` -> `int`, `Vector` -> 12-byte `tka_Vec3`. Eligible functions emit both a typed C fast path (`pN_fast`, `static inline` for small leaves) and a boxed VM fallback (`pN_boxed(tk_State *L)`), with a tag-guard thunk for dynamic `Any`/VM callers.
- **Flat closed classes:** Closed `class` types without dynamic metamethods lower to fixed C structs with direct typed field slots (`double`/`int64_t`/`int`/`tk_Value`) instead of hash-table lookups.
- **Packed arrays & synthesized records:** Typed `[Double]`, `[Int]`, `[String]`, `[MyStruct]`, and homogeneous local record arrays compile to contiguous typed storage with direct indexing, `append`, `#arr`, and specialized in-place `.sort(by:)`.
- **String & formatting fast paths:** Compile-time `String(format:)` lowering emits direct C formatting without runtime format-string parsing; string concatenation in loops (`s ..= ...`) lowers to a reusable `StrBuf` accumulator to avoid quadratic copies.
- **Specialized local maps & guarded accumulators:** Local `[Double: V]` / `[Int: V]` / `[String: V]` tables can specialize to unboxed `NumMap` / `StrMap` hash tables; integer-valued `Double` loop accumulators use guarded 53-bit integer fast paths.
- **Direct `<math.h>` & bounded-loop fast paths:** Unshadowed `Math.*` scalar ops lower to `<math.h>` (guarded by `TKI_TF_SAFEENV`). Finite numeric `for` loops (`for i in 1...n`, `for i in 1..<n`) in non-recursive functions automatically elide loop interrupt polls; unbounded `while`/`repeat` loops poll `g->interruptreq` unless `--interrupts=off` is passed.
- **Coroutines:** Non-yielding functions compile as plain C99 functions; yielding functions emit resumable continuation state machines (`pN_cont`).

---

## 2. Value Types (`struct`) & Packed Arrays (`[MyStruct]`)

```tork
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

    func speedSq() -> Double { vx * vx + vy * vy }
}
```

- **Allowed field types:** `Double`, `Int`, `Bool`, `Vector`, and nested `struct` (no cycles, no `String`/table/class/function fields).
- **Disallowed on `struct`:** superclass inheritance (`E1130`), `deinit` (`E1125`), `subscript`, and `override` (`E1175`).
- **Semantics:** Copied whenever it gets a new home (`var b = a`, argument, return, `var item = arr[i]`), the same in VM and AOT. Paths (`arr[i].pos.x += dt`) mutate in place without copying.
- **AOT lowering:** Local `struct`s compile to C99 stack structs (0 B GC); typed `[Bullet]` arrays compile to contiguous `tka_PackedArr` buffers with direct `append`, `#arr`, `removeLast`, `removeAll`, `sort`, and transparent `Any` boundary metamethods. Other table methods work through a lookup.
- **Not a table:** in AOT a `[MyStruct]` array has `type(xs) == "userdata"`; pass `xs.copy()` to `pairs`, `JSON.encode` and other functions that take a table.
- **Defaults that run** (`var seed: Double = roll()`) make a struct a heap object where it is built; keep defaults constant in hot code.
- **Size rule of thumb:** Keep hot-path structs `<= 64 B` (<= 8 `Double`s). Structs over 64 B are flagged in `tork lsp` hover and `tork build --aot --report=alloc` when copied or passed by value inside loops; prefer in-place updates inside `[MyStruct]` or a closed `class` for large objects. See [`../examples/structs_aot.tork`](../examples/structs_aot.tork).

---

## 3. Direct C99 Host Bindings (`--extern-header`)

Pass a C header via `--extern-header <host.h>` to `tork build --aot` or `tork disasm --tir`:

```c
/* host_extern.h */
#include "tork.h"

/* Standard C snake_case auto-maps to Module.camelCase:
   arena_heal     -> Arena.heal
   arena_set_wave -> Arena.setWave
   Leading tk_State *L is auto-detected! */
void arena_heal(tk_State *L, double amount);
void arena_set_wave(tk_State *L, double wave);

/* Plain C functions without tk_State *L also auto-bind (global or Module.member): */
static inline double fast_mix(double a, double b) { return a * 2.0 + b; }

/* Optional C-side mapping macros (empty macros in tork.h) for non-matching C names: */
TORK_HOST(Arena, shake) void engine_camera_shake(tk_State *L, double amount);
TORK_HOST_GLOBAL(logTick) void custom_log_tick(int64_t frame);
```

- **Supported direct ABI types:** `double` (`Double`), `int64_t`/`tk_Integer` (`Int`), `bool`/`_Bool` (`Bool`), `int` (a number unless `types.tork` says `Bool` or `Int`), `const char *` (`String`, runtime tag-guarded), `tka_Vec3` (`Vector`), and `void` return.
- When `types.tork` is present, AOT cross-checks parameter counts/types and inherits `@pure`/`@nothrow`; incompatible or variadic signatures safely stay on the VM C-API bridge.

---

## 4. Exporting Tork to C/C++/Swift/Rust (`--emit-header`)

```sh
tork build --aot -O 2 --kind lib --emit-header sim.h sim.tork -o libsim.a
```

Emits a self-contained C99/C11 header with:
- `typedef struct tork_<Name>` + C11 `_Static_assert(sizeof(...))` and `offsetof(...)` for every `public struct`.
- Direct typed C99 entrypoints (`tork_<mod>_<func>(...)`) for eligible `public func`s (structs passed via `const tork_<Name> *`).
- Module loader `tork_<mod>_load(tk_State *L, int env_idx)`.

---

## 5. Spotting Allocations, Boxed Escapes & Large Struct Copies

Use Tork's four zero-annotation visibility layers together (see also [`traps.md`](traps.md)):

1. **Editor (`tork lsp`):**
   - `struct` emits semantic token `"struct"` and `SymbolKind.Struct` (`23`).
   - Hover shows `struct` byte size (and warns when `> 64 B`), `class` heap-reference status (+ `consider struct` when all fields are scalar/struct), and function inferred `Alloc` vs `zero-alloc`.
2. **Opt-in lint rule (`AllocInLoop` / `W1032`):**
   - Enable in `.torkrc` (`{"lint": {"AllocInLoop": "warning"}}`) for gameplay/hot-path folders.
   - Flags table/array literals, string `..`/`..=`/interpolation, closures/nested `func`, and `class` (not `struct`) constructors inside `for`/`while`/`repeat` loops.
3. **AOT remarks (`tork build --aot --report=alloc`):**
   - Prints `file:line: note[aot]: ...` after TIR specialization for:
     - Surviving heap allocations inside loops (with `all fields are scalar; consider 'struct'` on eligible classes);
     - Boxed/escaped `struct`s with the exact escape line and reason (`passed to dynamic or non-specialized call`, `stored in untyped table or array`, etc.);
     - Large `struct` (`> 64 B`) value copies and by-value calls inside loops;
     - One-line module summary (`alloc summary: N loop heap allocation(s), M boxed struct(s), K large struct copy(s) in loops`).
4. **Dev-mode frame GC profiler (`hosts/torkhost/include/tork_host.h`):**

```c
#include "tork_host.h"

tkh_FrameProfiler prof;
tkh_frame_profiler_attach(L, &prof, 0, NULL, NULL); /* 0 B strict budget; warns to stderr */

tkh_frame_begin(&prof);
/* run per-frame Tork tick */
if (tkh_frame_end(L, &prof)) {
    /* prof.stats.bytes, prof.stats.allocs, prof.stats.hot_type ("table"/"string"/...) */
}

tkh_frame_profiler_detach(L, &prof);
```

---

## 6. Multi-Target Builds, Kits, Shard Caching & Hybrid Hot Reload

```sh
tork targets [--json]                         # 15 canonical target profiles
tork doctor [--json] [--write]                # probe backends (c/tork2c), cc, ftlc, Xcode/iOS, NDK, emcc
tork kit build <target> [--debug|--release|--modding]
tork kit list [--json] | clean
tork cache clean                              # clear .build/aot-cache/ (auto-invalidated by header hashes)
```

| Target ID | Output kinds (`--kind`) | Notes |
|---|---|---|
| `macos-arm64`, `macos-x64`, `macos` | `exe`, `lib`, `shared` | `macos` builds universal `lipo` binary |
| `ios-arm64`, `iossim-arm64`, `ios` | `lib`, `xcframework` | `ios` bundles device + simulator XCFramework + `module.modulemap` |
| `android-arm64`, `android-x64`, `android` | `lib`, `shared` | Android NDK JNI-ready `.so` |
| `linux-x64`, `linux-arm64` | `exe`, `lib`, `shared` | Desktop/server native |
| `windows-x64`, `windows-arm64` | none | Not supported yet; use bytecode |
| `web-wasm32` | `web`, `lib` | Emscripten `.js` + `.wasm` |
| `portable-c99` | `c-project` | Zero-POSIX ISO C99 + `CMakeLists.txt` + `sources.json` (consoles/engines) |

Build configurations:
- **`--debug` (default):** Keeps line info and `mode: .hybrid` VM modules for live reload via `tkh_reload_module` (preserving AOT core state across reloads with transactional rollback on error).
- **`--release`:** Compiles all targets (including `.hybrid`) to AOT C99, links the `TORK_NO_COMPILER` kit, embeds 0 `.tkb` bytecode, and omits `loadString`.
- **`--release --modding`:** Same locked AOT release for app code, while keeping sandboxed `loadString` for user mods.
- **Shard cache:** Generated C shards in `.build/aot-cache/` are keyed by SHA-256 of shard C source plus the contents of the AOT runtime headers (`tork_aot.h`, `tork.h`), so runtime header changes invalidate stale objects automatically.
