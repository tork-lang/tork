# tork check

`tork check [paths...]` runs the type checker. Paths are chosen as for
`tork fmt`. Each file is parsed, resolved, checked and linted with its `.torkrc`
selection and effective severities; each error prints as
`error[Ennnn]: message`, followed by `  --> file:line:col` and the
source line with its span underlined ([human output](#human-output)). Syntax
and type errors use the same format. Warnings use `warn[Wnnnn]`. The command exits 0 for empty diagnostics,
1 for any enabled diagnostic and 2 for an operation or usage failure. The checker is a library in
`libtork/src/compiler/tools/` (`tkt_check.c`, through `tkt_tools.h`), so the
REPL's `:type expr` and the language server use the same code.

## Discovery and structured checks

Discovery starts at `tork --help`. The installed checker forms are:

```text
tork check [--json] [--effects=gradual|strict] [--] [paths...]
tork check --explain LOCATION [--json] [--effects=gradual|strict]
tork check --verify PATCH [--json] [--effects=gradual|strict] [--] [paths...]
tork check --stdio [--effects=gradual|strict]
tork check --help [--json]
tork check --schema [NAME]
```

`--effects gradual` and `--effects strict` are also accepted; gradual is the
default, and [strict](#effects) adds `E1164`. The choice is fixed for a
session and is part of its snapshots. Options may surround paths until
`--`; repeated options, unknown options and invalid combinations are usage
errors before configuration or source reads. Help permits only `--json`;
schema export permits only its optional selector; stdio permits only effects;
explain permits only `--json` and effects, with no paths or `--`; verify
permits paths, `--json`, effects and `--`.
No root JSON mode, version argument or protocol handshake is provided.

The invocation directory is the workspace root. Paths resolve from that
directory, are canonicalized and deduplicated (including overlapping folders),
and results sort by workspace-relative path. Paths outside it use relative
`../` components. Directories recursively select `.tork` files, skipping hidden
entries and revisited canonical directories. Explicit empty directories are
valid. Without paths, the existing package scope is `Package.tork`, `Sources/`,
`Tests/` and `Benchmarks/`; outside a package supply paths. This discovery does
not execute the manifest; reading the package's dependencies does
([Modules and globals](#modules-and-globals)). `-` is a literal path, not stdin source text.

Human, JSON and JSONL checking use the same completed results: selected files
and all required disk source dependencies, including clean files. Missing or
unreadable required inputs, malformed configuration, cancellation, exhausted
budgets and internal failures produce an operation error with no file results.
Unknown registered modules retain their gradual `Any` contract.
String imports without a file prefix (`./`, `../` or `@`) retain their
dynamic registered-module boundary, including `import "Math" as NativeMath`.
Unresolved effects produce one useful `unknown-effects` limitation per file,
optionally locating the first boundary; they add no diagnostic and invalidate
no fact. A boundary is a call to a dynamic (`Any`) callee, or an unresolved
effect while a narrowed field fact is live: a typed call through a local
function value (a parameter, capture or variable) without a resolved source
body, or a field store or read through a local whose metatable is unresolved.
Globals and module members keep their signature contracts. The surviving fact
is gradual, not a proof.

`--json` writes one UTF-8 `{ "type": "check.response", "data": ... }`
document. Completed `data` has `snapshot` and `files`; each file has `file`,
`diagnostics` and optional `limitations`. Diagnostics have `code`, effective
`severity`, unprefixed `message` and a zero-based UTF-16 `range` with exclusive
end. Related evidence uses `related: [{message, at: {file, range}}]`, whose
`message` is the evidence's [label](#human-output).
Failure `data` contains only `error: {reason, message}`. A limitation is
informational; any diagnostic makes a file fail. No status or parallel checked
list is returned.

`--stdio` reads sequential JSONL records, each terminated by a newline:

```jsonl
{"type":"check.request","data":{"files":["src/main.tork"]}}
{"type":"explain.request","data":{"snapshot":"<from check.response>","at":{"file":"src/main.tork","range":{"start":{"line":2,"character":11},"end":{"line":2,"character":16}}},"code":"E1001"}}
```

Check requests require at least one nonempty path; both request types reject unknown or duplicate
fields. Blank lines, invalid JSON/UTF-8, nonobjects, incomplete records, and
missing or unknown request types terminate with stderr and exit 2. Recognized
requests with invalid fields receive `check.response` with `invalid-request`
and leave the session usable (`explain.request` answers with `explain.response`). Requests may neither supply source buffers nor
take snapshots separately. Sources, configuration and disk definitions are
revalidated between checks using the retained generations and dependency
invalidation; the latest completed opaque process-local snapshot identity is
retained. Tokens do not survive process exit. SIGINT cancels through the host's
checker cancellation callback; no cancellation request is added. Normal EOF
exits 0 independently of earlier request findings or failures.

Structured stdout contains protocol documents only; stderr carries operational
errors. Complete output is prepared before publication; failed writes/flushes
are transport failures (exit 2), never clean results. Discovery also prepares
its full document before writing and creates no session, reads no project
configuration or sources, executes no Tork code and modifies no files.
JSONL input records are limited to 1 MiB; prepared output is limited to 64 MiB.
Exceeding a record limit is a framing failure; exceeding output preparation
is a `truncated` operation error. Analysis uses the resource budgets below.

`--help --json` returns CLI-only `help.response`, with usage, options,
commands, schemas, session rules, exit codes and valid request examples.
`--schema` exports raw offline Draft 2020-12 JSON Schema; exact selectors are
`check.request`, `check.response`, `explain.request`, `explain.response`,
`verify.request`, `verify.response`, `fix`, `help.response`. Focused exports include
all shared definitions. The tooling-owned contract drives help, examples,
argument/request validation and schemas. Compatibility is bound to the tool
release; clients tolerate unknown optional response fields while preserving
result/error exclusivity. Checker JSONL differs from REPL JSON and LSP/DAP
Content-Length framing.

## Explaining a location

`tork check --explain file:line:column` checks that file and its required
dependencies, then explains one location; `--json` writes the same answer as
one `explain.response` document. Line and column are one-based, the column in
UTF-16 code units; the last two `:`-separated numbers are the coordinates, so
paths may contain colons. Zero, negative or malformed coordinates are usage
errors. In a `--stdio` session, `explain.request` names the `snapshot` of the
latest completed check, a location `at: {file, range}` with a zero-based
UTF-16 range, and optionally a diagnostic `code`. The file must belong to that
check's sources; a different or older snapshot, or a source or configuration
input that changed since that check, is a `stale-snapshot` error. A file
outside the snapshot or coordinates outside the source are `invalid-location`.
Explain changes no files and leaves the session's retained analysis and
snapshot unchanged. It exits 0 when it returns an explanation and 2 otherwise.

The location selects the smallest expression whose source extent contains the
start of the range (of equal extents, the innermost). Diagnostics of the selected file whose range overlaps the
selection, filtered by `code` when given, are explained: their subject is the
value the rule examined (the operand of `#` for "unwrap it before '#'", the
value for a mismatch). Without such a diagnostic, the subject is the selected
expression; a function's declared name, or the callee of a resolved call,
also explains its effects. The answer is recomputed on demand from current
analysis: ordinary checks keep no explanation records.

`data` holds `snapshot` and only the fields that apply:

| Field | Meaning |
|---|---|
| `inferred` | The subject's type at that point, as Tork spells it (the same type hover shows for a name) |
| `expected` | The contextual type a mismatch was checked against |
| `facts` | Causal checker evidence, each `{message, at?}`: the initializer that gave a binding its type, a narrowing and the condition, call or store that established it, the known write that invalidated a fact, a dictionary-presence store, or "no writes" for a checked body |
| `assumptions` | Trusted contracts the answer depends on: annotations, signatures, definition files |
| `choices` | Explanatory repair alternatives for a selected `E1001` or `E1002`; prose, never edits, and not a decision about intended behavior |
| `writes` | Known writes of an explained function, in the notation below |
| `limitations` | `unknown-effects` boundaries that make a fact gradual, each with optional `at` |
| `fixes` | Complete alternative edits, each a `fix` block (below); never applied |

Facts state what the analysis established; they are not execution traces, and
a conservative abstract path is not claimed to be feasible. Missing evidence
is omitted, never invented: an unresolved callee gives a limitation and no
`writes`, rather than an empty list that would claim purity. Detail is
bounded; an explanation that cannot fit is a `truncated` operation error.
Explain lists no references: editor navigation keeps that role.

A write path starts at `parameter[i]` (zero-based, not counting the
receiver), `self`, `capture(name)` or `module(name)`, followed by `.field`,
`["key"]` for a literal key, or `[*]` for a computed key or an unbounded
recursive tail: `parameter[0].timeout`, `self.items[*]`. Rebinding a parameter
or local is not a write.

Human output follows the same fields: the subject and its type, then
`Finding:` for an explained diagnostic, `Why:` facts, `Assumes:`, `Writes:`,
`Analysis boundary:` limitations and `Possible repairs:`, with one-based
UTF-16 locations:

```text
src/names.tork:3:13: name has type String?.
Finding: error[E1001]: 'String?' may be nil: unwrap it before '#'
Why: names[id] may return nil for a missing key (src/names.tork:2:16).
Assumes: names satisfies its declared type [String: String].
Possible repairs: Provide a default for nil, for example with ??. Make the receiving declaration or result optional. Unwrap it with if let or guard let and handle nil explicitly, for example by raising an error.
No files changed.
```

A `fix` is `{"type": "fix", "data": {title, behavior, decision, cost, edits}}`.
`behavior` is `changes`, `preserves` or `unknown`; `decision` states the
intent the fix assumes and `cost` any known runtime work; `edits` use the
`verify.request` edit shape against the response's snapshot and can be sent
unchanged to verify. Fixes in one response are alternatives. The only fix
offered is for `E1001` on a `String?`, `Double?`, `Int?` or `Bool?` value:
wrap the value as `(value ?? "")`, `(value ?? 0)`, `(value ?? 0i)` or
`(value ?? false)`. It changes behavior for nil and is offered only after an
in-memory check of the edited file shows that this finding is gone and no new
error appears. Human output shows it as `Possible change:`, `Edit:`,
`Condition:` and `Cost:` lines. The language server offers the same proven
fix as a [quick fix](lsp.md) on an `E1001` diagnostic, and answers its
`tork/explain` request with the same `data` for an open document, unsaved
text included.

Lint findings have no checker evidence: with their code, explain describes
the selected expression and says that no checker finding overlaps it. A file
with a syntax error explains only that its analysis stopped.

Operation errors use `explain.response` with only `error`, with the check
reasons above plus `invalid-location` and `stale-snapshot`; verify adds
`invalid-edits`.

## Verifying edits

`tork check --verify PATCH [paths...]` checks the paths (or the package scope)
and the patch's target files as a fresh baseline, then checks the candidate
with the patch applied in memory. In a `--stdio` session, `verify.request`
names the latest completed check's `snapshot` and `edits`, each
`{file, range, text}` with a zero-based UTF-16 range in that snapshot's
source. Session edits may only target files among that check's sources; the
whole request is rejected with `invalid-edits` for an edit outside the
invocation directory (after resolving symbolic links), a file outside the
snapshot, an out-of-source range, or overlapping or duplicate ranges in one
file. A different or older snapshot, or an input that changed since that
check, is `stale-snapshot`; edits are never relocated.

The patch is a unified diff of existing files: `---`/`+++` headers (an
`a/`/`b/` prefix is removed), `@@ -l,n +l,n @@` hunks with context, removed and
added lines, and the `\ No newline at end of file` marker. Context and removed
lines must match the baseline exactly at the stated lines; there is no fuzz.
Creating, deleting, renaming, mode changes, binary patches, overlapping hunks
and repeated targets are `invalid-edits`. An unreadable patch is
`unavailable-input`. The patch file is only read.

The candidate rechecks the edited files and the files of the analyzed scope
that import them (directly or through others); other files of the workspace
are not searched for importers. The result is a `verify.response` with the
base `snapshot` and candidate `files` in the shape of `check.response`:
empty `diagnostics` means that candidate file passed checking. The candidate
is discarded: no file is written, no code runs, no test or build hook runs,
and the session's analysis and snapshot are unchanged. Exit codes match
check: 0 for empty diagnostics, 1 for any, 2 for an operation failure. Passing
checks are not behavioral or performance equivalence. Human output:

```text
Checked proposed edits without changing files.
Checked 1 file: 0 errors, 0 warnings.
Application behavior, runtime performance and tests were not evaluated.
```

Applying edits is left to the editor or client; there is no apply operation.

### Repair workflow

Check the relevant source scope, explain the reported location, choose the
intended behavior, then verify the candidate edits. After applying the edits,
run the relevant tests and performance checks separately. For example, if a
missing dictionary entry must produce zero without modifying the dictionary,
`#(names[id] ?? "")` satisfies that requirement. Inserting an empty entry changes
the dictionary, and casting to `Any` can hide a diagnostic while preserving the
runtime failure. An empty diagnostic list proves neither repair correct.

Evaluation tools can record task and candidate identities, model versions,
independent test results, unrelated edits, query counts, check cycles and payload
size outside the checker protocol. Useful measures include false positives,
explanation accuracy, repair correctness, latency and peak memory, using real
bug cases and valid dynamic counterexamples. These complement deterministic
checker tests and the repository's performance gates.

## Human output

A human diagnostic is its title, its location and its source:

```swift
class Link { var socket: String? = nil }
func use(_ value: String) {}
func close(_ b: Link) {
    b.socket = nil
    print(b)
    use(b.socket)
}
```

```text
error[E1001]: argument 1 may be nil, where 'String' is expected
  --> links.tork:6:9
  |
4 |     b.socket = nil
  |     - changed here
5 |     print(b)
6 |     use(b.socket)
  |         ^
```

- The title is `error[Ennnn]: message` or `warn[Wnnnn]: message`, and
  `  --> file:line:col` locates the primary span: one-based, the column in
  UTF-16 code units.
- Each source line shown starts with its line number, right-aligned to the
  widest number in the block, and ` | `. A blank `|` line separates the
  location from the code. Tabs are expanded, and wide characters count as two
  cells, so underlines stay aligned.
- The primary span is underlined with `^`. A diagnostic's related evidence,
  when it is in the same file, is underlined with `-` and followed by its
  label:
  - `changed here`: the write that made a narrowed value nil or changed its
    type;
  - `declared here`: the declaration of the name the diagnostic is about;
  - `the value comes from here`: where the value got its type;
  - `first covered here`: the earlier `switch` case of a duplicate case.

  The same labels are the `message` of JSON `related` entries and of the
  language server's `relatedInformation`.
- The lines shown are those holding a span. Between two of them, the lines in
  between are printed when there are at most 2, and otherwise one `...` line.
  No other context lines are printed.
- When both spans are on one line, they share its underline row. The label
  follows its `-` when that is the rightmost mark; otherwise it is printed
  below the `-`, after a `|` line.
- A span covering several lines is underlined to the end of its first line.
  Related evidence in another file is not shown in human output (JSON keeps
  it).
- A blank line ends each diagnostic, and a summary line ends the output.
- When standard output is a terminal and `NO_COLOR` is unset or empty, the
  output is colored: the severity, its code and the `^` underline in bold red
  for an error and bold yellow for a warning; the message in bold; the
  location arrow, the gutter, the `-` underline and its label in bold blue.
  Piped output, the language server and JSON are never colored.

## Diagnostic and analysis contract

Function declarations and callable annotations retain erased `throws`
metadata alongside `async`, including generic substitution and imported
signatures. Callable annotations use `(Parameters) [async] [throws] -> Result`.
It drives the [effect checks](#effects) for known callables; it does not
describe mutation or prove that a signature-only host function is pure. It is tooling information, absent from runtime prototypes and bytecode.

The checker retains direct function-body facts separately from callable types,
keyed by resolved declaration and file generation. These records preserve
source locations for assignments, returned expressions, calls, suspension and
throws. An access path starts at a resolved parameter, receiver, capture,
module binding or local, followed by fields or literal keys; a computed key
is a wildcard. Rebinding a local or parameter is recorded separately from a
store through it. Nested function bodies belong to their own records:
constructing a closure does not execute its body.

Direct records are collected within existing work and allocation budgets and
share file rollback and eviction. Direct records alone do not prove purity.
Composed summaries also retain definite-write facts when structured control
flow establishes that a write occurs on every normal return, including
fallthrough. Exceptional exits are excluded; handlers are checked separately.
These facts describe a write having occurred, not its final value or definite
initialization. Loops and unresolved execution do not manufacture guarantees.

Resolved lexical calls are composed in checker-owned strongly connected
components using a monotone worklist. Writes keep their originating source
record through transitive calls. Recursive path growth is restricted to the
component's source-observed prefixes, followed by a wildcard tail when further
growth cannot be represented. Traversal, composition and temporary graph
storage use the existing resource budgets; exhaustion fails the operation.
Unresolved calls and dispatch remain explicit unknown effects. Catch-all
protection masks propagated throwing, but not writes or suspension.

Return summaries distinguish a forwarded input, a literal value, a fresh outer
object and an unresolved result. A relationship is retained only when normal
fallthrough is excluded and every represented normal return agrees. Known
forwarding calls participate in the same recursive worklist. Field-path
relationships whose dispatch or intervening mutation is unresolved remain
unresolved evidence; they are not alias proofs. Direct returns of resolved,
non-optional stored object paths can establish an alias, including forwarding
calls. Callers retain the evaluated input object's identity and the returned
path after call effects. Saved field values with intervening mutation remain
unresolved. Freshness describes the outer
returned object, not the objects reachable through its fields. These records
do not infer predicates, protected-result correlations or dictionary presence.

Resolved lexical calls apply known writes through ordinary arguments after
their arguments are checked. Narrowing uses the same access paths for stored
fields and literal keys, including nested paths. A disjoint write preserves
the fact; a possibly overlapping write, including replacement of a parent,
restores the declared type. Dynamic-key writes overlap every key at that
level. A dynamic-key read does not establish a reusable fact. A subsequent
unsafe use retains its existing diagnostic code and names the originating
write as related evidence. Local initializers, assignments and explicit return
values retain each evaluated value's write evidence independently, including
when later expressions or assignment targets are evaluated. Mutation facts follow continuing branches
independently of the narrowing stack. Merely checking a nested function body
does not apply that body's mutations to its enclosing function. Unresolved
dispatch and effects do not create speculative mutation warnings. Direct local
aliases and proven whole-input return aliases share an object
identity at the point their values are evaluated. Rebinding a local replaces
its binding without mutating the old object. Assignments snapshot right-hand
values before updating targets. Branch joins retain an alias only when all
continuing paths agree; ambiguous relationships remain unresolved. Precise stored
subobject aliases retain the old object when a parent field is replaced. Reads
of the same stored object retain a shared identity across intervening disjoint
writes; replacement of that object starts a new identity. Reuse requires a
shared continuing mutation history. Source summaries snapshot saved stored-subobject references before subsequent
writes. Resolved calls outside recursive components compose both the snapshot
and the nested order of writes, preserving saved objects through wrappers and
parent replacement. These generation-owned timelines use the existing work
and allocation budgets. Recursive timelines without a unique saved object
remain unresolved limitations. Nested saved environments retain each parent
read; known immediate callbacks use the same ordered events.
Known argument and receiver aliases retain saved stored-object snapshots when
composing calls. Direct flow applies writes to the evaluated argument object,
including when a later argument replaces its original parent field.
A final call argument with exactly one known result retains its value identity.
Writes through direct or saved whole-input return aliases also compose across
resolved function summaries. A known argument prefix remains usable when the
remaining result pack is unresolved; no identities are invented for that pack.
Resolved lexical calls also apply captured-reference writes. Captured values
are snapshotted at invocation before may-writes are applied. Immutable captured
stored-object aliases retain their saved-reference identity when direct calls
and known immediate callbacks compose into a containing summary. Known
immediate callback invocations retain their position among the callee’s writes,
including through nonrecursive wrappers. Their stored-path arguments retain the source read point, including saved
local aliases and reads preceding later argument effects. A read after parent
replacement refers to the new object; an earlier read retains the old object.
Recursive callback ordering without a finite unique environment remains
unresolved. A captured binding write updates or invalidates that binding in
effect order without mutating its former object; parameter
rebinding is not exported as an object write. Transitive captures are trusted
only where their source binding is visible in the lexical ancestry. General result packs remain unresolved; only resolved source relationships
invalidate facts.

Resolved source instance methods use the same argument-path summaries as
lexical calls, with the evaluated receiver mapped to the `self` parameter.
Receiver writes retain their source location, preserve disjoint field facts
and compose through callers. Receiver identity is captured before evaluating
explicit arguments. Method discovery uses declared receiver types, stored field paths, local
constructor results and declared single-result call types. Known callable
objects route `callAsFunction` through the same receiver mapping, falling back
to a resolved source `__call` declaration when no `callAsFunction` member is
present. The implicit object is the first argument of either form. Ambiguous
local type changes and dispatch without a resolved source body remain unknown.
Known source effects still apply through an ordinary gradual callable type,
without introducing argument-compatibility diagnostics for that gradual call.

Source-defined arithmetic, unary minus, length and concatenation operators
participate in summary composition and
mutation invalidation. Operand identities are saved in evaluation order and
mapped to the selected operator's parameters. The same declaration selection
serves ordinary type checking and summaries. Unknown operand dispatch retains
unknown effects instead of inventing a mutation warning. Compound arithmetic
and concatenation assignments apply the selected operator's effects before
recording replacement of the target. The target value is evaluated before
the right-hand side; rebinding the target does not itself mutate old aliases.
A proven whole-input operator result preserves that input's identity when
assigned back to a local target.

Comparison effects require both operands to resolve to the same source
metamethod declaration. Greater-than comparisons reverse parameter mapping;
less-than-or-equal falls back to reversed `__lt` when no shared `__le` exists.
Equality on a proven identical object does not invoke `__eq`. Unknown or
mismatched comparison dispatch does not establish a source write contract.

Direct calls, local function aliases and known immediate callbacks through
immutable source imports use the exported declaration's
identity and owning file when composing summaries. Public source functions are
resolved from declaration-backed immutable module fields; mutable module
members and signature-only host definitions remain unknown. Existing import
dependencies govern replacement and invalidation of these cross-file edges.

Resolved static source methods use their owning declaration without an implicit
receiver argument. Type-object identity follows resolved type bindings, simple
local aliases and source-import fields; a shadowing value does not inherit a
same-spelled class's effects. Explicit `super` calls resolve the parent's
source member and retain the resolver's existing explicit `self` argument.

Resolved source initializers, including inherited initializers, contribute
writes through explicit constructor arguments and captures. Their implicit
fresh `self` occupies a separate summary argument slot, so initializing the new
object does not alias an input object. Construction does not inherit an
initializer's returned-input alias as the identity of the constructed object.
Unresolved property-initializer dispatch remains gradual.

Summary writes retain the collecting effect's evaluation order. Applying direct
writes respects that order, including parent replacement before a subsequent
child mutation. Composed writes retain their caller's call-site order; captured
binding replacement and unresolved intra-call ordering remain conservative.

Aliases read from resolved stored object fields retain their parent path and
creation state. While that path still identifies the same object, narrowing
and mutations through either spelling share a path. Replacing the parent field
detaches an existing alias from the replacement instead of redirecting it.
Unknown subscripts and dynamic-key object identities remain unresolved.

Resolved source subscript getters contribute read effects through the same
receiver/key argument mapping. Getters may run for dynamic keys and missing
members; known non-nil stored members and resolved methods bypass the getter.
A plain assignment evaluates its receiver and key without reading the target;
a compound assignment also performs the target read. Source setters map the receiver, key and assigned value into the same
effect machinery. Declared stored-property writes bypass setters even when
the property is nil. Getter and setter edges remain separate for compound
targets. After `setMetatable(t, mt)` with a metatable that is not a source
type, field stores through that local are unresolved dispatch: they record no
proven write or originating-write evidence. Narrowing stays gradual.

Resolved source `makeIterator` factories and directly supplied iterator functions
contribute effects before the loop body, including captured writes. Numeric
ranges have no implicit user call. Factory-returned source iterator bodies also contribute may-effects when their
returned declaration is resolved. Immutable captured factory parameters and
returned state parameters map back to the factory's actual receiver. Unresolved
local environments and evolving control values remain gradual limitations;
resolving the factory alone does not prove the entire iteration pure.

Task contracts are recognized through resolved immutable standard-definition
bindings. `Task` and `Task.delay` queue callback bodies; summaries
retain their deferred invocation arguments and source-body dependencies without
applying their writes at the scheduling call. `Task.spawn` can run its body
until suspension and is recorded as both immediate and deferred; precise
direct stored writes before the first possible suspension contribute immediate
spawn effects. Calls and unresolved dispatch bound this initial prefix;
the initial prefixes of resolved callees compose, while effects after calls
remain unresolved as immediate prefixes. `Task.await`, `Task.sleep` and `Task.yield`
record suspension, and awaiting a handle can propagate its stored error.
Returned-task discovery and spawn non-suspension proofs are cached with their
owning declaration generation. Reuse keeps the existing source-body/import
dependencies; failed analysis rolls back cached metadata with the file snapshot.
A file whose summaries were solved while analyzing a caller also records its
completed summary boundary, avoiding repeated scans of that solved list.

A locally tracked task handle retains its resolved body dependency across simple
aliases. Source factories with an unambiguous returned queued-task expression
also retain that relationship, including immutable local handles returned by
name. Immutable factory inputs map the task's arguments and captures into the
caller. Factories that may already complete their handle, and other local
environments, remain unresolved. Awaiting one or more such handles applies each body's known may-writes at the wait,
not at creation; stable task arguments and visible captures retain their source
mapping. Ambiguous handles and rebound argument identities remain unresolved.
Shadowed names and signature-only host functions do not acquire these
contracts. Known tasks queued earlier in the same source body contribute
may-writes at a subsequent possible suspension. A definitely completed handle
is excluded from later suspension effects. A spawned source body consisting
only of resolved ordinary writes, bindings, exits and fixed source callees
without suspension is already completed when
`spawn` returns; later waits do not execute that body again. Conditional completion and tasks
scheduled through unresolved boundaries remain unknown, rather than proving
purity. Returned-handle and general cross-task relationships remain unfinished.

Callback invocation records retain the callback path, argument paths, timing
and source context. Wrapper calls compose these records using the same bounded
path vocabulary as writes. At a resolved lexical call, known immediate callback
bodies contribute their ordinary argument/capture writes. Merely passing or
returning a closure does not execute it. Unresolved callback identities or
argument relationships remain limitations. Known callback bodies participate
in recursive composition as dependencies, with their effects applied only for
known invocations. Catch-all protection masks throwing while retaining writes
and suspension. Complete higher-order callback environments, callback return
relationships and complete task-handle effect integration remain unfinished.

Diagnostic identities are the explicit allocations in the
[catalog](diagnostics.md). Identity originates at
the lexer, parser, resolver or checking rule, survives recovery, imports and
caching, and is independent of message wording and effective severity. Reserved
rules are inactive; retired allocations are never reused. Ordinary compilation
keeps its public API and error-buffer format.

The private tooling model carries the code, effective severity, UTF-8 byte
range `[start, end)`, message and optional related evidence, with its kind. A range
covers the token at the origin; an end-of-file finding has an empty range.
Human line/column coordinates are one-based, and columns count UTF-16 code
units, as in JSON ranges, explain locations and editors. Human output
uses only the effective severity, canonical code and message; it never repeats
`TypeError`, `SyntaxError` or a lint rule name. The registry retains `TypeError` / `SyntaxError` context for errors and rule
names for warnings. Structured findings carry the same `code` and unprefixed
`message`, without parallel rule/name/kind fields. Related evidence
retains its file generation and range. An internal structured visitor reads the
same records through the interfaces above.
Imported syntax findings are forwarded after the whole analysis commits, in
parse order. Cached file records keep their original codes and spans. Semantic
reporting includes the required source dependency closure; import traversal does not
enable an additional set of checks or warnings.

Each file analysis owns its parsed source, type and narrowing occurrences,
reachability, references and scopes. Occurrences distinguish facts established
by analysis, facts supplied by annotations/definitions, and unresolved dynamic
boundaries. Primitive types carry no mutable provenance. These records support
existing hover and lint consumers; standalone lint only parses and resolves.
Type occurrences reuse the existing reference and binding records. Additional
retained facts describe narrowing and terminating flow; other expression facts
are reconstructed from the parsed source when needed.
Checker and lint termination policies remain distinct where they already differ.

Source findings may accompany recovered syntax and incomplete semantic facts.
A fatal front-end error stops semantic analysis for that file. Allocation
failure, cancellation, exhausted analysis resources and compiler invariants are
operation errors, separate from source diagnostics. An unsuccessful operation
publishes no pending findings or partially updated module state. A previous
completed analysis remains available until a replacement succeeds.

Sessions track file generations and dependency, configuration and definition
revisions internally. Replacements invalidate affected dependents, including
cycles, through a bounded worklist. Configuration or definition changes require
fresh affected analysis, including summaries consumed by a newly requested file; eviction reconstructs from the host's current inputs.
Completed checks expose only an opaque process-local snapshot token. Retained versions live only while referenced.
The ordinary import closure permits direct reclamation of replaced file regions.
REPL entries and retained cross-generation evidence use conservative retention.
User analyses that extend or write a shared type require reconstruction of the
whole context on replacement, so mutations of a cached type cannot survive an edit.

All checker-owned memory, including source, front-end allocations, diagnostics
and type-function state, is accounted. Work includes AST visits, type relations,
substitutions and dependency edges; type-function execution has a separate
runtime instruction meter. Cancellation is checked at bounded checkpoints.
Invalidation charges visited files as well as import edges. A full-context
replacement marks every file directly and skips redundant dependency discovery.
Default resource limits use eight times the largest measured peak across the
checker corpus, official workloads and stress fixtures:

| Resource | Largest measured peak | Default (8×) |
|---|---:|---:|
| Accounted memory (bytes) | 69,553,862 | 556,430,896 |
| AST/token work | 723,391 | 5,787,128 |
| Type relations/conversions/substitutions | 47,100 | 376,800 |
| Dependency/retention traversal | 5,938 | 47,504 |
| Type-function instructions | 40,010 | 320,080 |

The constants are defined in
[`tkt_session.c`](../../libtork/src/compiler/tools/tkt_session.c).
The front end's
existing nesting ceiling also guards recursive type inference and import loading; reaching it is
an operation failure, never an assumed successful proof. No runtime opcode or public embedding API is added.

Generic substitution retains productive recursive alias edges, including a
recursive callback record passed beside an unrelated inferred type parameter.
It preserves the record's constraints and the inferred result instead of
expanding a cycle on the C stack. Substitution traversal uses the same work,
cancellation and nesting bounds as other type operations.

## Modules and globals

- `import "path" as Name` checks that file once (with the rules of `tork
  run`: relative to the importing file, `@alias` from `.torkrc`), and `Name`
  has the type of its exports: the `public` declarations, or the type of the
  value it returns. A cycle gives the cyclic importer `Any`.
- `import Name` of a battery gives the battery's module type: the native
  parts from its `types.tork` and the fields its `.tork` code adds.
- `import Name` of a host module gives its module type the same way, from
  the files that the `types:` of the file's package, or of one of its
  dependencies, lists for `Name` ([Types of host modules](packages.md#types-of-host-modules)).
  A file's package is the nearest folder above it with a `Package.tork`;
  its manifest runs, in its sandbox, to give its dependencies and theirs.
  A module is found only through the file's own package: another package's
  module is not seen because it was checked earlier. Any other registered
  module is `Any`.
- `import Namespace.Module` of a namespace's module gives that module's type,
  and `Module.Type` names its types; `import Namespace` gives a table of its
  modules ([Sub-modules](../language/modules.md#sub-modules)).
- `import Module.Member` checks uses as accesses to that module member; a
  selected type may also be used in annotations. The imported name remains the
  source declaration for editor navigation and unused-import diagnostics.
- `require(...)` is `Any`.
- The standard library and the globals `require` and `loadString` are typed
  by `toolchain/check/types.tork`. A global named in `.torkrc` `globals`, and
  any other global, is `Any`.
- **Environments.** A file can have an environment: a registered module
  whose members are also globals of that file, and of no other. The checker's
  host names it per file (`tkt_CheckHost.environment`); its declarations come
  from the module's definition file, as for `import Name`. In any other file
  the same name is an unknown global: `Any` to the checker, and
  `UnknownGlobal` to the linter unless its host's `known` accepts it there
  ([tork lint](lint.md)). The `tork`
  command gives the files where the linter knows Testing's environment
  ([tork lint](lint.md)) the `Testing` module as theirs. An embedder gives its
  own files theirs: an engine whose scripts each run with an `object` names
  an environment declaring it, so `object` is typed in those scripts and, in a
  shared module, reported as an unknown global by the linter.

Module interface types belong to the module's source generation, not to the
first file that imports it. Rechecking a module invalidates its interface
cache with its other types; unaffected importers keep their module's interface
when another importer is edited. Repeated edits retain current diagnostics
without retaining retired interfaces.

## The gradual rules

- Indexing an ordinary dictionary `[K: V]` gives `V?`, flattening existing
  optionality. Non-nil stores still require `V`; nil deletes an entry. Bind a
  read to a local to narrow it with optional binding or coalescing. Array
  indexing and declared fields keep their existing types; custom subscripts
  keep their own contracts. Repeated dictionary reads do not prove key presence.
- A string literal key that names a declared field or member is read and
  written as `.name` is (other keys go to a subscript, as at runtime):
  `t["x"]` has the field's type, and writing a `let` field through it is the
  same error as `t.x = v`.
- An unannotated parameter is `Any`. A closure passed where a function type is
  expected (an argument, an annotated binding, a field of an annotated shape)
  takes its unannotated parameter types and its result type from that type.
- An unannotated function result is `Any`, apart from such closures.
- `let x = e` has the type of `e`, with literal types widened (`"idle"` is
  `String`, `1` is `Double`, `1i` is `Int`); an annotation keeps them
  (`let s: "idle" | "run" = "idle"`). An unannotated `var` is `Any`. A stored
  property is typed by its annotation, else by its default as for `let`, else
  `Any`.
- A table literal checked against a type takes each field's expected type from
  it, also through an intersection of table types: passed where
  `Box & { bounds: ("rect" | "ellipse")? }` is expected, `[bounds: "ellipse"]`
  keeps its literal type.
- A table literal is open: `[x: 1]` is `{ x: Double }`, reading a field it does
  not have gives `Any`, and assigning one adds it. `[1, 2]` is `[Double]`; `[]`
  and `[:]` are open and empty. A class instance, an enum value and a
  table typed by an annotation are sealed: a field that is not declared is an
  error.
- `Any` is compatible with every type in both directions. `Unknown` accepts
  every value but must be narrowed before use. `Never` is the type of a call
  to a function declared `-> Never` (and of `error` and `throw`), and of an
  expression in a branch that cannot run.
- Narrowing applies to locals and parameters: `if let` / `guard let` / `while
  let`, `x != nil` and `x == nil`, truthiness, `x is T`, `type(of: x) == "..."`
  and `typeName(of: x) == "..."`, `&&`, `||`, `!`, `??`, `!`, and, after an `if` or
  `guard` whose branch always exits (`return`, `throw`, `break`, `continue`,
  `error(...)`), the opposite condition for the rest of the block. A
  narrowed name widens again when it is assigned.
- Correlated and inferred facts narrow too; they add no diagnostic and no
  runtime work, and each fact ends where its evidence does:
  - **Protected calls.** After `let (ok, value) = pcall(f, ...)` (or
    `xpcall(f, handler, ...)`) with a known synchronous, non-generic `f`, a true
    `ok` gives each result its position in `f`'s results (`nil` past them). The
    failure value stays `Any`. Reassignable `ok` or results, unknown or gradual
    callees and results past a variadic tail stay uncorrelated. An immutable
    copy `let ok2 = ok` carries the relationship.
  - **Tagged tables.** `x.f == "lit"` (or `true`/`false`), where `x` is a union
    of table shapes whose `f` has literal types, keeps only the members whose
    `f` can equal the literal; `!=` and the false branch keep the others.
    Writing `x` or `x.f` ends the fact.
  - **Predicate helpers.** A call to a resolved source function whose body is
    exactly `return condition` over its parameters, with a narrowing condition
    from this list and no writes, calls, rebound parameters or unresolved
    effects, narrows the caller's stable argument paths both ways. Names are
    never trusted; any other body, such as one that always returns `true`,
    proves nothing.
  - **Dictionary presence.** For a local initialized by a dictionary literal,
    never rebound or captured, and used only as the receiver of its own reads
    and writes (`d[k]`, `d.f`, `#d`, `== nil`, `for ... in d`), the literal's
    string keys and later stores of non-nil values at string-literal keys are
    proven present, so those reads are not optional. Values must have a
    non-optional type. Deleting the key, a dynamic-key write, or any other use
    of the local (an argument, an alias, a table element, a result, a method
    call or a metatable) makes the proof unavailable. Unknown keys stay
    optional.
  - **Closures.** A closure passed directly to a resolved function that only
    invokes it immediately keeps the caller's facts about captured `var`s that
    no nested function rebinds. Deferred, escaping and unresolved callbacks
    see the declared type. Observing a captured variable's later value is never
    a warning.
- A generic function's type parameters are inferred at each call from the
  arguments, left to right; inside its body they are opaque, and a constraint
  `<T: P>` gives `T` the members of `P`. `each T` takes the rest of the
  arguments or results.
- Subtyping is structural for shapes and functions, nominal for
  classes and enums (a class is a subtype of its parents and of the protocols
  it conforms to), and by members for protocols. Unions and intersections
  are ordered as sets: `A` is a subtype of `A | B`, and `A & B` of `A`; a function
  intersection is an overload, and a call picks the first one that fits.

## What is reported

| Error | Example |
|---|---|
| a value of the wrong type passed, assigned, returned or stored | `let n: Double = "a"` |
| a missing or extra argument, or a wrong label, when the callee's type is known | `clamp(1, lo: 0)` |
| `E1023` / `E1025`: a label that matches no parameter of a known callee, where the parameter it would take has no label or another one ([Argument labels](../language/functions.md#argument-labels)); at run time it counts as no label | `Text("a", colour: 1)` |
| `E1171`: labeled arguments out of their parameters' order, in a call of a function that takes its arguments in order; a function that binds by label takes them in any order ([Argument labels](../language/functions.md#argument-labels)) | `clamp(1, max: 2, min: 0)` |
| `E1172`: a parameter left out before a later argument that has no default value (`= nil` in a function type); only a default lets the function bind by label. Labeled arguments are checked against the parameters their labels name, also through a value of a labeled function type; through a value whose type has no labels (a function read from a table literal), a labeled argument's place is unknown and its type is not checked | `clamp(1, max: 2)` |
| a value of a function type with `= nil` assigned a function that cannot leave that parameter out | `let f: (String, b: Double? = nil) -> () = g` |
| `E1173`: a group of labeled parameters used other than pasted into a function type's parameters, or `...` before a name that is not a group | `let f: Frame = g` |
| `E1174`: a label twice in one function type's parameters, as pasted groups can make it | `(...Frame, width: Double?) -> ()` |
| a field or method a sealed type does not have | `v.lenght()` |
| a value that may be nil used without unwrapping (`.`, call, index, arithmetic, an argument whose parameter is not optional) | `s.firstRange(of: "x") + 1` |
| an `Unknown` used before narrowing | |
| a call of a value that is not a function | `"f"()` |
| arithmetic, comparison, concatenation or `#` on a type that does not support it, including an `Int` mixed with a `Double`, or `^` or `..` with an `Int` (two `Int`s support `+ - * / ~/ %`, unary `-` and `< <= > >=`) | `true + 1`, `5i + 1` |
| assignment to a `let` property or a `let` field of a shape outside its type's `init` | `p.x = 1` |
| in an async context, a call of an `async` function without `await` (`E1005`) | `let y = load("b")` in a `Task` |
| `E1160`: a call of a known `async` function from a function that is not `async`, or from top-level code ([effects](#effects)) | `load("b")` in a plain `func` |
| `E1006`: a call of a known `throws` function without `try` | `parse(s)` |
| `E1163`: a `throw`, or a `try` call of a known `throws` function, that leaves a `func` not declared `throws` without a `catch` that takes every error | `func f() { throw "x" }` |
| `E1161` / `E1162`: an `async` / `throws` function value passed or assigned where the function type is not `async` / `throws` | `let g: () -> () = asyncFn` |
| `E1168`: a write to a read-only `let` table ([Constant tables](../language/variables.md#constant-tables)): a store, compound assignment, `func t.name` or method that changes a table, on a `let` table literal, a literal nested in one, or a `let` property's literal; for a module-level `let`, only from inside a function. It names the declaration (`declared here`) and carries a safe fix that declares it `var` | `let xs = [1]` then `xs.append(2)` |
| `E1167`: a private member used outside the file that declares it ([Private members](../language/types.md#private-members)) | `c.count` |
| `E1166`: a labeled call of a type value through a variable, whose label the compiler cannot turn into the static member ([Labeled initializers](../language/functions.md#labeled-initializers)) | `let f = Int; f(exactly: 3.5)` |
| a declared `static func` called through a value (`Module.T.f(x)`, a method call that passes the type first, [Method calls and plain calls](../language/types.md#method-calls-and-plain-calls)) | |
| a class member that redefines a parent method without `override`, or `override` with nothing to override | |
| a type that declares a protocol and lacks one of its requirements | |
| a type name that does not exist, or the wrong number of type arguments | `let x: Strng` |
| a cast `e as T` where neither type is a subtype of the other | `1 as String` |
| `E1004`: a `var` with a nonoptional type annotation and no value, read (or captured by a closure) where some path reaches the read without assigning it ([definite initialization](#definite-initialization)) | `var a: Double` then `print(a)` |

## Effects

`async` and `throws` on declarations and function types are checked for known
callables; nothing is added at run time, and `try` and `await` still compile to
nothing:

- A call of a function declared `async` (or of an `async` function type)
  suspends. In an `async` function, an `async` closure or a `Task` body it needs
  `await` (`E1005`). In a `func` that is not `async`, or in top-level code, it is
  an error (`E1160`): at run time it fails outside a task. Closures that are not
  `async` are not checked: whether they run in a task is not known.
- A call of a known `throws` function needs `try` (`E1006`); `try` covers every
  call in its operand, as in Swift, and `try?` also handles the error.
- In a `func` not declared `throws`, a `throw` or a `try` call of a known
  `throws` function must be inside `do` with a `catch` that takes every error
  (a bare `catch`, or `catch let e` without `as`), or under `try?`; otherwise it
  is `E1163`. A `catch let e as T` alone does not take every error. A missing
  `try` is reported once, as `E1006`. Top-level code and closures may let
  errors out: the caller or host receives them. `error(...)` and errors from
  calls whose effects are unknown are not counted.
- A function value with `async` (or `throws`) passed or assigned where the
  expected function type has no `async` (or `throws`) is `E1161` (or
  `E1162`); the other direction is allowed. `Function`, `Any` and
  unannotated parameters accept any function.
- `pcall`, `xpcall`, `Task`, `Task.spawn` and the other library functions take
  `Function`, so their callbacks keep their own effects; awaiting a task handle
  may throw its error.
- Unknown callees (`Any`, `Function`, unannotated function values, dynamic
  modules) have unknown effects. In the default gradual mode they are never
  reported; the file gets one `unknown-effects` limitation.
- `--effects=strict` reports a call with unknown effects (`E1164`) inside a
  `func` that is not `async`, not declared `throws`, or marked `@pure` /
  `@nothrow` / `@forbid(...)`, since an unknown callee cannot be proved free
  of those effects. Top-level code and unattributed closures are not checked,
  as for `E1163`. Strict mode adds no configuration key and no runtime check: a
  host function that breaks its declared contract still breaks the guarantee.
- **Safety attributes, host effects, and contracts**
  ([Attributes, effects and contracts](../language/attributes-effects-contracts.md)):
  - `E1175`: malformed attribute or unsupported contract expression;
  - `E1176`: unknown `effect` name in `@effect` or `@forbid`;
  - `E1177`: `@pure` violation (outer write, unhandled throw, async, host effect, or impure call);
  - `E1178`: `@bounded` violation (`while`/`repeat` loop, recursion, or unbounded callee);
  - `E1179`: `@forbid` violation (forbidden effect reached directly or transitively);
  - `E1180`: `@requires` precondition not proven at call site;
  - `E1181`: `@ensures` postcondition not proven at `return`;
  - `E1182`: override or protocol conformance strengthens `@requires`, weakens `@ensures`, or adds forbidden effects, or a `mutating` method satisfies a requirement that is not `mutating`.
  - `E1183`: besides what the compiler reports, a change to a struct whose type is inferred, to one in a `let` property of another type, and a `mutating` call on a constant of a protocol type.
- `--explain` surfaces contract assumptions (`FACT_CONTRACT` facts from
  `@requires` / `@ensures`) alongside a function's `pure`, `bounded`, and
  inferred `effects` summary.

## Definite initialization

`var name: T` without a value, where `T` is neither optional nor `Any`, must
be assigned on every path before it is read (`E1004`, an error at the read):

- An assignment counts after its right-hand side is evaluated, so
  `a = a + 1` reads an unassigned `a`.
- Branches join by keeping only what every continuing branch assigned; a
  branch that returns, throws, breaks, continues or calls `error(...)`
  does not continue. A `switch` without `default` keeps the path where no
  case matched unless its cases cover the subject (`E1003`'s coverage).
- A `while` or `for` body may run zero times, so its assignments do not count
  after the loop; a `repeat` body runs once, and a `break` joins the state at
  that point.
- A `catch` body starts from the state before `do`, since the error may come
  before any assignment in the body.
- A closure that reads the local is a capture: the local must be assigned
  where the closure is created. Assignments inside closures do not count
  outside them.
- Optional and `Any` locals keep their initial `nil`. An unannotated `var`
  without a value is walked the same way, but a read on an unassigned path is
  the warning `W1018` ([UninitializedLocal](lint.md)), since nil may be
  intended; a local never given a value at all gets the lint's own `W1018`.
- At most 64 such locals per function are tracked; beyond that the rest are
  not checked. The check adds no runtime work.

## Definition files

A definition file is a `types.tork` with only type syntax:

```swift
let print: (Any...) -> ()
let math: {
    pi: Double,
    abs: (Double) -> Double,
    random: (() -> Double) & ((Double) -> Double) & ((Double, Double) -> Double),
}
protocol Quaternion {
    init(_ axis: Vector, _ angle: Double)
    func normalized() -> Quaternion
    static func * (a: Quaternion, b: Quaternion) -> Quaternion
}
typealias Comparator<T> = (T, T) -> Bool
```

- `let name: T` with no value declares a global (libtork's file) or a field of
  the battery's module (a battery's file); `typealias` and `protocol` declare
  types that the library's users can name as `Module.Type`.
- A host function that binds by label
  ([Host functions with labels](../embedding/c-api.md#host-functions-with-labels))
  is declared with a labeled function type, `= nil` on each parameter it lets
  a call leave out: `let Text: (String, style: Style? = nil, width: Double? = nil) -> Text`.
  Labeled parameters that several functions take are declared once, as a
  group, and pasted into each: `let Text: (String, ...Frame) -> Text`
  ([Groups of labeled parameters](../language/type-annotations.md#groups-of-labeled-parameters)).
- `extension String { func m(...) -> T {} }` (also `Vector`, `Buffer`) adds
  methods, as Foundation and Math do on import; the empty bodies are not
  read. In a definition file a keyword may name a method (`func prefix(...)`)
  or a `let` (`let await: (Any...) -> (Any...)`), since its exports are fields.
- `tork check` reads a file named `types.tork` as a definition file and
  reports only its syntax errors. A host module's definition file is the
  first file its package's `types:` lists for it
  ([Types of host modules](packages.md#types-of-host-modules)); its name is
  free. It cannot import other files, and `tork check` reports such an
  import as unavailable input. It may import modules by name, to name their
  types (`import Engine.{ Component }`); they resolve from the definition's own
  package and its dependencies.
- A battery's `.tork` files run with `...` as the module table: the fields
  they assign to it join the module's type, and a static assigned into a type
  table (`T["name"] = f`, `func T.name(...)`) joins the type; one assigned
  with a computed key makes the type's members unknown (`Any`).
- `string`'s functions are the methods of `String`, `vector`'s the methods of
  `Vector`, and `buffer`'s the methods of `Buffer`; a method call passes the
  value as the first argument.
- A `protocol` with an `init` or `static func` requirement also declares the
  value of its name, as a type declaration does: calling it runs `init`, and
  its statics are its fields (`Math.Quaternion(axis, angle)` is a
  `Quaternion`, `Math.Matrix.translation(v)` a `Matrix`).

## Type functions

`type func Name(_ t: Type, ...) -> Type { body }` is applied as `Name<A, ...>`
in a type. The checker runs the body in a sandboxed state with the standard
library and a global `types`, passing each argument as a type object, and
uses the type object it returns; an error in the body is reported at the use.

| `types` | |
|---|---|
| `any`, `unknown`, `never`, `nil`, `boolean`, `number`, `integer`, `string`, `vector`, `buffer`, `thread`, `userdata` | the primitive types |
| `singleton(v)` | the literal type of a string or boolean |
| `unionOf(...)`, `intersectionOf(...)`, `optional(t)` | |
| `newTable(props, indexer?)` | a shape: `props` maps names to types, or to `[read: t, write: t]`; `indexer` is `[index: k, readResult: v]` |
| `newFunction(params, returns)` | `params` and `returns` are `[head: [t...], tail: t?]` |
| `copy(t)` | |

A type object has `tag` (`"nil"`, `"unknown"`, `"never"`, `"any"`,
`"boolean"`, `"number"`, `"integer"`, `"string"`, `"vector"`, `"buffer"`,
`"thread"`, `"userdata"`, `"singleton"`, `"union"`, `"intersection"`,
`"table"`, `"function"`, `"class"`), `is(tag)`, `value()` (singletons),
`components()` (unions and intersections), `properties()`,
`readProperty(key)`, `writeProperty(key)`, `setProperty(key, t)`,
`setReadProperty`, `setWriteProperty`, `indexer()`, `setIndexer(k, v)`,
`parameters()` and `returns()` (functions), and `name()` (classes). Two type
objects compare with `==` by type structure. `Any` and `Unknown` retain their own
identity, including inside fields, parameters and results. Table fields compare
by name with their read/write access, indexers and open/dictionary policy;
function types retain their declared parameter/result counts, tails, labels,
required arguments, method/effect flags and discardable-result permission.
Union and intersection component order and alias names do not affect equality.
Declared instance/metatype types and generic parameters retain their declaration
identity; two unrelated declarations with the same spelling remain different.
`types.copy(t) == t` holds until the copy's structure is changed.

`properties()` includes inherited instance fields and methods of classes and
protocols, with the same precedence as member lookup: declarations in the
instance's class and its superclass chain precede protocol requirements, and
the first matching declaration wins. The returned read/write policy and type
belong to that winning declaration. Shared or cyclic protocol inheritance is
visited once, so it cannot recurse indefinitely or duplicate a property.
Static members, initializers and operators remain outside this instance view.
Traversal uses the checker's work/memory limits and cancellation budget.

Productive recursive types compare their graphs without expanding forever.
Comparisons consume the checker's work/type limits and cancellation budget;
an unproductive recursive alias cannot establish equality by cycling through
aliases or set operators alone. Assignment and subtyping use their existing
compatibility rules.

Finite switches are checked for complete coverage (`E1003`). An exhaustive
switch whose branches all terminate also terminates for return analysis.
Coverage uses enum declaration identity, including across imports; an
optional enum additionally needs nil. Guarded or restricted payload cases
cannot by themselves cover an entire variant. Open domains stay permissive.

Known constructor default helpers participate in source-summary composition.
Their captured and module writes occur before explicit constructor arguments.
When memberwise labels may suppress a nonliteral default, that unresolved
execution remains a limitation rather than a speculative mutation warning.

Nested saved stored-object references retain a chain of read events. Each read
is relative to the previously saved object, so replacing an ancestor cannot
redirect a later write to the replacement. Direct calls and ordinary
nonrecursive forwarding, captured inputs and known callback arguments retain
these chains. Ambiguous recursive environments remain unresolved.

Captured binding writes share the ordered call/callback event stream with
object writes. A known input alias assigned to a captured cell updates its
reference identity at that event; conditional rebindings retain only an
agreeing identity. Unresolved assigned values erase that alias.

Static property initializers contribute effects when their type declaration
executes. Instance property default bodies run only during construction.

Definition files can annotate a callable type value with @discardableResult
and annotate its member functions independently. Each member annotation has
its own scope; it does not consume the constructor annotation.
