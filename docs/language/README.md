# The Tork language

Tork is a small, dynamically typed language written with Swift-inspired
syntax:

- **A small core.** Values are tagged: nil, booleans, numbers, 64-bit
  integers, strings, tables, functions, vectors, buffers, threads and
  userdata. Tables are the only data structure; metatables give them
  behaviour. Functions are closures, and coroutines suspend at any call
  depth.
- **Swift changes only the spelling.** Swift-style constructs (`switch`,
  `guard`, `class`, `enum`, `async`/`await`, ...) turn into code that does no
  more work and allocates no more than the core form of the same task: the
  program written with only tables, metatables, closures, calls and the
  standard library.
- **Dynamic typing.** Type annotations are optional, are checked only by the
  optional type checker ([tork check](../toolchain/check.md)), and are erased
  by the compiler.

Every construct in these pages lists what it compiles to and its runtime cost
compared with the core form. "Parity" means the same work and the same
allocations. "Faster" means Tork's instruction set does less work than the
core form. Nothing is slower.

| Page | Contents |
|---|---|
| [Lexical structure](lexical.md) | source files, comments, keywords, literals, operators |
| [Variables and scope](variables.md) | `let`, `var`, blocks, `self`, module scope, globals |
| [Functions and closures](functions.md) | functions, varargs, multiple results, closures |
| [Attributes, effects and contracts](attributes-effects-contracts.md) | `@pure`, `@nothrow`, `@bounded`, `effect`, `@effect`, `@forbid`, `@requires`, `@ensures` |
| [Control flow](control-flow.md) | conditionals, optionals, loops, `switch` |
| [Types](types.md) | `class`, `struct`, `enum`, `extension`, `protocol`, method calls, metamethods, `deinit` |
| [Values](values.md) | numbers, integers, collections, strings |
| [Errors](errors.md) | `throw`, `do`/`catch`, `try?` |
| [Concurrency](concurrency.md) | `async`/`await`, tasks |
| [Modules](modules.md) | files, `public`, whole and selective imports, `require`, `.torkrc` |
| [Type annotations](type-annotations.md) | type syntax, special types, type functions |
| [Grammar](grammar.md) | the EBNF grammar and a complete example |

## Not in Tork

Swift features Tork does not take, and features left out on purpose:

| Feature | Why |
|---|---|
| Checking modes (strict, nonstrict, nocheck) | The type checker has one gradual mode ([tork check](../toolchain/check.md)). |
| Comment directives for optimization or checking modes | Settings live in `.torkrc` and the host's options. |
| `@native`, `@checked`, `@deprecated` attributes | As above. |
| Copy-on-write collections (`[T]`, `[K: V]`) | Copying arrays/tables on mutation adds refcount overhead that the core table form never pays; `class` and tables stay reference-semantic, while `struct` provides opt-in value semantics for flat scalar data ([`struct`](types.md#struct)). |
| Computed properties and property observers (`willSet`/`didSet`) | Each would need an `__index`/`__newindex` function on the type. `subscript` ([Metamethods in type declarations](types.md#metamethods-in-type-declarations)) already provides those functions explicitly. |
| `defer` | Running cleanup during error unwinding needs a handler record on every scope that uses it. |
| String `+` | `+` and `..` stay separate. Merging them would also stop `a .. b .. c` from compiling to one concatenation. |
| Swift bitwise operators `& \| ^ ~ << >>` | `^` is exponent. Bit operations are `Bit32` and `Int` functions. |
| `.count` as a property | `count` is a common field name, so the compiler could not use the length instruction. `#x` is the length, and `count()` is a table method ([Table methods](values.md#table-methods)). |
| Tuples, ranges and `enumerated()` as values | Each would allocate. They exist only in returns, destructuring, `for` and `case`. |
| Overloading by argument count or labels | Needs runtime dispatch, or label-mangled names that break dynamic calls. |
| Runtime generics, runtime protocols, `inout` | No runtime representation without extra cost. Generics and protocols are type-checker only. |
| Actors, `Sendable`, `@MainActor` | A Tork state is single-threaded, so tasks cannot race. Parallelism comes from the host running several states. |
| Detecting a missing `await` at runtime | Would need a check on every call. The optional type checker reports it instead. |
| `withTaskGroup` syntax | Covered by library functions over task handles. |
| `for await x in seq` | Not available yet. It would be a loop calling `await seq.next()`, at the same cost as writing that loop by hand. |
