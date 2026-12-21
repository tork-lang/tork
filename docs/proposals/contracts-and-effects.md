# Specification: Agent Skill, Erased Contracts, and Safety/Effect Attributes

> **Status:** Confirmed design specification & implementation plan (not yet
> implemented). Ready for M0 (updating shipped `docs/`) and implementation.

This specification covers four additions to Tork's toolchain and packaging:

1. **Official repo-bundled Agent Skill** (`skills/tork/SKILL.md`)
2. **Built-in structural safety attributes** (`@pure`, `@nothrow`, `@bounded`)
3. **Host-declared domain effect tags** (`effect Name`, `@effect(...)`, `@forbid(...)`) in `types.tork` and `.tork`
4. **Lightweight erased contracts** (`@requires(...)`, `@ensures(...)`) integrated with `tkt_check` flow narrowing, with opt-in `--check-contracts` runtime assertions for `tork test` / `tork run`

All four live in the toolchain and `ontype` parser hook (`C->ontype != NULL`),
adding **zero bytes** to `libtork`'s runtime (`size_runtime`) and **zero runtime
overhead** in default release builds (R1).

---

## Confirmed Design Decisions

1. **Contract runtime behavior (`@requires` / `@ensures`):** Erased to nothing
   in default `tork build` / `tork run` (zero runtime cost), with an opt-in
   `--check-contracts` flag for `tork test` / `tork run` (backed by
   `tkc_Options.check_contracts = 0` by default) that lowers `@requires(P)` to
   entry checks and `@ensures(Q)` to pre-return checks.
2. **Built-in structural safety attributes:** `@pure`, `@nothrow`, `@bounded`,
   `@requires(...)`, `@ensures(...)`, alongside the existing
   `@discardableResult`, plus host-declared `effect Name`, `@effect(...)`, and
   `@forbid(...)`.
3. **Attributed function types:** `@pure`, `@nothrow`, `@bounded`,
   `@effect(...)`, and `@forbid(...)` are permitted as prefixes on function type
   annotations (e.g. `@pure (Double) -> Double`,
   `@forbid(AssetLoad, WorldWrite) (Canvas, Double) -> ()`).
4. **Agent skill location:** `skills/tork/SKILL.md` (with
   `skills/tork/references/`) at the repository root, with all Tork examples
   validated by `make test`.

---

## 1. Official Agent Skill (`skills/tork/`)

A self-contained skill bundled in the repository so AI coding agents write
idiomatic Tork and use `tork check` instead of hallucinating Swift or Lua:

- `skills/tork/SKILL.md`:
  - Tork-vs-Swift/Lua trap guide (`class` only — no `struct`; `let` table
    literals are read-only; 1-based arrays; `String(x)`/`Int(x)`/`Double(x)`/`Buffer(...)`
    initializers; `for (i, x) in xs.enumerated()`; named argument label binding;
    `private` members; `Package.tork` and `types.tork`).
  - Verification workflow recipes: `tork check --stdio`,
    `tork check --verify patch.diff`, `tork check --explain file:line:col`,
    `tork lint --fix`, `tork fmt --check`, `tork test --json`.
  - Release hardening & embedding quick reference (`tork build --strip --mangle --profile auto --encrypt`,
    `tork symbolicate`, `amalgamate.py --profile`, `tk_Config.bytecode_key`).
- `skills/tork/references/`:
  - `stdlib-and-batteries.md`: compact API index aligned with `tork doc`.
  - `contracts-and-effects.md`: recipes for `@requires`, `@ensures`, `@pure`,
    `@bounded`, and host `effect` tags.
- `tests/toolchain/lint_repo.py` validates every Tork snippet inside
  `skills/tork/` during `make test`.

---

## 2. Structural Safety Attributes (`@pure`, `@nothrow`, `@bounded`)

Built-in attributes inspect AST structure and call-graph summaries in
`tkt_check` (`tkt_summary.c`) and erase to nothing at compile time:

| Attribute | Static guarantee checked by `tkt_check` | Compiles to |
|---|---|---|
| `@pure` | No writes to outer/captured variables, globals, or passed-in parameters (`ROOT_CAPTURE`, `ROOT_MODULE`, `ROOT_PARAM`, `ROOT_RECEIVER`); no `throws` (unless caught locally); no `async`/`await`; no host `@effect(...)`; only calls `@pure` functions | Nothing (zero cost) |
| `@nothrow` | Function never throws an unhandled error (same enforcement as non-throwing contract on callbacks/declarations) | Nothing (zero cost) |
| `@bounded` | No `while`/`repeat` loops, no direct or mutual recursion (SCC check on call graph), and only calls `@bounded` functions; finite `for ... in` and range loops are allowed | Nothing (zero cost) |

```swift
@pure @bounded
func computeDamage(base: Double, armor: Double, crit: Bool) -> Double {
    let reduced = base * (100.0 / (100.0 + armor))
    return crit ? reduced * 1.5 : reduced
}
```

Core stdlib and Math/Vector/String/Bit32 pure operations are annotated
`@pure @bounded` in `toolchain/check/types.tork` and battery definitions so
`@pure` user code can call them directly.

---

## 3. Host-Declared Effect Tags (`effect`, `@effect`, `@forbid`)

Engine-specific architectural policies (`AssetLoad`, `WorldWrite`, `Network`,
`RenderThread`, `ServerOnly`, `RollbackSafe`) are declared by the host in
`types.tork` (or module top-level) rather than hardcoded into Tork.

- `effect Name` is a contextual declaration (not a reserved keyword, so existing
  variables named `effect` remain valid).
- Effects are exported through module interfaces and package `types:`
  dependencies.
- `tkt_summary.c` propagates `@effect(...)` transitively across the call graph
  using the same summary solver as `throws`/`async`, recording the call chain
  for diagnostic evidence.
- In `--effects=gradual` mode, calling an `Any`/unknown callee inside `@pure`
  or `@forbid(...)` records an `unknown-effects` limitation; in
  `--effects=strict` mode, it reports `E1164`.

```swift
// Engine/types.tork
effect Network
effect WorldWrite
effect AssetLoad

@effect(AssetLoad)
let loadTexture: (_ path: String) -> Texture

@effect(WorldWrite)
let spawnEntity: (_ kind: String, at: Vector) -> Entity

@effect(Network)
let sendPacket: (_ data: Buffer) -> ()

let registerRenderHook:  (_ cb: @forbid(AssetLoad, WorldWrite, Network) (Canvas, Double) -> ()) -> ()
let registerPhysicsStep: (_ cb: @nothrow (World, Double) -> ()) -> ()
```

```swift
import Engine

func helperSpawnBoss() {
    // Inferred summary: effects = { AssetLoad, WorldWrite }
    let _ = Engine.loadTexture("boss.png")
    Engine.spawnEntity("boss", at: Vector(0, 0, 0))
}

Engine.registerRenderHook { (canvas, dt) in
    // E1179: callback forbids 'AssetLoad', 'WorldWrite' (via helperSpawnBoss)
    helperSpawnBoss()
}
```

---

## 4. Lightweight Erased Contracts (`@requires` / `@ensures`)

### Decidable contract subset (O(1) flow checking, no SMT)

Contracts are restricted to a deterministic subset verified directly against
`tkt_check`'s flow state:

- **Nullability:** `x != nil`, `x == nil`, `result != nil`
- **Type predicates:** `x is T`, `result is T`
- **Numeric comparisons & simple bounds:** `x > 0`, `x >= 0`, `x != 0`,
  `lo <= x`, `x <= hi`, `i >= 1`, `i <= xs.count()`
- **Implication (in `@ensures`):** `result == true => x != nil`,
  `result == true => x is T`, `result != nil => ...`
- **Conjunction:** `P && Q` or stacked `@requires(...)` / `@ensures(...)` lines

Expressions outside this subset report `E1175` rather than silently succeeding
or invoking unpredictable solvers.

### Examples

```swift
@requires(dt > 0)
@requires(speed >= 0)
@ensures(result >= 0)
func stepCooldown(_ remaining: Double, dt: Double, speed: Double) -> Double {
    let next = remaining - dt * speed
    return next > 0 ? next : 0
}
```

```swift
// Engine/types.tork — host C API teaches flow narrowing to tork check
@ensures(result == true => entity != nil)
let isAlive: (_ entity: Entity?) -> Bool
```

```swift
import Engine

func applyPoison(_ target: Entity?) {
    if Engine.isAlive(target) {
        // target is narrowed from Entity? to Entity via FACT_CONTRACT
        target.hp -= 5.0
    }
}
```

### Checking rules

- **Function entry:** Seed initial flow state with `@requires(...)` facts under
  `FACT_CONTRACT` provenance (`tkt_check.h`).
- **Function `return`:** Verify every `@ensures(...)` clause at every return
  site in Tork bodies (`types.tork` declarations are trusted as `FACT_CONTRACT`).
- **Call sites:** Verify `@requires(...)` against the caller's current flow
  facts; propagate `@ensures(...)` into the post-call flow state (including
  branch narrowing for `result == true => ...` predicates).
- **Overrides & protocols:** Subclass overrides and protocol conformances may
  not strengthen `@requires`, weaken `@ensures`, or add effects forbidden by
  the overridden/protocol signature (`E1182`).

---

## 5. Diagnostic Codes (`libtork/src/compiler/tools/tkt_diagnostics.def`)

| Code | Meaning |
|---|---|
| `E1175` | Unknown or malformed attribute or unsupported contract expression |
| `E1176` | Unknown `effect` name in `@effect` or `@forbid` |
| `E1177` | `@pure` violation (outer mutation, unhandled throw, async, or impure call) |
| `E1178` | `@bounded` violation (`while`/`repeat` loop, recursion, or unbounded callee) |
| `E1179` | `@forbid` violation (forbidden effect reached directly or transitively) |
| `E1180` | `@requires` precondition not proven at call site |
| `E1181` | `@ensures` postcondition not proven at `return` |
| `E1182` | Override or protocol conformance violates base contract or effect constraint |

---

## 6. Compiler, Checker & Tooling Touchpoints

- **Parser & AST (`libtork/src/compiler/`):**
  - `tkc_ast.h`: Add tooling-only `TKC_ANN_ATTR` and `TKC_ANN_EFFECT` hook
    kinds (allocated only when `C->ontype != NULL`; ordinary runtime compilation
    allocates nothing).
  - `tkc_parse.c`: Generalize `attributes(p)`, support attributed function
    types in `parsetype()`, and parse contextual `effect Name` declarations.
  - `tkc_codegen.c`: Lower `@requires(P)` (at function entry) and
    `@ensures(Q)` (before `OP_RET`) to runtime assertions when
    `tkc_Options.check_contracts = 1` (exposed via `--check-contracts` on
    `tork test` and `tork run`; defaults to `0`, emitting zero bytecode).
- **Type checker (`libtork/src/compiler/tools/`):**
  - `tkt_check.h` / `tkt_decl.c`: Store `pure`, `nothrow`, `bounded`,
    `EffectSet` (`effects`, `forbids`), `Contract` lists on `Fn`, and
    `EffectDef` table on `File`.
  - `tkt_summary.c`: Extend summaries with `writes_outer`, `has_unbounded_loop`,
    SCC recursion detection, and transitive `EffectSet` propagation with call
    evidence.
  - `tkt_check.c` / `tkt_types.c` / `tkt_typefunc.c`: Enforce attributes,
    callback subtyping, contract verification, and post-call narrowing.
  - `tkt_fmt.c` / `tkt_doc.c` / `tkt_mangle.c`: Format attributes/contracts,
    render them in `tork doc`, and keep `--mangle` compatible.
- **CLI & LSP (`toolchain/`):**
  - Surface `FACT_CONTRACT` provenance and inferred `pure`/`bounded`/`effects`
    summaries in `tork check --explain`, `--json`, `--stdio`, `--schema`, and
    LSP hover/quick-fixes (e.g., `guard ... else { return }` for `E1180`).

---

## 7. Milestones & Verification (R1, R2, R3)

1. **M0 — Docs First (R3):** Update `docs/language/functions.md`,
   `docs/language/type-annotations.md`, `docs/toolchain/packages.md`, and
   `docs/toolchain/check.md`.
2. **M1 — Agent Skill:** Add `skills/tork/SKILL.md` + `skills/tork/references/`
   and validate snippets in `tests/toolchain/lint_repo.py`.
3. **M2 — Safety Attributes & Host Effects:** Implement parser hooks,
   `@pure`/`@nothrow`/`@bounded`, `effect`/`@effect`/`@forbid`, stdlib/Math
   `@pure @bounded` defs, formatter, and doc rendering.
4. **M3 — Erased Contracts:** Implement `@requires`/`@ensures` parsing, flow
   seeding, call-site/return checking, predicate narrowing, and optional
   `--check-contracts`.
5. **M4 — Tooling & Verification:** Wire `--explain`/`--json`/`--schema`/LSP,
   and verify:
   - `make TORK_WERROR=1`, `cmake --build build/cmake -j`
   - `make -C tests/libtork test` (UBSan + C++11 headers, verifying zero extra
     allocations when `C->ontype == NULL` and identical bytecode)
   - Focused tests in `tests/toolchain/check.py` and `tests/toolchain/lint_repo.py`
   - `python3 tests/libtork/dist.py` (all 21 amalgamation configs)
   - Companion benchmark suite (`tork-lang/tork-benchmarks`: `size_runtime <= 250.8 KB`
     vs Luau `250.9 KB`, `tork check` overhead <3% on unannotated code)
