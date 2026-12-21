# Garbage collector

## Algorithm

Incremental tri-color mark and sweep:

1. **Pause.** Waiting for enough allocation debt.
2. **Mark.** Roots (registry, globals, string metatable and other per-type
   metatables) are grayed; the main thread's stack waits for the remark. Gray objects are processed in steps; a table with more
   than 1024 slots is processed 1024 slots per step. When
   the gray list empties, the roots and the stack are marked once more, still
   in steps, so objects made during marking are mostly marked before the
   atomic phase; a step whose batch empties the gray list goes on to the
   remark or the atomic phase, so a program graying one object per step
   through a barrier cannot hold marking open. A table made after this
   remark starts black. The first marking of the roots, the remark and
   the atomic phase each end their step, so no other work adds to the
   longest pieces.
3. **Atomic.** Re-scan the roots, threads that ran during marking and open
   upvalues; traverse weak tables again and clear them; flip the current
   white. This is the only non-incremental step and touches only threads,
   weak tables, and what was made since the last re-scan.
4. **Sweep.** Walk allocator pages, freeing objects of the old white and
   resetting survivors. A dead string leaves the intern table as its page is
   swept. A page whose dead objects own many blocks (a page of
   coroutines frees their stacks and frames) is swept over several steps.

Two whites let objects created during sweep survive the current cycle.

## Pacing

- Every allocation adds its size to the GC debt. When the debt passes the step
  size, the allocating call performs a step whose work (in bytes traversed or
  swept) is the step size multiplied by the step multiplier (250%), capped at one
  base step's work (step size × 200%), so a large allocation never makes one
  step mark a whole small heap; the rest of the debt is paid at the
  following safe points. The step size is the larger of the configured
  one (1 KB) and the live heap / 1024. Safe points are the instructions and API calls that allocate objects
  and the table stores that may add a key.
- The next cycle starts when the heap reaches `live after last cycle × goal`,
  but never below 128 KB.
- Host controls: `tk_gc(L, TK_GC_STEP, kb)` performs a bounded step (for a
  per-frame budget), plus `STOP`, `RESTART`, `COLLECT`, `COUNT`, `SETGOAL`,
  `SETSTEPMUL`, `SETSTEPSIZE`.
- Default parameters are chosen by measurement on the benchmark suite.

## Barriers

- **Tables, upvalues and other objects:** a white key or value stored into a
  black object is marked immediately, so a black object never refers to a
  white one. One check on the store path, taken only
  while a cycle runs. A hash insertion that moves a node of a black table
  marks the moved key and value, since the table may be traversed piece by
  piece.
- **Thread stacks:** no barrier on stores. A thread being resumed, or called
  from C with `tk_call`, `tk_pcall` or `tk_cpcall`, stays gray; one resumed,
  called, or written through the API after it turned black turns gray again.
  Either way it is re-scanned in the atomic phase.

## Weak tables

`__mode = "k"`, `"v"` or `"kv"`. Weak tables are collected on a
list during marking and cleared in the atomic phase.

## Finalization

Two mechanisms:

**Userdata destructors.** A host registers a destructor per userdata tag
(`tk_setuserdatadtor`). Destructors run during sweep, receive only the payload
pointer, and must not call into the runtime. This is what native object
bindings need, and it costs nothing for other objects.

**Finalizers (`deinit`, [deinit](../language/types.md#deinit)).**

- The finalizer is the type table's hidden `__deinit` function. `TOBJ`'s C operand
  is 2 when an ancestor's layout is known only at run time: it fills inherited
  literal defaults and then checks the type table for `__deinit`, even if the
  class declares its own finalizer. With a known layout, C is 1 when the class
  declares or inherits `deinit`, 0 otherwise. `tk_addfinalizer` registers any
  table from C (ignoring duplicate registration of a table already on the
  finalizable list; `TOBJ` registers freshly created instances in O(1)).
  Registered instances are on the state's finalizable list, an array; objects
  of other types are never on it, so they pay nothing.
- In the atomic phase, after marking, the collector walks the finalizable
  list. Each unmarked instance is moved to the pending list and its contents
  are marked, so it survives this cycle. The pending list's room is reserved
  at registration, so the atomic phase never allocates. A minor cycle judges
  young instances only. Queued instances are made young again, with the new
  white, so once their finalizer has run a minor cycle can free them, and
  their bytes are left out of the live-heap estimate that paces the next
  cycle. Weak tables keep their entries until the cycle that frees them.
- Pending finalizers never run inside the collector, where library code may
  hold raw pointers. The step that queues them raises the interrupt
  flag, and they run at the VM's next loop back-edge or call, on a dedicated
  finalizer thread, in the order the instances were registered. They also
  run on `tk_runfinalizers(L, budget)` for hosts that want to choose the
  moment, and after `tk_gc(L, TK_GC_COLLECT, 0)`, which then collects again. The host's interrupt callback is not called for them. The interrupt
  and the thread's environment apply, so a finalizer can allocate, call
  anything, or raise.
- An error in a finalizer goes to the handler set with `tk_setfinalizererror`
  and does not stop the remaining finalizers. Formatting and invoking the
  handler run inside a protected call without heap allocation so an out-of-memory
  condition or error inside the handler cannot abort the host or leave the
  finalizer thread unbalanced. The default handler writes to stderr. An abort
  (`tk_abort`) in a finalizer or its error handler stops the run; the remaining
  finalizers stay pending.
- After its finalizer runs, an instance is an ordinary object: if it is still
  unreachable, the next cycle frees it; if the finalizer made it reachable, it
  stays alive, and it is never finalized again.
- `tk_close` runs all pending finalizers, then the finalizers of every
  remaining registered instance, then those the finalizers registered,
  before freeing the state.
- A subclass `deinit` ends with a call of the parent's ([deinit](../language/types.md#deinit));
  a subclass without one copies the parent's `__deinit` with its other
  metamethods.
- The `finalizers` benchmark gates run time only: the extra cycle
  and the atomic marking cost heap and GC time that explicit cleanup does
  not pay.
- The costs: one list insert per instance of a finalizable type, one walk of
  that list per cycle, and one extra cycle before the memory is reused.

## Generational mode

Workloads that keep a medium live set and allocate many short-lived objects
(the `alloc` benchmark) spend most of their collection time re-marking the
same old objects every cycle. A generational mode marks and sweeps only what
is new.

- **Ages.** An object is young when made. A survivor of a cycle is old (an
  OLD bit) and white again. A minor cycle neither traverses nor frees old
  objects. `tk_openlibs` ends by making everything it created old.
- **Barrier.** A young value stored into an old or black object is marked:
  tables, closures, prototypes and threads go on the gray list, which is
  kept across cycles and so is the remembered set; an object with no list
  link (string, buffer, userdata, upvalue box) is made old at once and, during
  a major sweep, kept through that sweep (one of two KEEP bits, alternating
  between major cycles, so a mark left behind the sweep does not keep the
  object through the next one), and its references are marked. An old
  thread written to goes on the gray-again list once per cycle.
- **Minor cycle.** Starts when a nursery's worth is allocated after a cycle
  (the live heap / 4, at least 192 KB). It runs in steps like an incremental
  cycle and sweeps only pages that may hold young objects (pages with free
  room, or young survivors kept gray) and young large objects.
- **Major cycle.** The incremental cycle over everything, starting from the
  roots alone (the remembered lists are whitened first, a piece per step,
  each object counted as a cache miss's worth of work). Once only major
  cycles run, the barrier stops remembering young values between
  cycles, as the next cycle traces from the roots anyway. It is due when the
  live heap has grown past `goal` (170%) of its size after the last major
  cycle, and then starts at once. When a minor cycle keeps most of its
  nursery (the live heap is growing), the collector runs only major cycles
  from then on, each starting when the heap reaches the live heap × 202%,
  as an incremental collector.
- **Weak tables, finalizers, threads.** Weak tables reached by a cycle are
  cleared in its atomic phase; an old weak table's young entries are kept by
  the barrier until a major cycle. Finalizable objects are checked in every
  atomic phase.
- **Costs.** No work per allocation; old objects cost nothing per minor cycle
  unless written to.

## The host's objects in the collection

A host whose native objects hold Tork values, and whose Tork values stand
for native objects, joins the two heaps' reachability:

- **Userdata marks.** `tk_setuserdatamark(L, tag, markfn)`: when marking
  reaches a userdata of the tag, `markfn` gets its payload, so the host
  marks its native object.
- **Weak references.** `tk_weakref` returns a reference that does not keep
  its value alive: the values sit in a table with weak values made on first
  use. `tk_getweakref` pushes the value, or nil once collected;
  `tk_weakunref` frees the reference. Slots the collector cleared are not
  reused until freed.
- **Embedder callback.** `tk_setembeddergc(L, fn)`: `fn(L, NULL)` when a
  cycle starts (forget what was marked); in the atomic phase, after the
  gray-again lists, `fn(L, markref)` marks, through `markref(L, ref)`, the
  weak references reachable from native objects marked since, and is called
  again after each propagation until it marks nothing new; weak tables are
  cleared and finalizable objects separated after that.
- A state with either callback runs only major cycles: a minor cycle does
  not traverse old userdata, so their native objects would not be marked.
- The callbacks run inside the collector and may only read the state.
