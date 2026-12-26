---
name: tork
description: Write, type-check, lint, test, format, AOT-compile, profile, embed, and release-harden Tork programs accurately. Use when editing `.tork`, `Package.tork`, `types.tork`, `.torkrc`, or C host headers (`--extern-header`), running `tork` CLI tools (`check`, `lint`, `fmt`, `test`, `build --aot`, `disasm --tir`, `targets`, `doctor`, `kit`, `symbolicate`), or embedding `libtork` / `torkhost` in C/C++.
---

# Tork Development Skill

Tork is a small, fast, embeddable, dynamically typed language with Swift-inspired syntax, a pure-C99 core (`libtork`), and an ahead-of-time C99 compiler (`tork build --aot`). Type annotations, attributes, and contracts are checked statically by `tork check`, erased in bytecode, and used automatically by `tork build --aot` to emit unboxed C99, stack/packed `struct`s, and direct C host calls without AOT-only annotations.

## Critical Differences from Swift & Lua (Avoid Common Mistakes)

- **`struct` vs `class`:**
  - Use `struct` for flat, fixed-layout value types: stored properties must be scalar (`Double`, `Int`, `Bool`, `Vector`) or nested `struct` (no `String`/table/class fields, no inheritance, no `deinit`, no `subscript`, no `override`, no cycles -> `E1175`/`E1130`/`E1125`). Copies by value on assign/call/return in **both** VM and AOT; compiles to stack C99 structs and contiguous packed arrays (`[MyStruct]`) in AOT. Keep hot-path structs compact (`<= 64 B`).
  - Use `class` for heap reference types (inheritance, `deinit`, `subscript`, string/collection/reference fields). Both `class` and `struct` automatically receive a memberwise initializer (`Point(x: 1, y: 2)`) when no explicit `init` is declared.
  - Never invent `@value` or `@extern` annotations — Tork uses `struct` for value types and automatic standard C `snake_case` header discovery (`--extern-header`) for direct C host calls.
- **`let` table literals are read-only:** `let xs = [1, 2]` cannot be mutated (`append`, index assignment, field store -> `E1168`). Declare mutable arrays/dictionaries with `var`.
- **1-based indexing for arrays and strings; 0-based for buffers/bits:**
  - Arrays & strings start at `1`; `#xs` is length (`#s` is UTF-8 byte length; `s.count()` is character count).
  - Buffers (`b.readUInt32(at: 0)`), `Bit32`/`Int` bit offsets, and file offsets start at `0`.
- **No `string`, `table`, `buffer`, `ipairs`, `tostring`, `tonumber`, `typeof` globals:**
  - Conversions are type initializers: `String(x)`, `Double(s)`, `Int(x)`, `Int(exactly: x)`, `Int(s, radix: 16)`, `Buffer(count: n)`, `Buffer(s)`.
  - String, table, and buffer operations are methods: `s.uppercased()`, `s.substring(from: 1, to: 4)`, `xs.append(v)`, `b.writeUInt32(v, at: 0)`.
  - Iterate indexed arrays with `for (i, x) in xs.enumerated()` (never `ipairs`).
  - Reflection: `type(of: x)` (primitive tag) and `typeName(of: x)` (class/struct/host type name).
- **`Int` vs `Double` do not mix:** `Int` literals end with `i` (`42i`). `2i + 1` is an error; keep arithmetic within one numeric type.
- **Dictionary reads are optional:** `dict[k]` has type `V?` in `tork check` (`E1001`). Bind and unwrap with `if let`, `guard let`, or `??`.
- **Argument labels bind by name** for functions with defaults/labels; unlabeled calls pass arguments positionally. A trailing closure binds to the final parameter.
- **`private` members** are allowed on properties, methods, `init`, and `subscript`; type members are public by default (do not write `public` on members, only on top-level module declarations).
- **Batteries require `import`:** `Math`, `Concurrency`, `Foundation`, `IO`, `System`, `Testing`, `Logging`, `Inspect` are optional batteries, not globals (`import Math`, `import Foundation.{ JSON, Path }`).

## Verified Agent Workflow

Always use Tork's built-in structured checker and build diagnostics when editing or optimizing:

```sh
# 1. Check and lint the package or files (machine-readable JSON)
tork check --json --effects=strict

# 2. Explain a diagnostic, inferred type, writes, or contract assumptions at file:line:col
tork check --explain Sources/App/main.tork:42:13 --json

# 3. Verify a candidate unified diff in memory without touching disk
tork check --verify candidate.patch --json

# 4. Retain an in-memory JSONL session for rapid edit-check-explain cycles
tork check --stdio --effects=strict

# 5. Apply safe lint fixes and verify formatting
tork lint --fix
tork fmt --check

# 6. Run tests (with optional runtime contract assertions)
tork test --check-contracts --json

# 7. Audit hot-loop heap allocations, boxed struct escapes, and large (>64 B) struct copies
tork build --aot -O 2 --report=alloc main.tork -o app

# 8. Inspect specialized TIR (unboxed locals, packed arrays, direct C externs, fast-ABI)
tork disasm --tir [--extern-header host.h] main.tork
```

Exit codes for `tork check`: `0` = clean, `1` = diagnostics/warnings found, `2` = usage or operation error.

## Minimal Idiomatic Example

```swift
struct Particle {
    var x: Double = 0.0
    var vx: Double = 1.0
}

@forbid(Alloc)
@requires(dt > 0)
func stepAll(_ ps: [Particle], _ n: Double, dt: Double) {
    for i in 1...n {
        ps[i].x += ps[i].vx * dt
    }
}

@pure
@bounded
@requires(dt > 0)
@ensures(result >= 0)
func stepCooldown(_ remaining: Double, dt: Double) -> Double {
    let next = remaining - dt
    return next > 0 ? next : 0
}

var swarm: [Particle] = []
swarm.append(Particle(x: 0.0, vx: 4.0))
stepAll(swarm, #swarm, dt: 0.5)
print(swarm[1].x, stepCooldown(2.5, dt: 0.5))
```

## Packages, Hybrid Mode & Host Headers

Configure packages in `Package.tork` (mixing `.aot` native core targets with `.hybrid` live-reloading gameplay targets inside one `tk_State`):

```swift
let package = Package(
    name: "MyGame",
    products: [
        .executable(name: "game", targets: ["App"]),
    ],
    targets: [
        .library(name: "Core", mode: .aot),
        .library(name: "Gameplay", dependencies: ["Core"], mode: .hybrid),
        .executable(name: "App", dependencies: ["Core", "Gameplay"]),
    ]
)
```

- Host C/C++ modules declare their static interface in `types.tork` (referenced via `types: [Engine: ["Engine/types.tork"]]` in `Package.tork`), including host `effect` tags and `@requires`/`@ensures` contracts.
- Pass `--extern-header host.h` to `tork build --aot` (or `tork disasm --tir`) to automatically lower matching standard C `snake_case` functions (`arena_set_wave` -> `Arena.setWave`, global `fast_noise` -> `fastNoise`, auto-detecting leading `tk_State *L`) to direct zero-marshal C99 calls. Use `TORK_HOST(Mod, member)` / `TORK_HOST_GLOBAL(member)` from `tork.h` only when a C symbol name differs.

## AOT Compilation, Allocation Visibility & Release Hardening

```sh
# Ahead-of-time C99 build with allocation/escape/large-struct-copy remarks
tork build --aot -O 2 --report=alloc main.tork -o app

# Static/shared library with C99/C11 host header (_Static_assert struct layouts + typed C entrypoints)
tork build --aot -O 2 --kind lib --extern-header host.h --emit-header sim.h sim.tork -o libsim.a

# Multi-target builds (inspect with `tork targets` / `tork doctor`, manage kits with `tork kit`)
tork build --aot --release --target ios --kind xcframework -o dist/Sim.xcframework
tork build --aot --release --target web-wasm32 --kind web -o dist/web
tork build --aot --release --target portable-c99 --kind c-project -o dist/c_project

# Locked compiler-free AOT release (zero .tkb, zero loadString; add --modding to keep sandboxed loadString)
tork build --aot --release -O 2 -o dist/

# Hardened release bytecode bundle + per-build VM profile + off-device symbol map
tork build --strip --mangle --keep-symbols keep.txt \
  --profile auto --profile-out build/game_profile.h \
  --encrypt --symbol-map build/game.map -o build/release

# Build a self-contained runtime-only amalgamation locked to that profile
python3 libtork/amalgamate.py --profile build/game_profile.h build/dist-game
cc -std=c99 -O3 -DTORK_NO_COMPILER -Ibuild/dist-game host.c build/dist-game/tork.c -lm -o game

# Decode stripped <chunk>#<bcid>+<pc> crash traces off-device
tork symbolicate build/game.map crash.log
```

Enable opt-in `AllocInLoop` (`W1032`) in `.torkrc` (`{"lint": {"AllocInLoop": "warning"}}`) to flag loop allocations during editing/linting, enforce zero-GC hot functions with `@forbid(Alloc)`, inspect surviving loop allocs/escapes/large copies with `--report=alloc`, and enforce dev-mode per-frame GC budgets in C hosts with `tkh_frame_profiler_*` (`hosts/torkhost/include/tork_host.h`).

For runtime-supplied bytecode decryption keys, pass a 32-byte key via `tk_Config.bytecode_key` to `tk_newstate`.

## Reference Files

- Read `references/stdlib-and-batteries.md` when looking up core stdlib, battery API names, coordinates, or `torkhost` C APIs.
- Read `references/contracts-and-effects.md` when writing `@pure`, `@nothrow`, `@bounded`, `@forbid(Alloc)`, host `effect`/`@effect`/`@forbid`, or `@requires`/`@ensures` contracts.
- Read `references/aot-and-performance.md` when designing `struct` / `[MyStruct]` hot paths, `--extern-header` / `--emit-header` C interop, `--report=alloc` / `AllocInLoop` / `tkh_frame_profiler` tuning, multi-target kits, or hybrid `.aot` + `.hybrid` packages.
