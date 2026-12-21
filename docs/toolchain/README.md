# The tork command

The `tork` command runs programs and is the toolchain: a REPL, packages,
bytecode builds, tests, benchmarks, a formatter, a
linter, a type checker, a language server, a documentation generator and a
debugger.

## Commands

| Command | What it does |
|---|---|
| `tork` | starts the REPL ([REPL](repl.md)) |
| `tork --help` | command index and checker discovery entry points |
| `tork repl --json` | the REPL for editors: JSON requests and answers, one per line ([For editors](repl.md#for-editors)) |
| `tork --version` | prints the version (`tork 0.2.0`) |
| `tork run [--check-contracts] file.tork [args...]` | compiles the file in memory and runs it (`--check-contracts` enables runtime `@requires`/`@ensures` checks) |
| `tork run --bytecode file.tkb [args...]` | runs a bytecode file or bundle; bytecode is trusted ([Sandbox](../embedding/sandbox.md)), so without `--bytecode` a file holding it is refused |
| `tork run [product] [args...]` | in a package, runs an executable product ([Running](packages.md#running)) |
| `tork build [--bytecode] [--c-array] [-o dir]` | in a package, writes a bundle per product to `.build/`, or to `dir` ([Bytecode](build.md)) |
| `tork build --bytecode file.tork [-O level] [-o out]` | writes one file's bytecode, `file.tkb` by default |
| `tork symbolicate <map> [trace-file]` | decodes stripped `<chunk>#<bcid>+<pc>` frames and mangled names using an off-device symbol map ([Bytecode](build.md#symbolicating-stripped-traces)) |
| `tork test [paths...] [--filter text] [--check-contracts] [--json [--list]]` | runs test files through Testing ([tork test](test.md#tork-test)) |
| `tork bench [paths...] [--filter text]` | runs benchmarks and prints the report ([tork bench](test.md#tork-bench)) |
| `tork disasm file.tork... [-O level]` | prints the bytecode of every function in the files ([tork disasm](disasm.md)) |
| `tork new name` | creates a package ([tork new name](packages.md#tork-new-name)) |
| `tork fmt [paths...] [--check]` | formats source files in place ([tork fmt](fmt.md)) |
| `tork lint [paths...] [--fix]` | runs the lint rules and optionally applies safe fixes ([tork lint](lint.md)) |
| `tork check [--json] [paths...]` | checks and lints the complete source scope ([tork check](check.md)) |
| `tork check --help [--json]` | human or structured checker help without a project |
| `tork check --schema [NAME]` | offline checker schemas |
| `tork check --explain FILE:LINE:COLUMN [--json]` | explain a location's types, evidence and dynamic boundaries |
| `tork check --verify PATCH [--json] [paths...]` | checks a unified diff in memory without changing files |
| `tork check --stdio` | retained check/explain/verify JSONL session; distinct from REPL JSON, LSP and DAP |
| `tork lsp` | the language server ([tork lsp](lsp.md)) |
| `tork doc [file.tork] [-o dir]` | writes the documentation of a package or a file ([tork doc](doc.md)) |
| `tork debug file.tork [args...]` | runs a program under the debugger ([tork debug](debug.md)) |
| `tork debug --dap` | the debugger as a Debug Adapter Protocol server ([Debug Adapter Protocol](debug.md#debug-adapter-protocol)) |

`tork build` with no flag builds bytecode.
`--c-array` writes C sources instead of `.tkb` files. Every command exits 0
on success, 1 when a program, build or test fails, and 2 on a usage error.

The [diagnostic catalog](diagnostics.md) lists the stable source-error and
lint identities used by the checker and editor tools.

## Shared front end

The compiler, type checker, formatter, linter, documentation generator and
language server all use one lexer and parser in libtork's compiler, so they
never disagree about the language. The lexer can record every token and
comment while the parser runs, and the parser can hand each type annotation
to a hook and recover after a syntax error; the tools read the tokens and the
resolved AST through `libtork/src/compiler/tools/` (`tkt_tools.h`). That
folder is built into the `tork` command only, never into libtork, and
compiling sets none of the hooks, so libtork's size and API do not change.

The official VS Code extension lives in [tork-lang/tork-vscode](https://github.com/tork-lang/tork-vscode), with no npm dependency. Every
language feature comes from the `tork` command:

- a TextMate grammar, snippets and a `.torkrc` schema;
- a small hand-written JSON-RPC client (`lsp.js`) for `tork lsp`
  ([tork lsp](lsp.md)): diagnostics with their evidence, hover, definitions,
  completion, signature help, references, highlights, symbols, folding,
  quick fixes, Fix All, rename, formatting, inlay hints, semantic tokens, and
  "Tork: Explain", which shows `tork/explain`'s answer for the cursor or a
  diagnostic (the inferred and expected types, facts, assumptions and fixes);
  `.torkrc` and `Package.tork` changes are sent as they happen;
- the debugger, `tork debug --dap` ([tork debug](debug.md)), and a Test
  Explorer on `tork test --json` ([tork test](test.md));
- inline evaluation in `tork repl --json` ([For editors](repl.md#for-editors));
- "Tork: Preview Documentation" (`tork doc file.tork` in the Markdown
  preview), "Tork: Disassemble File" (`tork disasm`) and "Tork: New
  Package..." (`tork new`);
- tasks that run `tork check`, `lint`, `lint --fix`, `fmt`, `fmt --check`,
  `test`, `build` and `bench`, and in a package `doc` and `run`, with problem
  matchers for the two-line `error[E1001]: ...` / `--> file:line:col` output.

## Outputs

| Output | Command | Consumer |
|---|---|---|
| bytecode file (`.tkb`) | `tork build --bytecode` | hosted apps load it with `tk_load` |
| embedded bytecode (C array) | `tork build --bytecode --c-array` | hosts that compile scripts into their own binary |

One compiler produces all of them.

## Standalone executables

Standalone executables (`tork build --exe`) come in a later
release; until then, standalone programs run with `tork run`.

A standalone program's entry point is the top-level code of its main file, as
in Swift's `main.swift`:

```swift
// Sources/greet/main.tork
import System.CommandLine
import System.exit

let name = CommandLine.arguments[2] ?? "world"
print("Hello, \(name)!")
exit(0)
```
