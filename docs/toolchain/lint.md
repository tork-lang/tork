# tork lint

- Paths are chosen as for `tork fmt`. Each file is parsed and resolved; a
  syntax error is reported as an error. Each warning prints as
  `warn[Wnnnn]: message`, followed by `  --> file:line:col` (one-based, the
  column in UTF-16 code units, as in `tork check`) and an underlined source
  span, in the [human layout](check.md#human-output) of `tork check`,
  colored on a terminal in the same way. A promoted warning prints `error[Wnnnn]` and keeps
  its code. The command exits 1 when a rule set to
  `"error"` reports anything.
- The `lint` key of `.torkrc` sets rules, merged from the root down so the
  nearest file wins: `{"lint": {"*": "warning", "UnusedLocal": "off"}}`. A
  rule is `"off"`, `"warning"` or `"error"`; an unknown rule name or value
  is an error naming the `.torkrc`. Every rule is a warning by default,
  except `UndocumentedPublic` and `UnusedParameter`, which are off until a
  `.torkrc` turns them on; `"*"` sets every rule.
  Stable `Wnnnn` codes are aliases for the existing rule names; conflicting
  name/code settings in one configuration are rejected. Promotion to error
  preserves the warning's identity. Rule names are configuration aliases only;
  diagnostics never repeat them beside the code or prefix the message with them. Reserved rules cannot be enabled.
- The `globals` key of every `.torkrc` from the file's folder up adds names
  to the known globals. The known globals are the standard library's,
  `require` and `loadString` (which the `tork` command gives programs),
  Testing's environment in a file with a `Tests`, `tests`, `Benchmarks` or
  `benchmarks` folder in its path, and `Package` in `Package.tork`.
- A name that starts with `_` is never reported as unused or shadowing, nor
  is `package` in `Package.tork`.

Lint uses the shared parsed file analysis when one is available in an editor
session. Standalone lint does not run the type checker. Diagnostic byte ranges,
evidence and operation failures follow the [checker contract](check.md#diagnostic-and-analysis-contract).

| Rule | Reports |
|---|---|
| `UnknownGlobal` | a read of a global that is not known and not written anywhere in the file |
| `GlobalUsedAsLocal` | a global that only one function uses, and that it writes before reading |
| `ShadowedLocal` | a local that is read and hides a local, parameter or declaration of the same function; not `if let x = x` and `guard let x = x` |
| `MultilineStatement` | a statement that continues on a line indented no deeper than its first line |
| `UnusedLocal` | a `let` or `var` never read (writes do not count); parameters, loop variables and other bindings are not reported |
| `UnusedFunction` | a function declared as a local and never used |
| `UnusedImport` | an import never used |
| `BuiltinGlobalWrite` | an assignment to a standard library global |
| `PlaceholderRead` | a read of `_` |
| `UnreachableCode` | the first statement after `return`, `throw`, `error(...)`, `break` or `continue`, or after an `if`, `switch` or `do` whose branches all end that way; not a `return` that ends a block after `error(...)` |
| `UnknownType` | `type(x)` compared with a string that no value's type has (`typeName(of:)` may return a host's names) |
| `ForRange` | a constant range or `stride` that never runs, a range from `#xs` down to a constant (it never runs; count down with `stride`), and a range from 0 to `#xs` (arrays start at 1) |
| `UnbalancedAssignment` | more names than values, when the last value is not a call or `...`, or more values than names |
| `ImplicitReturn` | a function that returns values somewhere and can also reach its end (a `while true` with no `break` does not reach it) |
| `FormatString` | a malformed literal format of `String(format:)`, `Buffer(packing:)`, `Buffer.packedSize`, `b.unpacked(format:)`, `OS.date`, or pattern of `rangeOfFirstMatch`, `firstMatch`, `matches` and `replacingMatches` |
| `TableLiteral` | a key given twice in one table literal |
| `UninitializedLocal` | a `var` declared without a value, read, and never assigned; through `tork check` also an unannotated `var` without a value read on a path where it was not assigned (see below) |
| `DuplicateFunction` | `func t.f` declared twice in one block |
| `TableOperations` | position 0 in the `insert` and `remove` methods; `t.insert(v, at: #t)` (before the last item) and `t.insert(v, at: #t + 1)` (use `append`); `t.remove(at: #t)` (use `removeLast`); `t.remove(at: #t - 1)`; `Array(repeating: [...], count: n)`, which puts one table in every item |
| `DuplicateCondition` | an `if`/`else if` chain testing the same expression twice, and `a && a`, `a \|\| a` |
| `MisleadingAndOr` | `a && b \|\| c` where `b` is `false` or `nil` (use `a ? b : c`) |
| `IntegerParsing` | a hexadecimal or binary literal beyond 64 bits, which is clamped to 2^64 (an overflowing `42i` is a compile error) |
| `ComparisonPrecedence` | `!a == b` and `!a != b` (`!` applies to `a` only); chained comparisons are a syntax error in Tork |
| `UndocumentedPublic` | off by default. A public declaration, as `tork doc` lists it (see below), with no `///` summary; a parameter its comment does not describe; a described parameter it does not have; a result it does not describe (`- Returns:`); a `throws` it does not describe (`- Throws:`) |
| `NamingConvention` | a declared name that breaks Tork's naming (see below); never a use, so names from dynamic modules are not reported |
| `EmptyCatch` | a `catch` whose body is empty and holds no comment saying why (`try?` is the way to ignore an error on purpose) |
| `UnusedParameter` | off by default. A parameter never read, unless its name starts with `_`, it is `self`, the function is an operator or an `override`, a method of a type that conforms to a protocol declaring a method of that name, or a closure written as a call argument |
| `PreferForIn` | `for i in 1...#xs` (or `1..<#xs + 1`) whose body only reads `xs[i]` (a write to `xs[i].x` or a `mutating` call changes it), with `xs` a name the body does not assign and no `break` or `return` in the body: write `for x in xs` |
| `AllocInLoop` | off by default. A heap allocation directly inside a `for`, `while` or `repeat` loop: table or array literal, string concatenation (`..`, `..=`) or interpolation, closure or nested `func`, or `class` (not `struct`) constructor (adding a `consider 'struct'` hint when all fields are scalar/struct) |

`UnusedResult` (`W1001`) is a checker-backed rule available through
`tork check` and the language server. It reports a call statement that
discards every result of a function with a known, non-empty result type,
unless the function is declared `@discardableResult`
([Functions](../language/functions.md#results-that-may-be-ignored)).

`DuplicateSwitchCase` (`W1025`) is a checker-backed rule available through
`tork check` and the language server. It reports a whole finite-domain case
already covered by an earlier unguarded case, with the earlier location.
`UnreachableCode` (`W1011`) also covers a default after exhaustive cases and
restricted or guarded patterns excluded by an earlier whole-variant case.
The standalone syntax-only `lint` pass does not infer finite types.

`RedundantConversion` (`W1028`) is a checker-backed rule available through
`tork check` and the language server. It reports `String(x)`, `Double(x)` or
`Int(x)` (the standard library's, with one unlabeled argument) when `x`
already has that type; never when the type is `Any`, unknown or generic.

The checker extends `UninitializedLocal` (`W1018`): through `tork check` and
the language server, an unannotated `var` declared without a value and read on
a path where no assignment reached it is reported at the read, with "'label'
may be read before it is assigned (it is nil on this path)". It uses the walk
of [definite initialization](check.md#definite-initialization) and is never
reported for a `var x: T?` or together with `E1004`; each local gets one
`W1018` at most.

## Public declarations

`UndocumentedPublic` checks the declarations [`tork doc`](doc.md) lists: the
`public` declarations of a file and the members of a public type (not its
`private` members); the declarations a module exports by assignment
(`M.Logger = Logger`, `M.exit = { ... }`, and `func T.name` statics of an
exported `T`); and every entry of a definition file. A member of a type that
is not public is not checked.

- The comment is the `///` run before the declaration, in the
  [markup](doc.md#markup) of `tork doc`. It needs a summary line.
- Parameters are read from the signature: `label name: T` documents `name`,
  `_ name: T` and a bare `name` document `name`, and `self` needs no entry.
  A function type in a definition file names no parameters, so there only a
  described parameter beyond the type's count is reported.
- A variadic `...` may be described under any name, so a variadic
  signature's described parameters are never reported as missing ones.
- A result needs `- Returns:` when the signature declares one that is not
  `()`, `Void` or `Never`, or, without a declared result, when the body
  returns a value (an expression body that is not a call, or a `return` with
  a value). Initializers, properties and constants need none.
- A `throws` signature needs `- Throws:`.
- An operator or a subscript needs only its summary: its operands are the
  type's own values.
- Messages: "'area' has no documentation comment", "the documentation of
  'area' does not describe parameter 'h'", "the documentation of 'area'
  describes parameter 'q', which it does not have", "... does not describe
  its result", "... does not describe what it throws".

## Names

`NamingConvention` reports declarations whose names break these rules, with
the corrected name when there is one (`read_file` → `readFile`):

- functions, methods, parameters and enum cases are lowerCamelCase: they
  start with a lowercase letter and have no `_` after the first character;
- classes, structs, enums, protocols and type aliases are UpperCamelCase: they
  start with an uppercase letter and have no `_` after the first character
  (acronyms such as `JSON` are allowed);
- a `let` or `var` is lowerCamelCase or UpperCamelCase (a value standing for
  a module or a type, `let Logger = ...`); an all-caps name of two or more
  letters (`MAX_SIZE`, `PI`) is reported, unless its value is a module or type
  reference: `require(...)`, or a name or field that itself starts with an
  uppercase letter (`let JSON = Foundation.JSON`);
- a declaration a module exports under its own name (`M.StreamLogHandler =
  StreamLogHandler`, or through one call, `M.JSON = freeze(JSON)`) may be
  UpperCamelCase, a function too: the export's name is the module's API. An
  exported all-caps name is still reported unless its value is a module or
  type reference or a keyed table literal, a namespace (`let JSON = [null:
  ...]`); `M.DAYS = DAYS` with an array value is reported;
- a name that starts with `_` is never reported, and neither are operators,
  imports, `func a.b` declarations into tables, loop variables and other
  bindings;
- in a definition file, entries may be lowerCamelCase or UpperCamelCase,
  methods start lowercase, types uppercase, and only a `_` after the first
  character is reported.

## Definition files

`tork lint` reads a file named `types.tork` as a
[definition file](check.md#definition-files): it reports only its syntax
errors, `UndocumentedPublic` and `NamingConvention`.

## Fixes

A finding may carry a fix. A safe fix changes nothing but what the finding
names, and `tork lint --fix` applies it; the language server offers every fix
as a quick fix.

| Rule | Fix | Safe |
|---|---|---|
| `UnusedLocal` | prefix the name with `_` | yes |
| `UnusedImport` | remove the import's line; in `import M.{ a, b }`, remove the name and a comma, or the statement when none of its names is used | yes |
| `NamingConvention` | rename a non-public local, `let`/`var` or function of the file at its declaration and every use, when the new name is not already used in the file | yes |
| `RedundantConversion` | replace the call with its argument, in parentheses unless the argument is a name, call, field, index, literal or parenthesized expression | yes |
| `PreferForIn` | rewrite the loop as `for x in xs` and each `xs[i]` as `x`, with `x` the singular of `xs` (`items` → `item`, otherwise `xsElement`) when that name is not already used in the file | yes |
| `E1168` (a write to a `let` table, from `tork check`) | declare the table `var` | yes |
| `UndocumentedPublic` | insert a skeleton comment (`/// <#summary#>`, a `- Parameter` line per parameter, `- Returns:`, `- Throws:`) above the declaration | no: editor only |

`tork lint --fix [paths...]` checks each file as `tork check` does (so the
checker-backed fixes and those of checker errors apply), applies its safe fixes that do not overlap,
formats the file with `tork fmt`'s rules, writes it atomically only when it
changed, and prints `file:line:col: Wnnnn fixed: title` for each fix. It then prints the
findings that remain, as `tork lint` does, and exits as `tork lint` would.
The language server's Fix All (a `source.fixAll.tork` code action,
[tork lsp](lsp.md)) is the same choice of fixes and the same formatting,
applied to the editor's text as one edit; nothing is written.
