# tork debug

`tork debug [--check-contracts] file.tork [args...]` runs the program as `tork run` does, with
the debugger's hooks set. Files are compiled at level 0 with debug level 2,
so every line can stop and locals have names; at that setting the compiler
keeps a register for each constant `let` too, so the debugger reads it. The program pays nothing for
the debugger until a breakpoint or a step needs it ([Debugging](../embedding/c-api.md#debugging)).

## Commands

The debugger stops before the first line of the program and reads
commands; an empty line repeats the last `step`, `next` or `finish`.

| Command | What it does |
|---|---|
| `break [file:]line` (`b`) | sets a breakpoint; the file defaults to the program, or the one it is stopped in |
| `delete [file:]line` | removes a breakpoint |
| `continue` (`c`) | runs until a breakpoint |
| `step` (`s`) | runs until another line, entering calls |
| `next` (`n`) | runs until another line of this function or its caller |
| `finish` | runs until this function returns |
| `backtrace` (`bt`) | the frames, innermost first: `#n function at file:line` |
| `frame n` | selects frame `n` for `locals`, `upvalues` and `print` |
| `locals` | the selected frame's locals, as `name = value` |
| `upvalues` | the selected frame's function's upvalues |
| `print expr` (`p`) | evaluates `expr` with the frame's locals and upvalues in scope (read only) and prints its values |
| `list` | the lines around the current one |
| `quit` (`q`) | stops the program |

Values print as in the REPL ([REPL](repl.md)). When the program stops at a breakpoint or
step, the debugger prints `file:line` and that source line. An error the
program does not catch stops it there, with its message, before the stack
unwinds. When the program ends the debugger prints `exited` and the command
exits as `tork run` would. When standard input is not a terminal, no prompt
is printed, so a session can be scripted.

## Breakpoints and stepping

Breakpoints set on a file that is not loaded yet are applied when `require`
loads it. Stepping follows the thread that stopped: `step` into a coroutine
resume stops in the coroutine; a task resumed by the scheduler stops only at
its breakpoints.

## Debug Adapter Protocol

`tork debug --dap` reads DAP messages on standard input and writes responses
and events on standard output (Content-Length framing, capped at 64 MiB per
message). While the program runs, a second thread reads the messages and queues
them; the program takes them at its next stop, or at once when one asks it to
(`pause`, a change of breakpoints), through the runtime's interrupt
([Sandbox and interrupts](../embedding/sandbox.md)). It supports:

| Request | |
|---|---|
| `initialize` | capabilities: `supportsConfigurationDoneRequest`, `supportsEvaluateForHovers`, `supportsConditionalBreakpoints`, `supportsHitConditionalBreakpoints`, `supportsLogPoints`, `supportsSetVariable`, and the exception filters below |
| `launch` | `program`, `args`, `stopOnEntry`, `cwd`; `noDebug` runs the program as `tork run` does, with no hooks; `test` runs the program as a test file, as `tork test` does, with `filter` as `--filter` ([tork test](test.md#tork-test)); `checkContracts` lowers `@requires` and `@ensures` contracts to runtime assertions |
| `setBreakpoints` | lines per source; each breakpoint is verified at the line it moved to; any time, also while the program runs |
| `setExceptionBreakpoints` | filters `uncaught` (on by default): an error the program does not catch; `all`: also an error a `do`/`catch`, `try?` or `pcall` catches, before the frames unwind |
| `configurationDone` | starts the program |
| `threads` | one thread, `main` |
| `stackTrace`, `scopes`, `variables` | frames; `Locals` and `Upvalues` scopes; tables expand to their keys |
| `setVariable` | evaluates the value as `print` does and sets the local, the upvalue or the table's key inside a protected call (errors are returned as DAP failures without aborting the program) |
| `continue`, `next`, `stepIn`, `stepOut` | as `continue`, `next`, `step`, `finish` |
| `pause` | stops the running program at its next loop back-edge or call |
| `evaluate` | as `print` |
| `disconnect`, `terminate` | stops the program |

A breakpoint may have:

- a `condition`: an expression evaluated as `print` does when the line is
  reached; the program stops when it is true (not `false` or `nil`). An
  error in the condition stops it, with the error as the stop's text.
- a `hitCondition`: `n` or `>= n` stops from the n-th time the condition
  holds, `> n` after it, `== n` only at it, `% n` every n-th time.
- a `logMessage`: the program does not stop; the message is sent as output,
  each `{expr}` in it replaced by the value of `expr` evaluated and formatted
  inside a protected call as `print` does (`{{` and `}}` are braces).

Events: `initialized`, `stopped` (`entry`, `breakpoint`, `step`, `pause`,
`exception`), `output` (the program's `print`, errors and logpoints),
`exited` and `terminated`. The [tork-vscode](https://github.com/tork-lang/tork-vscode) extension declares the `tork` debugger
type, which runs `tork debug --dap`.
