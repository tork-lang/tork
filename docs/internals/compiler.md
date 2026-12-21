# Compiler

1. **Lexer.** Hand-written, one token of lookahead plus line-start tracking for
   the statement rules ([Source files](../language/lexical.md#source-files)). Keywords are recognized through the
   intern flag of the compiler's own name table (`tkc_compile` has no state),
   without a separate keyword table lookup.
2. **Parser.** Recursive descent with precedence climbing, building an AST in
   one arena. The arena is freed in one call when compilation ends. The first
   syntax error stops compilation. Nesting is limited to 1000 levels:
   blocks, functions, parentheses and types, and also each link of a chain
   of binary operators or of calls, fields, indexing, `!` and `as`, since
   every later pass walks the tree recursively. The passes keep their
   recursive frames small (helpers they call are not inlined into them),
   so the deepest input fits the stack in [C API](../embedding/c-api.md).
3. **Resolver.** Binds names to locals, upvalues, type members (implicit
   `self`), module locals, imports and globals. Classifies calls as method or
   plain ([Method calls and plain calls](../language/types.md#method-calls-and-plain-calls)), records which `let` locals are constants, and
   collects class layouts for constructors. Selective imports expand
   to accesses through a shared module binding before calls are classified;
   their source bindings remain available to the checker and editor tools.
   An import alias stores its import declaration in the local binding's named
   metadata union, sharing space with the literal pointer used by constant
   bindings; the binding flags select the member. References expand directly
   from the declaration's shared module root and selected member, without a
   temporary qualified-expression tree per alias. Selected member references
   reuse the parsed name storage (which fits on both native and wasm32 targets)
   and retain their source alias for tooling. REPL exports construct the access
   temporarily during code generation. Import and REPL lookup remain linear.
4. **Folding.** Constant expressions, `let` constants, enum cases, and dead
   branches on constant conditions. At level 2, `Int(x)` and `Int(exactly: x)`
   of a constant number fold too when the host declares `Int` a known library
   (`tkc_Options.knownlibs`), as library constants do.
5. **Code generation.** One pass over the AST with a linear register
   allocator. Emits fused compare-and-branch, numeric and array loops, `TOBJ`
   constructors, `BUILTIN` calls, and jump tables for dense `switch`.
6. **Writer.** Serializes to the format in [Bytecode file format](bytecode-format.md).

## Tooling analysis

The compiler's private error path carries a numeric catalog identity alongside
its byte origin, through fatal errors and parser recovery. Numeric identifiers
are lightweight private definitions; registry strings, rule configuration,
documentation and structured rendering are linked only into developer tools.
The public runtime/compiler headers, bytecode, runtime representations and
ordinary compilation behavior are unchanged.

The tools own one per-file analysis record around this front end. It retains
existing type/narrowing occurrences with proven, contract-based or unresolved
provenance and compact causal source references, reachability, references and
scopes. Checker and linter share termination primitives without changing their
diagnostic policies.
Files containing `typeof` retain a source-position index of those erased
expressions. The ordinary resolver binds each with its declaration or cast's
lexical environment, including condition and loop scopes, while suppressing
runtime captures. Value-dependent aliases retain an empty lexical statement.
Ordinary compilation builds neither the index nor these statements; the public
compiler API and executable bytecode are unchanged.
Aliases reach the tools through the existing annotation callback; the compiler
keeps no second alias list.
Reference and binding records carry type provenance directly. Narrowing and
terminating flow retain additional occurrences; expressions do not duplicate
the existing type graph in a second persistent array.

Session-owned traversal and type-function context replace mutable file-static
state. Operations stage changed analyses and module caches before publication,
track generations and dependency/configuration/definition revisions, account
all owned allocations, and meter traversal, type operations, dependencies and
type-function instructions. Exhaustion, cancellation, allocation failure and
invariants abort the operation without publishing partial source results.
See the [checker contract](../toolchain/check.md#diagnostic-and-analysis-contract)
for the analysis rules and calibrated resource limits.

Checker allocation headers for large buffers are stored separately from their
payloads. Page-sized AST and type buffers keep their allocation size instead of
crossing a host allocation boundary merely to hold bookkeeping. Both pieces
remain accounted and participate in staging and rollback.
Per-file type arenas start with small chunks and grow with use. Staging reserves
allocation metadata together, copies shared mutable state, and copies retained
file payloads only on their first write. Immutable parsed annotations stay shared.
Completed file types are copied for rollback only when analysis mutates them;
global maps and traversal state remain staged by the operation.

## Class layouts

A field template holds every stored property in the known inheritance chain,
with its literal default or nil. The constructor callable through a class value
starts with `TOBJ` using its first parameter as the metatable. This canonical
form lets the runtime retrieve the template when a subclass has a parent the
compiler cannot see, without another constant, table or closure at declaration
time. Public and escaping classes use the same representation as private ones.
`__fill` is emitted only for nonliteral defaults or an unseen parent; `__fields`
is emitted for a subscript or an unseen parent that may supply one. This also
covers a private subclass whose constructor has been eliminated.

The runtime shares the existing template for inheritance and preserves it when
the host exposes or replaces the type metatable ([Metatables](tables.md#metatables)).
The bytecode format and public C API do not add fields or operations for this
representation.

## Optimization

Optimization level 2 inlines small local functions; level 1, the default, never changes stack levels. A
parameter bound to a caller's local that is never assigned shares its
register, and so does a `let` of an inlined result that is such a local
(neither can change while the `let` is in scope). Later
optimizations (loop unrolling for constant ranges) operate on the same AST,
and are enabled only when the benchmark suite shows they help.
