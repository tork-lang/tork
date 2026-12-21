# The task scheduler

`async`/`await` ([Concurrency](../language/concurrency.md)) needs only coroutines from the core. The
optional Task library adds a scheduler on top. It is part of the standard
library, can be left out of a build, and uses only the public coroutine API.

**State.** The scheduler keeps, per `tk_State`:

- a ready queue: a ring buffer of task records, in FIFO order;
- a timer heap: a binary min-heap of records by wake time, used by
  `Task.sleep` and `Task.delay`;
- one task record per task: a frozen opaque table whose internal scheduler
  slots (the thread; a status: queued, running, waiting, sleeping, suspended by
  the host, done, failed, cancelled, packed with the cancel flag and the count
  of values for the next resume; the waiter list links; the wake and start
  times; the heap position or the awaited task) are hidden from script and
  C-API table access (`t[1]`, `rawGet`, `pairs`, `#` all see an empty frozen
  table). Scripts cannot read internal slots such as the coroutine or waiter
  links.
  The results or the error stay on the finished thread's stack. A task
  waits for one task at a time, so waiters form a list through the records
  and no suspension allocates.
- Only the scheduler makes handles. The handle metatable is protected:
  `getMetatable` on a task gives the string `"task"`, so a script cannot
  give the metatable to a table of its own, and every library function
  that takes a task checks that it is a record the scheduler made.
- The state hangs off the global state as one GC root. Opening the library
  makes callable `Task` and global `CancellationError` (optional higher-level
  primitives live in the `Concurrency` battery); the queue, the heap and the
  record metatable are made with the first task.

**Driving it.** The host owns time and calls

```c
int tk_taskstep(tk_State *L, double now, double budget);
```

once per frame or event-loop turn. It moves timers due at `now` to the ready
queue, then resumes the tasks ready when the step started, in order, until
they have all run or `budget` seconds have passed (checked between tasks; no
limit when `budget <= 0`). Tasks queued during the step (by `Task.yield`,
`Task`, or a finished task waking its waiters) run in the next
step, so a step always ends. A task that runs too long
without suspending is stopped through the interrupt mechanism ([Sandbox and interrupts](../embedding/sandbox.md)), as any
script is. The return value is the number of tasks not finished, so a host
can tell when everything has finished. `tk_tasknext(L)` tells the host when to
step again: 0 when a task is ready, the seconds from the last step's `now`
until the first timer, or -1 when no task can run without the host.
`tork run` drives the scheduler after the main chunk this way, sleeping
until the next timer.

**Suspending and resuming.**

- `Task.await(t...)`: waits for each task in argument order, then returns
  all their results, or rethrows the first failure in argument order. A task
  already finished costs nothing: when all are, it returns at once. A task
  cannot wait for itself. When a task finishes, its waiters go back on the
  ready queue.
- Host operations follow one pattern. The C function starts the operation,
  takes a reference to the current task with `tk_taskcurrent(L)`, and returns
  `tk_yield(L, 0)`. When the operation completes, the host pushes the results
  onto `L` and calls `tk_taskresume(L, task, nresults)`, which moves them to
  the task and queues it. To fail instead, it calls `tk_taskfail(L, task)`
  with the error on the stack; the error is raised where the task is
  suspended. Either call releases the reference, and returns 1, or 0 when
  the task no longer waits (it was cancelled meanwhile; the values are
  dropped), so an operation can hand its result to another waiter. A task
  that suspends with a bare `Coroutine.yield` waits in the same state, for
  the host or a cancel.
- `Task.spawn(f, ...)` runs `f` at once until it first suspends;
  `Task(f, ...)` queues it; `Task.delay(s, f, ...)` queues
  it after `s` seconds; `Task.sleep(s)` returns the seconds actually slept. Suspending outside a task raises "attempt to suspend outside a
  task".
- `Task.yield()` puts the current task at the back of the ready queue.

**Errors and cancellation.**

- An error that leaves a task's body marks the task failed and stores the
  error. Waiters rethrow it. If nobody waits for it when it finishes, the
  error goes to the handler set with `tk_settaskerror(L, fn)`, called with
  the error and the task (the default prints it to stderr).
- `t.cancel()` marks the task cancelled. A sleeping,
  waiting or host-suspended task goes back on the queue, and a queued one
  stays there; when its turn comes it is closed instead of being resumed,
  and its waiters receive a `CancellationError`, a type the library
  exposes as a global, whose instances are frozen and print as
  "CancellationError". A running task notices only when it next suspends,
  or by checking `Task.isCancelled()`.
- A task the host stops with `tk_abort` ([Errors](../internals/threads.md#errors))
  ends cancelled as well: its waiters receive a `CancellationError`, and
  the step goes on with the next task.

**Hosts with their own scheduler.** An engine with its own job system can
skip the Task library and drive coroutines with `tk_resume` directly. Only
`async`/`await` syntax that reaches `Task.await`, `Task` or `async let`
needs the library.

**Parallelism.** A `tk_State` is single-threaded. Tasks interleave and never
run at the same time, so they need no locks. A host that wants several
cores runs several states and passes data between them by copying.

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
