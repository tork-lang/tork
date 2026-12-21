# REPL

`tork` with no arguments starts the REPL. It opens the standard library
and binds Foundation, System and Testing as globals.

- Each entry is compiled and run as its own chunk. An entry that would also
  compile as `return entry` is an expression list, and each of its values is
  printed; otherwise it runs as statements.
- Declarations stay for later entries: the compiler's REPL mode makes
  a top-level `var` a global, and stores each top-level `let`, `func`,
  `class`, `enum` and import in the global of its name after its
  declaration (within the entry it stays a local, so a `let` still cannot be
  reassigned there). A later entry may declare the same name again. Calls
  through a type or import of an earlier entry, and through Foundation,
  System and Testing, are plain calls as in a file (`Point.origin()`,
  `Foundation.Path(p)`, [Method calls and plain calls](../language/types.md#method-calls-and-plain-calls)). Relative imports resolve against the
  current directory.
- Selective imports (`import Foundation.JSON`) retain their compile-time shorthand
  across entries. The member is read only when used; a later declaration of
  the selected name replaces that shorthand.
- Input that ends inside an unfinished declaration, block, string or
  parenthesis continues on the next line with the `...` prompt. An empty line
  in a continuation compiles what was typed.
- Values print using [Inspect](../batteries/inspect.md): strings quoted with
  escapes, tables such as `[1, 2]` or `[a: 1, "b c": 2]`, cycles as
  `<cycle>`, `42i`, `Vector(1, 2, 3)`, `Buffer(4) [41 00 00 00]`, and
  `func add (main.tork:3)`. Some forms are display-only summaries; the
  current table formatter can omit keys from sparse or mixed tables.
- An error prints its message, and the REPL continues.
- Foundation, System and Testing are bound as globals before the first
  entry. Basic string methods are standard and need no Foundation import.
- On a terminal: left and right arrows, Home, End, Backspace, Delete, Ctrl-A,
  Ctrl-E, Ctrl-K, Ctrl-U and Ctrl-W edit the line; up and down walk the
  history; Tab completes keywords, selected imports and global names, and after `a.b.` the
  string keys of the table that path names (read with `rawGet`, so no code
  runs), with the names a module lists in its metatable's `__members` for
  members it loads on first use, such as Foundation's parts. Ctrl-C clears the line, and Ctrl-D on an empty line quits. History
  is read from and appended to `~/.tork_history` (created with mode `0600`),
  which keeps the last 1000 entries.
- When standard input is not a terminal, the REPL prints no prompts and reads
  lines as typed input, so a session can be scripted.

| Command | What it does |
|---|---|
| `:help` | lists the commands |
| `:type expr` | the type of `expr` from the type checker ([tork check](check.md)): the entries that compiled are checked in order, in the compiler's REPL mode, so their declarations are in scope; errors in `expr` print with their column |
| `:disasm expr` | the bytecode of the function `expr` evaluates to |
| `:load file.tork` | runs a file in the session |
| `:time expr` | evaluates `expr` and prints its values and the time it took |
| `:mem` | the memory in use (`tk_totalbytes`) |
| `:quit` | leaves the REPL |

## For editors

`tork repl --json` is the same session for an editor ([tork-vscode](https://github.com/tork-lang/tork-vscode)
evaluates code from the editor in it). It reads one JSON object per line on
standard input (capped at 16 MiB per line), `{"id": 1, "code": "..."}`, and
answers each with one JSON object per line on standard output, in order:

- `code` is one entry, compiled whole (an unfinished one is an error), or a
  command (`:type expr`, `:load file.tork`, ...). Statements whose last one
  is an expression list run as one entry that ends by returning it, so a
  selection such as `let a = 2` and `a * 3` on two lines answers `6`.
- The answer has the request's `id`; `output`, what `print` and the command
  wrote meanwhile; `seconds`, the time the entry ran; and `value`, the
  entry's values printed as above when it is an expression list, or
  `error`, the message of an error.
- Tasks the entry made ready run before the answer; their output is in it.
- `:quit` and the end of input end the session. `tork repl` without
  `--json` is `tork`.

```
{"id":1,"code":"let p = [x: 1, y: 2]"}
{"id":1,"output":"","seconds":0.000002}
{"id":2,"code":"print(\"hi\")\np"}
{"id":2,"value":"[x: 1, y: 2]","output":"hi\n","seconds":0.000004}
```
