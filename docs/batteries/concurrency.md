# Concurrency

A pure battery on the standard [Task scheduler](../library/task.md).
Use `import Concurrency` for groups, channels, timers and streams. Task remains
in stdlib. Cooperative algorithms, cancellation and callback ordering are
unchanged. Waiting operations require a running task.

Hosts link `libtork_concurrency.a` and call `tork_open_concurrency(L)` to
register its loader. Registration creates no global or module payload; imports
initialize and cache the canonical module through the per-state registry.
Base, table methods and Task must already be open. Missing or disabled
prerequisites raise an error on import. Math and Coroutine are not dependencies.
Failed loading publishes no module; imports may retry. Embedded bytecode works
without the compiler. The host continues to drive `tk_taskstep`.

The suspending operations (`TaskGroup.next`, `TaskGroup.waitForAll`, `withTaskGroup`, `Channel.send`, `Channel.receive`, `AsyncStream.next`, `withTimeout`) are declared `async`, and those that can fail are declared `throws`, so `tork check` enforces both `await` and `try` at their calls ([Effects](../toolchain/check.md#effects)). Task-scheduling helpers carry `@effect(Task)` and timers carry `@effect(Task, Clock)`.

## `TaskGroup`

| Member | Meaning |
|---|---|
| `TaskGroup()` | an empty group |
| `g.addTask(body, ...)` | starts `body(...)` as a child task, queued like `Task` |
| `g.next()` | waits for the next child to finish, in completion order, and returns its results; rethrows its error; returns nothing when every child has been returned |
| `g.waitForAll()` | waits for every remaining child and returns a table of their first results in completion order; if one throws, cancels the others and rethrows |
| `g.cancelAll()` | cancels every child that has not finished and wakes waiting `next` calls once no children remain |
| `g.isEmpty()`, `#g` | the children not yet returned by `next` |
| `Concurrency.withTaskGroup(body)` | calls `body(g)` with a new group and returns its results; children still running when it returns are awaited, and when it throws they are cancelled and the error rethrown |

Cancelling the task that waits in `next` does not cancel the children;
`cancelAll` does. Multiple tasks waiting in `next` are woken in FIFO order.

## `Channel`

| Member | Meaning |
|---|---|
| `Channel(capacity)` | a channel holding up to `capacity` values (default 0: each `send` waits for a receiver; `@requires(capacity >= 0)`); `capacity` must be a finite non-negative integer |
| `Channel.unbounded()` | an unbounded buffered channel (`send` never blocks while open) |
| `ch.send(value) async throws` | waits until the value is taken or buffered (`@requires(value != nil)`); throws `ChannelError` when closed |
| `ch.receive() async` | waits for a value; nil once the channel is closed and empty |
| `ch.trySend(value) throws` | true when it was taken or buffered without waiting (`@requires(value != nil)`) |
| `ch.tryReceive()` | a value available without waiting, or nil (`@nothrow`) |
| `ch.close()` | closes it: waiting receivers get nil, waiting senders throw `ChannelError`; buffered values can still be received |
| `ch.isClosed()`, `ch.isEmpty()`, `ch.count()`, `ch.capacity()`, `#ch` | `@pure @bounded` inspection (`count`/`#` count buffered values) |
| `Concurrency.ChannelError` | typed error raised on closed-channel send or invalid capacity |

Values are received in the order they were sent, and waiting tasks are
served first come, first served. A loop over a channel is
`while let x = ch.receive() { }`: a `for`-`in` iterator cannot suspend
(`for await` is deferred, [Not in Tork](../language/README.md#not-in-tork)).

## `Timer` and `AsyncStream`

| Member | Meaning |
|---|---|
| `Timer.scheduled(interval, repeats, body)` | calls `body(timer)` in its own task after `interval` seconds (`@requires(interval >= 0)`), and again every `interval` when `repeats` is true; returns the timer (`@discardableResult @effect(Task, Clock)`) |
| `Timer.after(seconds, body)`, `Timer.every(seconds, body)` | convenience one-shot and repeating timer constructors (`@discardableResult @effect(Task, Clock)`) |
| `t.invalidate()`, `t.isValid()` | stops it; a timer that does not repeat is invalid once fired |
| `AsyncStream(build)` | calls `build(continuation)` at once; `continuation.yield(value)` buffers a value (never waits) and `continuation.finish()` ends the stream |
| `s.next()` | waits for the next value; nil once finished and empty |

## Cancellation

| Function | Meaning |
|---|---|
| `Concurrency.checkCancellation()` | throws a `CancellationError` when the current task is cancelled |
| `Concurrency.withTimeout(seconds, body)` | runs `body()` in a child task and returns its results; if it has not finished after `seconds` (or if the caller is cancelled), cancels the child and throws `TimeoutError` (or `CancellationError`) |
| `Concurrency.TimeoutError` | the type; instances have `message` `"timed out after N seconds"` |


## Reference

<!-- tork doc begin -->

### Concurrency.ChannelError

```swift
class ChannelError
```

The error `Channel` throws on closed-channel sends or nil payloads.

```swift
import Concurrency
let ch = Concurrency.Channel(1)
ch.close()
let (ok, e) = pcall({ try ch.trySend(1) })
print(ok, e is Concurrency.ChannelError)   // false true
```

### Concurrency.ChannelError.message

```swift
let message
```

The error's text.

### Concurrency.ChannelError.description

```swift
@pure @bounded
```

Returns `message`, which `String(e)` gives.

**Returns:** The message.

### Concurrency.TimeoutError

```swift
class TimeoutError
```

The error `withTimeout` throws: an instance whose `message` is `"timed out after N seconds"`.

### Concurrency.TimeoutError.message

```swift
let message
```

The error's text.

### Concurrency.TimeoutError.description

```swift
@pure @bounded
```

Returns `message`, which `String(e)` gives.

**Returns:** The message.

### Concurrency.TaskGroup

```swift
class TaskGroup<Element>
```

A group of child tasks, awaited in completion order.

Cancelling the task that waits in `next` does not cancel the children; `cancelAll` does.

```swift
import Concurrency
Task { () async in
    let g = Concurrency.TaskGroup()
    g.addTask({ 2 })
    print(try await g.next())   // 2
}
```

### Concurrency.TaskGroup.addTask

```swift
@effect(Task)
```

Starts a function as a child task, queued like `Task`.

**Parameters**

- `body`: The child's function.
- `arguments`: Its arguments.

### Concurrency.TaskGroup.next

```swift
@effect(Task)
```

Waits for the next child to finish, in completion order.

**Returns:** Its results, or nothing when every child has been returned.
**Throws:** The child's error.

### Concurrency.TaskGroup.waitForAll

```swift
@effect(Task)
```

Waits for every remaining child; if one throws, cancels the others.

**Returns:** A table of their first results, in completion order.
**Throws:** The first error.

```swift
import Concurrency
Task { () async in
    let g = Concurrency.TaskGroup()
    for i in 1...3 { g.addTask({ i * 10 }) }
    print(#(try await g.waitForAll()))   // 3
}
```

### Concurrency.TaskGroup.cancelAll

```swift
@effect(Task)
```

Cancels every child that has not finished.

### Concurrency.TaskGroup.isEmpty

```swift
@pure @bounded
```

Returns whether every child has been returned by `next`; `#g` counts the others.

**Returns:** Whether the group is empty.

### Concurrency.TaskGroup.#

```swift
@pure @bounded
```

The children not yet returned by `next`.

### Concurrency.withTaskGroup

```swift
@effect(Task)
```

Calls a function with a new group and returns its results.

Children still running when it returns are awaited; when it throws, they are cancelled and the error rethrown.

**Parameters**

- `body`: Called with the group.

**Returns:** `body`'s results.
**Throws:** `body`'s error or a child's.

```swift
import Concurrency
Task { () async in
    let n = try await Concurrency.withTaskGroup({ (g) in
        g.addTask({ 1 })
        return 7
    })
    print(n)   // 7
}
```

### Concurrency.Channel

```swift
class Channel<Element>
```

A channel between tasks: values are received in the order they were sent, and waiting tasks are served first come, first served.

A loop over a channel is `while let x = await ch.receive() { }`.

```swift
import Concurrency
let ch = Concurrency.Channel(2)
Task { () async in
    try await ch.send("a")
    ch.close()
}
Task { () async in print(await ch.receive()) }   // a
```

### Concurrency.Channel.init

```swift
@bounded
```

Creates a bounded channel.

**Parameters**

- `capacity`: The values it buffers (a non-negative finite integer); 0 when omitted, so each `send` waits for a receiver.

### Concurrency.Channel.send

```swift
@effect(Task)
```

Waits until a value is taken or buffered.

**Parameters**

- `v`: The value, not nil.

**Throws:** A `ChannelError` when the channel is closed or `v` is nil.

### Concurrency.Channel.trySend

```swift
@effect(Task)
```

Gives a value to a waiting receiver or the buffer, without waiting.

**Parameters**

- `v`: The value, not nil.

**Returns:** Whether it was taken or buffered.
**Throws:** A `ChannelError` when the channel is closed or `v` is nil.

```swift
import Concurrency
let ch = Concurrency.Channel(1)
print(try ch.trySend(1), try ch.trySend(2))   // true false
```

### Concurrency.Channel.receive

```swift
@effect(Task)
```

Waits for a value.

**Returns:** The value, or nil once the channel is closed and empty.

### Concurrency.Channel.tryReceive

```swift
@effect(Task)
```

Returns a value available without waiting.

**Returns:** The value, or nil.

```swift
import Concurrency
let ch = Concurrency.Channel(1)
let _ = try ch.trySend("x")
print(ch.tryReceive(), ch.tryReceive())   // x nil
```

### Concurrency.Channel.close

```swift
@effect(Task)
```

Closes the channel: waiting receivers get nil and waiting senders throw `ChannelError`; buffered values can still be received.

### Concurrency.Channel.isClosed

```swift
@pure @bounded
```

Returns whether the channel is closed.

**Returns:** Whether `close` was called.

```swift
import Concurrency
let ch = Concurrency.Channel()
ch.close()
print(ch.isClosed())   // true
```

### Concurrency.Channel.count

```swift
@pure @bounded
```

Returns the number of buffered values; `#ch` gives the same.

**Returns:** The buffered count.

### Concurrency.Channel.capacity

```swift
@pure @bounded
```

Returns the channel's buffer capacity (or infinity for unbounded channels).

**Returns:** The capacity.

### Concurrency.Channel.#

```swift
@pure @bounded
```

The number of buffered values.

```swift
import Concurrency
let ch = Concurrency.Channel(4)
let _ = try ch.trySend(1)
print(#ch)   // 1
```

### Concurrency.Channel.unbounded

```swift
@bounded
```

Creates an unbounded channel whose buffer grows without limit, written `Channel.unbounded()`.

**Returns:** A new unbounded `Channel`.

```swift
import Concurrency
let ch = Concurrency.Channel.unbounded()
let _ = try ch.trySend("a")
print(ch.tryReceive())   // a
```

### Concurrency.Timer

```swift
class Timer
```

A timer that calls a function after an interval, once or repeatedly: `Timer.scheduled(interval, repeats, body)`, `Timer.after(seconds, body)`, or `Timer.every(seconds, body)`.

```swift
import Concurrency
Concurrency.Timer.after(0, { (t) in print("fired") })   // fired
```

### Concurrency.Timer.invalidate

```swift
@effect(Task)
```

Stops the timer.

### Concurrency.Timer.isValid

```swift
@pure @bounded
```

Returns whether the timer will still fire; one that does not repeat is invalid once fired.

**Returns:** Whether it is valid.

```swift
import Concurrency
let t = Concurrency.Timer.after(10, { (t) in })
t.invalidate()
print(t.isValid())   // false
```

### Concurrency.Timer.scheduled

```swift
@discardableResult
```

Calls a function in its own task after an interval, and again every interval when `repeats` is true, written `Timer.scheduled(interval, repeats, body)`.

**Parameters**

- `interval`: The seconds to wait (>= 0).
- `repeats`: Whether it fires again.
- `body`: Called with the timer.

**Returns:** The timer.

### Concurrency.Timer.after

```swift
@discardableResult
```

Schedules a one-shot timer that fires once after `seconds`, written `Timer.after(seconds, body)`.

**Parameters**

- `seconds`: Delay in seconds (>= 0).
- `body`: Called with the timer.

**Returns:** The timer.

### Concurrency.Timer.every

```swift
@discardableResult
```

Schedules a repeating timer that fires every `seconds`, written `Timer.every(seconds, body)`.

**Parameters**

- `seconds`: Period in seconds (>= 0).
- `body`: Called with the timer.

**Returns:** The timer.

### Concurrency.AsyncStream

```swift
class AsyncStream<Element>
```

A stream of values produced by a builder: `AsyncStream(build)` calls `build(continuation)` at once, `continuation.yield(value)` buffers a value and `continuation.finish()` ends the stream.

```swift
import Concurrency
let s = Concurrency.AsyncStream({ (c) in c.yield(1); c.finish() })
Task { () async in print(await s.next(), await s.next()) }   // 1 nil
```

### Concurrency.AsyncStream.init

```swift
init(_ build: Any)
```

Creates a stream and calls its builder at once.

**Parameters**

- `build`: Called with the continuation.

### Concurrency.AsyncStream.next

```swift
@effect(Task)
```

Waits for the next value.

**Returns:** The value, or nil once the stream is finished and empty.

### Concurrency.checkCancellation

```swift
@bounded
```

Throws a `CancellationError` when the current task is cancelled.

**Throws:** `CancellationError`.

```swift
import Concurrency
Task { try Concurrency.checkCancellation(); print("not cancelled") }   // not cancelled
```

### Concurrency.withTimeout

```swift
@effect(Task, Clock)
```

Runs a function in a child task with a time limit.

**Parameters**

- `seconds`: The limit (>= 0).
- `body`: The function.

**Returns:** `body`'s results.
**Throws:** A `TimeoutError` when it has not finished in time (it is cancelled), or `body`'s error.

```swift
import Concurrency
Task { () async in
    let r = try await Concurrency.withTimeout(1, { 5 })
    print(r)   // 5
}
```

<!-- tork doc end -->
