---
name: tork
description: Write, type-check, test, format, embed, and release-harden Tork programs accurately. Use when editing `.tork`, `Package.tork`, `types.tork`, or `.torkrc` files, running `tork` CLI tools (`check`, `lint`, `fmt`, `test`, `build`, `symbolicate`), or embedding `libtork` in C/C++.
---

# Tork Development Skill

Tork is a small, fast, embeddable, dynamically typed language with Swift-inspired syntax and a pure-C99 core (`libtork`). Type annotations, attributes, and contracts are checked statically by `tork check` and erased in release bytecode.

## Critical Differences from Swift & Lua (Avoid Common Mistakes)

- **No `struct`:** Use `class`. Classes without an explicit `init` automatically receive a memberwise initializer (`Point(x: 1, y: 2)`).
- **`let` table literals are read-only:** `let xs = [1, 2]` cannot be mutated (`append`, index assignment, field store -> `E1168`). Declare mutable arrays/dictionaries with `var`.
- **1-based indexing for arrays and strings; 0-based for buffers/bits:**
  - Arrays & strings start at `1`; `#xs` is length (`#s` is UTF-8 byte length; `s.count()` is character count).
  - Buffers (`b.readUInt32(at: 0)`), `Bit32`/`Int` bit offsets, and file offsets start at `0`.
- **No `string`, `table`, `buffer`, `ipairs`, `tostring`, `tonumber`, `typeof` globals:**
  - Conversions are type initializers: `String(x)`, `Double(s)`, `Int(x)`, `Int(exactly: x)`, `Int(s, radix: 16)`, `Buffer(count: n)`, `Buffer(s)`.
  - String, table, and buffer operations are methods: `s.uppercased()`, `s.substring(from: 1, to: 4)`, `xs.append(v)`, `b.writeUInt32(v, at: 0)`.
  - Iterate indexed arrays with `for (i, x) in xs.enumerated()` (never `ipairs`).
  - Reflection: `type(of: x)` (primitive tag) and `typeName(of: x)` (class/host type name).
- **`Int` vs `Double` do not mix:** `Int` literals end with `i` (`42i`). `2i + 1` is an error; keep arithmetic within one numeric type.
- **Dictionary reads are optional:** `dict[k]` has type `V?` in `tork check` (`E1001`). Bind and unwrap with `if let`, `guard let`, or `??`.
- **Argument labels bind by name** for functions with defaults/labels; unlabeled calls pass arguments positionally. A trailing closure binds to the final parameter.
- **`private` members** are allowed on properties, methods, `init`, and `subscript`; class members are public by default (do not write `public` on class members, only on top-level module declarations).
- **Batteries require `import`:** `Math`, `Concurrency`, `Foundation`, `IO`, `System`, `Testing`, `Logging`, `Inspect` are optional batteries, not globals (`import Math`, `import Foundation.{ JSON, Path }`).

## Verified Agent Workflow

Always use Tork's built-in structured checker before editing or committing:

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
```

Exit codes for `tork check`: `0` = clean, `1` = diagnostics/warnings found, `2` = usage or operation error.

## Minimal Idiomatic Example

```swift
@pure
@bounded
@requires(dt > 0)
@ensures(result >= 0)
func stepCooldown(_ remaining: Double, dt: Double) -> Double {
    let next = remaining - dt
    return next > 0 ? next : 0
}

class Counter {
    var total: Double

    init(total: Double) {
        self.total = total
    }

    func add(_ delta: Double) -> Double {
        self.total += delta
        return self.total
    }
}

let c = Counter(total: 10)
print(c.add(5))
print(stepCooldown(2.5, dt: 0.5))
```

## Packages & Host Definition Files

A package is configured by `Package.tork`:

```swift
Package(
    name: "MyGame",
    products: [
        .executable(name: "game", targets: ["App"]),
    ],
    targets: [
        .library(name: "Core"),
        .executable(name: "App", dependencies: ["Core"]),
    ],
)
```

Host-registered C/C++ modules declare their static interface in `types.tork` (referenced via `types: [Engine: ["Engine/types.tork"]]` in `Package.tork`), including host `effect` tags and `@requires`/`@ensures` contracts.

## Release Hardening & Embedding

```sh
# Hardened release bundle + per-build VM profile + off-device symbol map
tork build --strip --mangle --keep-symbols keep.txt \
  --profile auto --profile-out build/game_profile.h \
  --encrypt --symbol-map build/game.map -o build/release

# Build a self-contained runtime-only amalgamation locked to that profile
python3 libtork/amalgamate.py --profile build/game_profile.h build/dist-game
cc -std=c99 -O3 -DTORK_NO_COMPILER -Ibuild/dist-game host.c build/dist-game/tork.c -lm -o game

# Decode stripped <chunk>#<bcid>+<pc> crash traces off-device
tork symbolicate build/game.map crash.log
```

For runtime-supplied decryption keys, pass a 32-byte key via `tk_Config.bytecode_key` to `tk_newstate`.

## Reference Files

- Read `references/stdlib-and-batteries.md` when looking up core stdlib or battery API names and coordinates.
- Read `references/contracts-and-effects.md` when writing `@pure`, `@nothrow`, `@bounded`, host `effect`/`@effect`/`@forbid`, or `@requires`/`@ensures` contracts.
