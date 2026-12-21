# Concurrency

Tork's concurrency is cooperative and single-threaded: tasks are
coroutines that interleave on one thread and switch only at suspension
points. Tork-to-Tork calls never recurse in C ([Interpreter](../internals/instructions.md#interpreter)), so a task can
suspend from any call depth, which makes `await` free. The `Coroutine`
library is available unchanged.

## `async` and `await`

```swift
async func loadProfile(_ id: String) throws -> Profile {
    let data = try await http.get("/users/\(id)")   // suspends until the host replies
    await Task.sleep(0.5)                            // suspends for 0.5 seconds
    return Profile.decode(data)
}

let onTap = { () async in await save() }             // async closure
```

- `async` marks a function or closure as an async context. At runtime it is an
  ordinary function; the prototype records the flag for the debugger and the
  optional type checker.
- `await` is allowed only in an async context: an `async func`, an `async`
  closure, or a closure passed directly to `Task`. Anywhere else it is a
  compile error.
- **`await` followed by a call** (`await f(x)`, `try await http.get(url)`)
  compiles to a plain call. If `f` needs to wait, it suspends the current task
  itself ([Host operations](#host-operations)). `await` adds no instruction.
- **`await` followed by anything else** (`await t`, `await a`, `let (x, y) =
  await (a, b)`) waits for task handles: it compiles to a call of the global
  `Task.await(...)`, whatever a local named `Task` says, which returns each
  task's results, or rethrows the first error in argument order. `await`
  covers the whole binary expression to its right, as in Swift: write
  `(await t) + 1`.
- Suspending outside a task (for example, the host calls an async function
  directly on the main thread and it tries to wait) raises an error, as
  yielding outside a coroutine does.
- `tork check` reports a call of a known `async` function from a `func` that is
  not `async`, or from top-level code, since it would suspend outside a task
  ([Effects](../toolchain/check.md#effects)).

## Tasks

```swift
let t = Task { try await loadProfile("ann") }       // start a task, get a handle
let profile = try await t                           // wait for its result

async let a = loadProfile("ann")                    // start two child tasks
async let b = loadProfile("bob")
let (pa, pb) = try await (a, b)                     // wait for both

t.cancel()
if Task.isCancelled() { return }                    // inside a task
```

- `Task { body }` creates a task from the closure and puts it on the ready
  queue. It starts on the scheduler's next turn, not inside the `Task` call,
  as in Swift. `Task` is a callable library table; `Task { }` is an ordinary call with
  a trailing closure.
- `async let x = f(args)` starts `f(args)` as a task and binds `x` to its
  handle. When the right-hand side is a call, the function and its arguments
  are passed to the task directly, with no closure (a method call on a name
  passes the name as `self`); any other value runs in a closure. Reading
  `x` requires `await x`, and `async let` is allowed only in an async
  context.
- A task handle has `cancel()`. Cancelling marks the task. The scheduler does
  not resume it again: it closes the task's coroutine at its current
  suspension point, and `await` on it raises a `CancellationError`: `catch let e as CancellationError { }` catches it.
- An error thrown in a task that nobody awaits goes to the host's task error
  handler ([Task scheduler](../library/task.md)).
- `Task.sleep(seconds)`, `Task.yield()`, `Task.isCancelled()` and the other
  scheduler functions are members of callable `Task` ([Standard library](../library/README.md)).

## Host operations

A host function that waits for something (a network reply, a file, an engine
event) suspends the calling task and resumes it later with results
([Task scheduler](../library/task.md)). From Tork it looks like any other call:

```swift
let reply = try await http.get(url)
let hit = await physics.raycast(origin, dir)
```

## Costs

| Construct | Compiles to | Cost |
|---|---|---|
| `async func`, `async` closure | an ordinary function with a flag | parity |
| `await f(x)` | a plain call | parity with calling a function that yields |
| `await t`, `await (a, b)` | `Task.await` compiler-support call; returns at once if the task finished | parity, and cheaper than promise libraries, which allocate per continuation |
| `Task { }` | one coroutine plus a small result record, queued | O(1) queued construction |
| `async let x = f(a)` | one coroutine started on `f` with `a`, no closure | parity with `Task(f, a)` |
| `t.cancel()` | marks the task; the coroutine is closed by the scheduler | the existing cancellation contract |

A task costs one coroutine (a thread header and an initial stack of about 32
values, roughly 600 bytes) plus a result record of about 48 bytes. Stacks grow
only when needed.

## Canonical Task surface

`Task(f, ...)` queues a function and arguments for a later scheduler turn.
`Task.spawn` starts immediately until suspension; `Task.delay` schedules a
future start. `Task.sleep`, `Task.yield` and `Task.isCancelled` retain their
existing behavior. Cancellation is `handle.cancel()`, and CancellationError
is the existing global type. There is no lowercase task namespace, public
defer constructor alias, namespace cancel function or namespace error alias.

`Task.await` remains a reachable compiler support entry: non-call await syntax
lowers to it, and async let lowers to the canonical global callable Task.
The compiler addresses the global despite lexical shadowing and keeps the
existing evaluation order/count, method receivers and multiple results.
Ordinary source uses await syntax. This support entry is not claimed private.
No scheduler record, queue, heap, cancellation or host API contract changes.
