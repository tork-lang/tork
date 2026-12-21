# Threads, calls and errors

## Stacks and frames

- Each thread has one value stack (registers of all frames) and one array of
  frame records: function, base, saved pc, expected result count. Vararg count
  is computed from `base - func - 1 - nparams`.
- Stacks grow by reallocation. Frames store offsets, not pointers, so growth
  needs no fix-up walk except for open upvalues, which are rebased.
- There is no tail-call elimination: `return f(x)` is a call followed by a
  return, so error levels, `Debug.info` levels and tracebacks show every
  call. There is no `TAILCALL` instruction.
- A C function sees its arguments as stack indices `1...n` and returns the
  number of results it pushed ([Stack indices](../embedding/c-api.md#stack-indices)).
  Ordinary positive and negative indices are decoded inline; registry,
  globals and upvalue pseudo-indices share one out-of-line decoder to avoid
  duplicating that code in each C API function.

- The main thread's record is held inline at the end of the global state,
  and the interpreter reads it on every instruction. Its offset in the
  global state affects interpreter speed by a few percent (measured on
  `spectralnorm`: up to 7% when 96 bytes were inserted before it), so new
  global fields go after it.

## Coroutines

`Coroutine.create/resume/yield/wrap/status/isYieldable/close`.
Because Tork-to-Tork calls do not recurse in C, a coroutine can yield from any
depth of Tork calls, including inside `TRY` regions and `try?` calls. A C
function can yield by returning `tk_yield(L, n)`; it can resume work through a
continuation function registered with `tk_pushcclosurek`.

## Errors

- Any value can be an error.
- `error(msg, level)` adds position information to string messages.
  `throw` never does ([Errors](../language/errors.md)).
- `tk_pcall`, `tk_pcallyieldable`, `tk_cpcall`, `tk_resume`, `tk_resumeerror`,
  `tk_load`, `tk_loadstring` and `tk_dostring` are the C entry points that catch
  errors. Every other API function documents whether it may raise.
- Out of memory is an ordinary error with a preallocated message, raised after
  the failed allocation leaves the state consistent.
- A message handler (`tk_pcall`'s `errfunc`, `xpcall`'s handler) changes the
  error value, never its status: `tk_pcall` returns the status of the error
  it caught, and `TK_ERRERR` only when the handler itself fails.
- **Aborts.** `tk_abort(L)`, from a C function or a callback running on `L`
  (an interrupt, a finalizer error handler), stops `L` with `TK_ERRABORT`.
  It allocates nothing and its error value is nil. No `do`/`catch`, `try?`,
  `pcall`, `xpcall` or message handler catches it, and
  `debugprotectederror` does not run for it: it unwinds to the host's
  `tk_pcall`, `tk_cpcall` or `tk_resume`, which returns `TK_ERRABORT`. A
  message handler that itself aborts also unwinds to the host with
  `TK_ERRABORT`, including when its protected call crossed a yield.
  A coroutine a script resumed aborts its resumer too, and a task ends
  cancelled ([The task scheduler](../library/task.md)). A host stops a script
  that exceeded its budget this way, where a raised error could be caught by
  the script it stops.
- **Rethrowing.** A C function that ran a `tk_pcall` and did its own
  cleanup passes the failure on with `tk_rethrow(L, status)`: the error value
  stays on top, the status (`TK_ERRRUN`, `TK_ERRSYNTAX`, `TK_ERRMEM`,
  `TK_ERRERR` or `TK_ERRABORT`) is kept, and nothing is allocated, so out of
  memory stays out of memory and an abort stays an abort.
- A thread that C calls without resuming it (`tk_call`, `tk_pcall` or
  `tk_cpcall` on a coroutine, as a debugger's evaluation does) is marked
  running for the call, as `tk_resume` marks it, so the collector rescans its
  stack in the atomic phase ([Barriers](gc.md#barriers)).
