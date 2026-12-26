# tork lsp

`tork lsp` is a Language Server Protocol server on standard input and output
(Content-Length framing, capped at 64 MiB per message; UTF-16 positions as the
protocol requires). Malformed JSON messages receive a `-32700` parse error
response without terminating the server, and `file://` URIs containing encoded
NUL bytes (`%00`) are rejected. It keeps every open document in memory (full
text sync) and checks it, with the files it imports, on each change; files the
editor has not opened are read from disk under the workspace root.

| Request or notification | |
|---|---|
| `initialize` | capabilities: full text sync, hover, definition, completion (triggers `.` and `@`), signature help (triggers `(` and `,`), references, document highlight, document and workspace symbols, folding ranges, code actions (`quickfix` and `source.fixAll.tork`), rename, formatting, inlay hints, semantic tokens (full), and `experimental.torkExplain` for `tork/explain` |
| `textDocument/didOpen`, `didChange`, `didClose`, `didSave` | |
| `workspace/didChangeWatchedFiles`, `workspace/didChangeConfiguration` | read every `.torkrc` and `Package.tork` again and check the open documents again, as `didSave` does; the payload is not read |
| `textDocument/publishDiagnostics` (sent) | syntax errors, type errors and lint warnings (`.torkrc` settings), for each changed document; `UnusedLocal`, `UnusedFunction`, `UnusedImport`, `UnreachableCode` and `UnusedParameter` carry the `Unnecessary` tag |
| `textDocument/hover` | the type of the name or expression under the cursor (an enum case too: `case red`, `.red` and `Color.red`), allocation/value-layout details (`struct` byte size and `> 64 B` large-copy note, `class` heap-reference and `struct`-eligibility note, and function inferred `Alloc` / `zero-alloc`), and its `///` comment with the markup as `tork doc` writes it ([tork doc](doc.md)) |
| `textDocument/definition` | the declaration of a local, parameter, type, member, enum case or import (the imported file) |
| `textDocument/completion` | after `.`: the members of the value's type; after `@`: built-in attributes (`@pure`, `@bounded`, `@nothrow`, `@discardableResult`, `@effect`, `@forbid`, `@requires`, `@ensures`); inside `@effect(...)` / `@forbid(...)`: declared effect names in scope; elsewhere: locals in scope, module declarations, globals and keywords |
| `textDocument/signatureHelp` | inside a call's parentheses: the callee's type with each parameter, the parameter at the cursor (by the commas before it at that depth) and the callee's `///` comment; for a callee whose type is an intersection, such as a constructor with constants (`((Double, Double) -> Vector2) & { zero: Vector2 }`), its first function type |
| `textDocument/references` | every reference to the declaration under the cursor, as rename finds them, with the declaration itself when `includeDeclaration` is set |
| `textDocument/documentHighlight` | the references to the name under the cursor in the same document; the declaration is a write, the others reads |
| `textDocument/documentSymbol` | the document's declarations as a tree: imports (as modules, named by the name they bind), types (`class`, `struct`, `enum`, `protocol`, `extension`) with their members, functions, `init`, `subscript`, enum cases, top-level `let` and `var`, `typealias` and `type func`; each with its range and its name's range |
| `workspace/symbol` | the top-level declarations (not imports) and type members of every open or workspace file whose name contains the query (ignoring case) |
| `textDocument/foldingRange` | brackets (`{`, `[`, `(`) that span lines, block comments, runs of line or `///` comments, multi-line strings, and runs of `import` lines |
| `textDocument/codeAction` | with no `context.only`, or one naming `quickfix`: quick fixes for the diagnostics in the range: each lint finding's [fix](lint.md#fixes) (the same edits `tork lint --fix` applies, such as prefixing an unused local with `_` or removing an unused import), the documentation skeleton for `UndocumentedPublic`, and, for `E1001` on a `String?`, `Double?`, `Int?` or `Bool?` value, "Use `""` when `x` is nil" (or `0`, `0i`, `false`), the same fix [`explain`](check.md#explaining-a-location) returns: it changes behavior for nil, and is offered only after an in-memory check of the edited document shows the finding gone with no new error; nothing is written |
| `textDocument/codeAction` with `context.only` naming `source`, `source.fixAll` or `source.fixAll.tork` | one `source.fixAll.tork` action, Fix All: an edit of the whole document to what `tork lint --fix` would write for its text ([Fixes](lint.md#fixes)), its safe fixes that do not overlap and then `tork fmt`'s formatting with the `.torkrc` settings; none when that changes nothing or the document is a definition file |
| `textDocument/rename` | a local, parameter, module declaration, member or enum case declared in the workspace, in every open or workspace file that refers to it |
| `textDocument/formatting` | `tork fmt`'s output as one edit, with its settings: the `format` key of the nearest `.torkrc` that has one, from the document's folder up, else 4 spaces ([tork fmt](fmt.md)); the request's `tabSize` and `insertSpaces` are not used, and a malformed `format` fails the request |
| `textDocument/inlayHint` | in the range, `: Type` after the name of each binding declared without an annotation whose checked type is not `Any` or `Unknown`: a `let` (one name or several), `if let`, `guard let` and `while let`, a `for` loop's variables and a closure's named parameters (not `$0`); the type is written as hover writes it. An unannotated `var` is `Any` ([the gradual rules](check.md#the-gradual-rules)), so it has none |
| `textDocument/semanticTokens/full` | the names the check records, by their declaration. Types: `namespace` (an import's name), `type`, `class`, `enum`, `interface` (a protocol), `enumMember`, `function` (a `func`, or a function of a module or global), `method`, `property`, `parameter`, `variable`, `struct`. Modifiers: `declaration`, `readonly` (a `let`), `defaultLibrary` (declared by the standard library, a battery or a registered module's definitions). Keywords (`self` too) and type annotations have no token and keep the editor's grammar colors; a document whose check stopped answers null |
| `tork/explain` | Tork's own request: params `textDocument`, `position` and an optional diagnostic `code` (`"E1001"`); the result is the `data` of [`explain.response`](check.md#explaining-a-location) for that position of the open document, as `tork check --explain` answers it, with `snapshot` the document's version and file paths relative to the workspace root (absolute without one), or that `data`'s `error` form |
| `shutdown`, `exit` | |

A use of a selected import resolves to its import declaration for definition
and references. Completion after the selected name uses the member's type,
and the linter counts the use toward that import.

After a syntax error the parser continues at the next statement, so
the rest of the document still has hover, definitions and completion; a
name resolution error (such as a `let` assigned) stops the document's check
and is its only diagnostic. A change checks again the changed document and
the open documents that import it, including cycles, in one session that keeps
the files they import. The session starts afresh when its fully accounted
memory exceeds the cache threshold. Configuration and definition revisions
invalidate the corresponding analysis. Failed analysis keeps the last completed
diagnostics and reports an operation failure; it never publishes an empty
successful diagnostic set. A request about that document answers with the
failure (error `-32803`); requests about the other documents, and requests
that name no document, are answered as usual. A `.torkrc` that cannot be read (not JSON, an
unknown rule or value) is such a failure, reported with its own message
(`dir/.torkrc: ...`) as the requests' error and as `window/logMessage`. Requests are synchronous.
An unavailable required disk import also fails the operation: restore the
dependency or repair the import before new diagnostics can be published.

Diagnostics use the catalog's stable `Ennnn` or `Wnnnn` in `code`,
with configured effective severity and UTF-16 ranges converted from retained
byte spans. A diagnostic's related evidence is sent as `relatedInformation`,
with the evidence's [label](check.md#human-output) as its message. Quick fixes match those codes. Checking and linting an open document
share its parsed analysis. Facts and completeness follow the
[checker contract](check.md#diagnostic-and-analysis-contract).
The CLI's human, one-shot JSON and retained JSONL checks reuse these findings
and lint settings. CLI results also include unopened required source imports;
LSP publishes diagnostics for open documents and supports their unsaved buffers.
Checker JSONL uses newline records rather than LSP's Content-Length framing.
The [tork-vscode](https://github.com/tork-lang/tork-vscode) extension starts `tork lsp` from its own small language client.
Its snippets include the selective imports `import Module.Member` and
`import Module.{ a, b }`.
