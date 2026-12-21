# Compact language reference format

This page records the content, generation and validation design for a compact
reference suited to models and quick lookup. There is **no `tork reference`
command or assembled compact reference**. The command, generator, test harness,
size budgets and distribution interfaces below are illustrative and remain
unimplemented. The [language](../language/README.md),
[library](../library/README.md), [battery](../batteries/README.md) and
[toolchain](README.md) references describe available behavior.

A compact reference should explain Tork on its own terms. Familiar syntax from
other languages helps readers map habits; it does not define Tork semantics.
Common model mistakes call for clearer documentation and diagnostics, rather
than language changes made solely to match a model's expectations.

## 1. Principles

1. **Complete for writing code, not for understanding the implementation.**
   It covers everything needed to write correct programs: syntax, semantics
   that surprise, idioms, every standard library and battery signature, and
   the toolchain commands an agent uses. Internals, costs and design history
   stay in `docs/`.
2. **Compact.** A model reads it inside its context window. The full reference
   has a size budget, and a **core** section answers most tasks alone
   ([2.2](#22-size-budgets)).
3. **Tested.** Every example is a program that runs in `make test` with its
   exact output, or a check that produces its exact diagnostic code. Every
   library signature is generated from the definitions the type checker uses,
   and a drift test fails when the runtime and the reference disagree.
4. **Tork on its own terms.** Rules are stated as Tork's rules. A short
   "if you know Swift" and "if you know Lua" section helps readers map habits,
   without claiming Tork follows either language.
5. **Never drives the language.** If models keep writing a construct Tork
   does not have, the reference or a diagnostic gets clearer. Whether Tork
   gains a feature is decided on Tork's own merits, under the language design rules (R3).
6. **Derived from `docs/`.** `docs/` stays normative. The reference is a
   compact view of it. When they disagree, `docs/` wins and the reference is
   fixed; its tests catch behavior drift, review catches prose drift.

---

## 2. What the reference contains

### 2.1 Sections

| # | Section | Content | Source |
|---|---|---|---|
| 1 | **Tork in one page** (core) | what Tork is; files, modules, values, tables, functions, classes, enums, errors, async, in a few lines each | hand-written |
| 2 | **Rules that surprise** (core) | the facts most often guessed wrong ([2.3](#23-core-rules-and-idioms)) | hand-written, every rule with a runnable example |
| 3 | **Syntax by construct** | every construct with one minimal example and its output: declarations, control flow, `switch` and patterns, optionals, closures, classes, enums, extensions, protocols, operators, errors, `async`/`await`, modules, type annotations | hand-written |
| 4 | **Idioms** | the Tork way to do common tasks ([2.4](#23-core-rules-and-idioms)) | hand-written |
| 5 | **Common mistakes** | wrong → right, with the diagnostic that catches it ([5](#5-common-mistakes-and-diagnostics)) | hand-written, tested against `tork check`/`tork lint` |
| 6 | **If you know Swift / if you know Lua** | short tables mapping habits to Tork | hand-written |
| 7 | **Standard library** | every global and library member: signature and one line | **generated** ([3.2](#32-generated-signatures)) |
| 8 | **Batteries** | Foundation, Math, Concurrency, Logging, System, Testing, Inspect (Networking is not implemented) | **generated** |
| 9 | **Toolchain for agents** | `tork run/check/lint/test/fmt/doc`, diagnostic format, exit codes, structured output when installed | hand-written, commands tested |
| 10 | **Not in Tork** | features Tork does not have, one line each | from `docs/language/README.md` "Not in Tork" |

Sections 1 and 2 form the **core**. Each section has a stable anchor
(`#rules`, `#stdlib-string`, …) so a tool can request it alone
([6.1](#61-command-interface-sketch)).

### 2.2 Size budgets

Sizes are measured in bytes (about 4 bytes per token, an estimate that needs
no tokenizer dependency):

| Part | Budget (**Illustrative**) |
|---|---|
| core (sections 1–2) | ≤ 16 KB (≈ 4,000 tokens) |
| full reference | ≤ 80 KB (≈ 20,000 tokens) |

A test fails when a budget is exceeded, so growth is a deliberate decision.

### 2.3 Core rules and idioms

The compact view must cover 1-based indexing and length, `Double` and `Int`
literals and operators, truthiness, table identity and nil deletion, holes,
multiple returns without tuple values, errors and effects, host-driven tasks,
erased annotations, module visibility, imports and string interpolation.
Use the current [language reference](../language/README.md) as the source.

Idioms include append, indexed and map iteration, table counts, nil defaults,
guard unwrapping, string splitting and formatting, optional chaining, throwing
values and awaiting multiple tasks. Their current APIs are documented under
[tables](../library/collections.md), [strings](../library/README.md#string-methods) and
[Task](../library/task.md). Library ownership must match
[stdlib](../library/README.md) and [batteries](../batteries/README.md): Math and
Concurrency require imports; primitive APIs stay in stdlib.

---

## 3. Sources and generation

### 3.1 Files

| Path | What | Tracked |
|---|---|---|
| `docs/reference/*.md` | hand-written sections, one file per section, in the order of [2.1](#21-sections) | yes (source documentation) |
| `toolchain/check/types.tork`, `batteries/*/types.tork`, battery sources | the definitions the type checker already uses; source of every signature | yes (existing) |
| `toolchain/reference/gen.c` (**Illustrative**: part of the `tork` command) | assembles the reference: sections + generated signatures | yes |
| `build/reference/tork-reference.md` | the assembled reference | no (generated, R5) |
| `build/reference/tork-reference.json` | the same, split by section, for tools | no (generated) |

### 3.2 Generated signatures

Signatures come from the definition files the checker reads
([check.md](../toolchain/check.md#definition-files)), so the reference and the
checker can never disagree about a signature:

```text
## String methods
s.split(sep: String) -> [String]            splits s at each sep
s.uppercased() -> String                          uppercase copy
…
```

Each entry needs a one-line description. **Illustrative:** descriptions are `///`
documentation comments on the definitions, the convention `tork doc` already
reads ([doc.md](../toolchain/doc.md)):

```swift
/// Splits the string at each occurrence of `sep`.
func split(_ sep: String) -> [String] {}
```

The definitions already carry `///` comments and are checked against
[generated documentation](doc.md). A compact-reference generator would also
require a description for every public member. Alternative: extract descriptions from
the tables in `docs/library/` and `docs/batteries/` ([Design alternatives](#design-alternatives)).

### 3.3 Version

The reference starts with the Tork version (`TORK_VERSION`) and the date of
the build. `tork reference` always prints the reference of the installed
`tork`, so a model never reads documentation for another release.

---

## 4. Testing: every example runs

A test script, `tests/reference/reference.py` (**Illustrative**), runs in
`make test` with the toolchain tests.

### 4.1 Example blocks

Each code block in `docs/reference/*.md` declares what it is in its fence
info:

| Fence | Meaning | Test |
|---|---|---|
| ` ```swift ` followed by ` ```text ` | a complete program and its exact output | `tork run` prints exactly the text block (tabs included) |
| ` ```swift check E1014 ` | a program the checker must reject with that code | `tork check` reports `E1014` (and only expected codes) |
| ` ```swift lint W1013 ` | a program the linter must flag with that code | `tork lint` reports `W1013` |
| ` ```swift error ` followed by ` ```text ` | a program that must fail at run time with that message | `tork run` exits 1 and stderr matches |
| ` ```swift fragment ` | a piece that is not a whole program | parsed and `tork fmt --check` only; at most 10% of all blocks (a test enforces it) |

(The fences use `swift` for highlighting in editors and on GitHub, as the
rest of `docs/` does; a dedicated `tork` tag is an option.)

Every block must also pass `tork fmt --check`, so examples show the canonical
format.

### 4.2 Drift tests

| Test | Fails when |
|---|---|
| **runtime → reference** | a global or library member exists at run time but not in the reference. A small C test opens a fresh state with `tk_openlibs` and every battery, walks the globals and library tables with `tk_next`, and compares names |
| **reference → runtime** | the reference lists a member that does not exist at run time |
| **descriptions** | a generated entry has no description |
| **diagnostic codes** | a code in the mistakes section is not active in the catalog |
| **budgets** | the core or the full reference exceeds its size budget |
| **version** | the reference's version is not `TORK_VERSION` |
| **links** | an anchor or a link to `docs/` does not resolve |

### 4.3 What the tests guarantee

- Every example in the reference behaves as shown, in this build.
- Every library signature matches the checker's definitions, and every
  member that exists at run time is documented.
- A change to the language or library that the reference does not reflect
  fails `make test`, so the reference stays current with the code.

---

## 5. Common mistakes and diagnostics

The mistakes section lists what models (and people coming from other
languages) most often write, with Tork's version and the diagnostic that
catches it. The examples distinguish precise diagnostics, generic syntax findings and
dynamic cases that may produce no diagnostic. Exact messages must be checked
against the installed compiler:

| Wrong | Right | Diagnostic behavior |
|---|---|---|
| `"a" + "b"` | `"a" .. "b"` | `tork check`: `E1014` `'+' cannot be applied to '"a"' and '"b"'`; at run time: "attempt to perform arithmetic (add) on string" |
| `for i in 0..<#a { a[i] }` | `for i in 1...#a { a[i] }` or `for v in a { }` | `tork lint`: `W1013` "the loop starts at 0, but arrays start at 1" |
| `let t = (1, 2)` | `return 1, 2` / `let (x, y) = f()` | compile error `E1120` |
| `func f() -> Int { return 1 }` | `return 1i` | `tork check`: `E1002` `'Double' is not 'Int'` |
| `items[0]` | `items[1]` | **nothing**: runs and gives `nil` |
| `a.count` | `#a` or `a.count()` | **nothing** on an untyped value (gives `nil`); `E1002` on a typed one, with a message about types, not about `count` |
| `struct Point { … }` | `class Point { … }` (a reference) | compile error `E1067` "expected a newline or ';' after the statement, found 'Point'": correct but not explanatory |
| `x++` | `x += 1` | compile error `E1067` "expected an expression, found '+'" |
| `5 & 3` | `Bit32.bitAnd(5, 3)` | compile error `E1067`; bit operations use named functions |

Three kinds of rows:

- **Precise diagnostics** (`E1014`, `W1013`, `E1120`): the reference cites
  the code.
- **Generic diagnostics** (`E1067` for `struct`, `x++`, `&`): the reference
  shows the error and the fix. A targeted message would help agents
  self-correct ("Tork has no `struct`: use `class`; instances are
  references"). Each would be a new catalog allocation with its own wording,
  an unresolved design choice ([Design alternatives](#design-alternatives)).
- **No diagnostic** (`items[0]`, `.count` on untyped values): the reference
  shows the behavior (the program runs and prints `nil`). A lint rule could
  catch the literal cases (`x[0]` where `x` is known to be an array; `.count`
  read as a field on an array). Each is a catalog allocation, an unresolved design choice.

The reference never claims a diagnostic that does not exist. The test in
[4.1](#41-example-blocks) checks every claimed code, so when a diagnostic changes, its row changes from "nothing" to its code in the same change.

---

## 6. Access interfaces

### 6.1 Command interface sketch

```
tork reference                      the full reference (Markdown) on stdout
tork reference core                 sections 1–2 only
tork reference stdlib-string        one section by its anchor
tork reference --list               the section anchors, one per line, with sizes
tork reference --json               {"type": "reference.response", "data": {"version", "sections": [{"id", "title", "text"}]}}
```

- The assembled reference is compiled into the `tork` command at build time
  (generated C under `build/`, as the checker's embedded definitions are), so it
  needs no files and works offline.
- Exit codes: 0, or 2 for an unknown section (the error lists valid anchors).
- The command appears in `tork --help` only when implemented.

### 6.2 Alternative access channels

| Channel | What |
|---|---|
| `tork new` | the new package's `AGENTS.md` says: "Before writing Tork, run `tork reference core`; check with `tork check` and `tork lint`." |
| Website | a plain-text copy of the reference at a stable URL (for example `/reference.md`, and an `llms.txt` pointing to it). The website has no build step, so publishing is a manual copy per release unless a generation step is added |
| VS Code | a command "Tork: Copy reference for AI" that copies `tork reference core` |
| Language server | none: the LSP already gives completions and hovers from the same definitions |

---

## 7. Measuring usefulness

A small benchmark measures whether the reference works, without involving
any model service in `make test`:

- **Tasks:** 30–50 small programming tasks (write, fix, refactor) with
  hidden tests run by `tork test`, plus tasks seeded with typical mistakes
  from [5](#5-common-mistakes-and-diagnostics).
- **Runs:** each task with no reference, with the core, and with the full
  reference, using any current model, in an **external harness** (an independent evaluation process).
- **Metrics:** tests passed on the first try; check/lint diagnostics per task;
  iterations until passing with `tork check` feedback.
- **Use of the results:** to improve the reference's wording, ordering and
  examples, and to suggest diagnostics. **Never** as a reason to change the
  language ([Principles](#1-principles)).

---

## 8. Tooling integration

The reference can cite the current [diagnostic catalog](diagnostics.md), use
the checker's `type` + `data` envelope for structured output, and derive
signatures from the definitions used by the checker. Installed help must
advertise only implemented commands. New diagnostic ideas require explicit
catalog allocations and tests; examples must never claim a finding that is
not emitted by the installed checker.

## Design alternatives

1. **Name and command:** `tork reference` (illustrative), and whether the core is
   a section (`tork reference core`) or a flag.
2. **Size budgets:** 16 KB core and 80 KB full (illustrative), or different.
3. **Descriptions:** `///` comments on the definition files (illustrative) or
   extracted from the `docs/` tables.
4. **Fence tag:** keep `swift` for highlighting (illustrative) or introduce `tork`.
5. **New diagnostics for common mistakes:** targeted messages for `struct`,
   `++`, `&`, and lint rules for `x[0]` and `.count` on arrays: which, if any.
6. **Access channels:** `AGENTS.md` from `tork new`, a website copy and
   `llms.txt`, a VS Code command.
7. **Usefulness benchmark:** whether to build it, and where it lives (outside
   the repository, as an external harness, illustrative).
8. **"If you know Swift / Lua" section:** keep it (illustrative, as a reader aid)
   or leave it out.
