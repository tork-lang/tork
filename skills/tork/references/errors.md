# Tork Diagnostic & Error Reference

Complete lookup table of every active source error (`E1001`–`E1185`) and lint rule (`W1001`–`W1032`) emitted by `tork check` and `tork lint`.

Inspect any diagnostic in context with:

```sh
tork check --explain path/to/file.tork:LINE:COL --json
```

Configure lint severities (`off`, `warning`, `error`) in `.torkrc` by either code (`"W1032"`) or rule name (`"AllocInLoop"`).

---

## Types, Nullability & Operators

| Code | Raised when | Fix |
|---|---|---|
| `E1001` | Value may be `nil` where a non-optional type is expected (e.g. `dict[k]`) | Unwrap with `if let`, `guard let`, or `??` |
| `E1002` | Expression type does not match expected type | Convert explicitly (`Int(x)`, `Double(i)`, `String(v)`) or fix annotation |
| `E1003` | `switch` over finite `enum`/`Bool` misses cases | Add missing `case` arms or a `default:` arm |
| `E1004` | Local read before assignment on every control-flow path | Initialize the variable or assign on all branches |
| `E1005` | `async` function called without `await` | Prefix call with `await` (inside an `async` function/closure) |
| `E1006` | Throwing function called without `try` | Prefix call with `try` and handle or propagate `throws` |
| `E1007` | Member access `.m` on `Unknown` value | Narrow with `is T` / `as? T` first |
| `E1008` | Member access `.m` on a value known to be `nil` | Guard against `nil` before accessing members |
| `E1009` | Type has no member with that name | Check spelling/receiver type; see `SKILL.md` stdlib signatures |
| `E1010` | Writing to a `let` field of a table/record type | Declare the field `var` or rebuild the table |
| `E1011` | Record/table type has no such field | Fix field name or add it to the type declaration |
| `E1012` | Type has no static member with that name | Call an instance method on a value, or check static name |
| `E1013` | Subscripting a non-indexable type | Index an array, dictionary, or type with `subscript` |
| `E1014` | Binary operator invalid for operand types (e.g. `2i + 1` or `"a" + "b"`) | Keep `Int` and `Double` separate; use `..` for string concat |
| `E1015` | Ordering/equality operator cannot compare the two types | Compare matching types |
| `E1016` | `..` applied to non-string operands (e.g. `"n=" .. 1i`) | Convert with `String(x)` or use interpolation `"\(x)"` |
| `E1017` | Unary `-` applied to non-numeric type | Apply `-` only to `Double`, `Int`, or `Vector` |
| `E1018` | Length `#` applied to unsupported type | Apply `#` to strings, arrays, tables, or types supporting length |
| `E1019` | Table literal missing required field of target record type | Supply the missing `field: value` entry |
| `E1020` | Receiver passed as `self` does not match method's owner type | Call the method on an instance of the owning type |
| `E1031` | Invalid cast between incompatible types | Use a valid conversion initializer (`Int(x)`, `Double(x)`) or narrowing check |
| `E1032` | Assigning to a `let` property of a type | Declare the property `var` |
| `E1033` | Return value count does not match function return type | Return the declared value(s) |
| `E1034` | Returning a value from a void function | Remove the returned expression or add `-> T` |
| `E1035` | `for x in v` on a non-iterable type | Iterate an array, table, range, `enumerated()`, or iterator |
| `E1036` | Range bound (`a...b`, `a..<b`) is not a number | Pass `Double` or `Int` bounds |
| `E1040` | Wrong number of generic type arguments | Pass the exact arity required by the generic type |
| `E1041` | Type arguments passed to non-generic type | Remove `<...>` |
| `E1042` | Qualified type `A.B` does not exist | Check module/namespace and type name |
| `E1043` | Imported module does not export that type | Export it with `public` or fix the type name |
| `E1044` | Unknown type name | Import the module defining it or fix spelling |
| `E1045` | Tuple/type list used where a single type is required | Use a single type |
| `E1046` | Unknown type pack name | Declare or import the parameter pack |
| `E1047`–`E1050` | Type function arity/evaluation/return error | Fix the type function arguments or body |
| `E1167` | Accessing a `private` member from outside its type | Access from a method of the type or remove `private` |
| `E1168` | Mutating a `let` table/array (`append`, `xs[i] = ...`, `t.k = ...`) | Declare the variable with `var` |

## Calls, Arguments & Parameter Labels

| Code | Raised when | Fix |
|---|---|---|
| `E1021` / `E1022` | Wrong number of call arguments (exact / min-max) | Pass the required arguments |
| `E1023` | Labeled argument passed where parameter is unlabeled (`_`) | Remove the argument label |
| `E1024` | Missing required argument label | Add `label:` before the argument |
| `E1025` | Wrong argument label at that position | Replace with the expected `label:` |
| `E1026` | Calling a non-callable value | Check receiver/variable type |
| `E1027` | No overload matches the supplied arguments | Match one of the overload signatures |
| `E1029` | Static method invoked as an instance method (passes type as `self`) | Call through `Type.method(...)` or `(Type.method)(...)` |
| `E1166` | Label dropped when calling static member through type value | Call `Type.member(...)` directly |
| `E1169` | Unlabeled parameter follows a labeled parameter with a default value | Give it a label or move it before defaulted labeled params |
| `E1171` | Labeled arguments written out of parameter declaration order | Reorder labeled arguments to match the signature |
| `E1172` | Required parameter (no default) omitted in call | Pass the missing argument or add a default value |
| `E1173` | Labeled parameter group used without `...Group` expansion | Splice with `...Group` inside a function type |
| `E1174` | Duplicate parameter label in declaration | Rename or remove the duplicate label |

## Classes, Structs, Enums, Protocols & Extensions

| Code | Raised when | Fix |
|---|---|---|
| `E1028` / `E1030` / `E1109` | Enum/type has no such case or static member | Check case/member spelling |
| `E1037` | Type fails to implement a required protocol member | Implement all required methods/properties |
| `E1038` / `E1134` | Subclass method overrides parent without `override` | Add `override` before `func` |
| `E1039` / `E1135` | `override` method does not match any parent method | Fix signature or remove `override` |
| `E1082`–`E1093` | Invalid member modifier (`async` prop, non-static operator, static `init`/`deinit`/`subscript`, duplicate `get`/`set`, raw+associated enum case) | Fix the declaration modifiers to match Tork rules |
| `E1105` / `E1117` | `self` outside methods, or `super` outside class methods | Use `self`/`super` only inside appropriate methods |
| `E1106` | Protocol used as a runtime value | Use a concrete type conforming to the protocol |
| `E1110` / `E1111` | Associated values missing or supplied to payload-less enum case | Match the case's declared payload |
| `E1112` | Attempting to construct an `enum` with `Enum(...)` | Construct a case (`Enum.myCase(...)`) |
| `E1113`–`E1115` | Memberwise init missing labels, unknown property, or duplicate property | Pass labeled arguments matching stored properties once |
| `E1118` | `super` in a class with no superclass | Remove `super` or inherit from a base class |
| `E1124`–`E1128` | Multiple `init`/`deinit`, `deinit` or `override` on `struct`/`enum`, stored property on `enum` | Keep `deinit`/`override` on `class`; use `class` for inheritance |
| `E1129`–`E1133` | Invalid inheritance (inheriting from `struct`/self, parent class not first, redeclaring parent property) | Only `class` inherits from one `class`, listed before protocols |
| `E1136`–`E1138` | `extension` adds stored properties or invalid member; multi-key `subscript` | Extensions add methods/computed props only; `subscript` takes 1 key |
| `E1144` | Ambiguous `.case` shorthand across enums with different raw values | Qualify as `EnumName.case` |

## Syntax, Scoping & Control Flow

| Code | Raised when | Fix |
|---|---|---|
| `E1051`–`E1066` | Lexer error (malformed number, huge int, bad multi-line string indent/newline, bad escape, unclosed string/comment, lone `~`, bad `$` shorthand, unexpected char) | Fix literal/escape; floor div is `~/`; multi-line `"""` needs newlines |
| `E1067`–`E1077` | Parse error (unexpected token, nesting/param/arg limit, variadic not last, `self` not first, non-statement expr, bad table key, chained comparisons) | Fix syntax; parenthesize chained comparisons |
| `E1078`–`E1081` | Wrong loop var count (`for` range = 1, `enumerated()` = 2), empty `case`, `default` not last | Match loop arity; add statement to `case`; put `default` last |
| `E1094`–`E1104` | Invalid assignment target, compound multi-assign, `public`/`private` import, type-only decl outside type, stray `}`, redeclaration, upvalue limit, `$0` with explicit params, assign to `let`/import | Declare mutable target with `var`; avoid mixing `$0` and named closure params |
| `E1107`–`E1108` | Use before declaration, or assigning to non-variable symbol | Declare before use; assign only to `var` |
| `E1116`, `E1122`, `E1123` | `...` outside variadic func, duplicate param, duplicate member in type | Add `...` param or rename duplicate |
| `E1119`, `E1120`, `E1141`, `E1142` | `await` or `async let` outside `async` context; parenthesized multi-value outside `return`/`await`; non-call in `async let` | Mark enclosing function/closure `async` |
| `E1139`, `E1152`–`E1156` | `public`/`private` inside function or on table func; `extension`/`import` not at module level; module mixes `public` and top-level `return` | Keep visibility/imports/extensions at module level; pick `public` exports OR `return` |
| `E1143`, `E1145`–`E1151`, `E1157` | `let` without value, pattern mismatch, stride arity, `init` returning value, stray `break`/`continue`, `guard else` does not exit, string too long | End `guard else` with `return`/`throw`/`break`/`continue` |

## Effects, Safety Attributes & Contracts

| Code | Raised when | Fix |
|---|---|---|
| `E1158` / `E1159` | Invalid or repeated `@discardableResult` placement | Place once on a `func` declaration |
| `E1160` | `async` call outside an `async` context | Make caller `async` or run inside `Task { () async in ... }` |
| `E1161` | Suspending (`async`) callable passed where synchronous callback is required | Pass a non-`async` function/closure |
| `E1162` | Throwing callable violates `@nothrow` or non-throwing callback contract | Catch errors inside the callable or remove `@nothrow` |
| `E1163` | Unhandled throwing effect escapes non-throwing function | Handle with `do { try ... } catch` or mark function `throws` |
| `E1164` | Unknown (`Any`) call inside `@pure`, `@nothrow`, or `@forbid(...)` under `--effects=strict` | Give the callable a concrete function type |
| `E1175` | Malformed attribute, unsupported contract expression, or invalid `struct` field/modifier (e.g. non-scalar field, cycle, `subscript`) | Use supported attribute/contract forms; keep `struct` fields scalar or nested `struct` |
| `E1176` | Unknown effect name in `@effect(...)` or `@forbid(...)` | Declare `effect Name` or import the module declaring it |
| `E1177` | `@pure` function mutates outer/param/receiver state, throws, awaits, or calls impure function | Remove side effects / impure calls or drop `@pure` |
| `E1178` | `@bounded` function uses `while`/`repeat`, recursion, or unbounded callee | Use finite `for ... in` / range loops or drop `@bounded` |
| `E1179` | Forbidden effect (including `Alloc`) reached inside `@forbid(...)` | Remove allocating/effectful operations (use `struct`, preallocated buffers, avoid `..`/closures) |
| `E1180` | `@requires(...)` precondition not proven at call site | Establish precondition with `guard`/`if` or matching caller `@requires` |
| `E1181` | `@ensures(...)` postcondition not proven at `return` | Ensure every return path satisfies the postcondition |
| `E1182` | Override or protocol conformance strengthens `@requires`, weakens `@ensures`, or adds forbidden effects; or a `mutating` method implements a requirement that is not `mutating` | Mark the requirement `mutating`; keep subtype contracts no stricter on inputs and no weaker on outputs |
| `E1183` | Changing a constant `struct`: a `let`, a parameter or a `for` variable, directly, inside a `let` property, or with a `mutating` method | Copy it first: `var p = p` |
| `E1184` | A `struct` method that is not `mutating` changes `self` | Mark it `mutating func` |
| `E1185` | `mutating` on something other than an instance method of a `struct` | Remove it (`class` methods may always change `self`) |

## Lint Rules (`W1001`–`W1032`)

| Code | Rule | Default | Trigger & Fix |
|---|---|---|---|
| `W1001` | `UnusedResult` | warning | Return value discarded on non-`@discardableResult` call -> bind to `let _ = ...` or use it |
| `W1002` | `UnknownGlobal` | warning | Unbound global identifier -> add `import` or fix typo |
| `W1003` | `GlobalUsedAsLocal` | warning | Implicit global write/read -> declare with `let`/`var` |
| `W1004` | `ShadowedLocal` | warning | Inner local shadows outer local -> rename inner binding |
| `W1005` | `MultilineStatement` | warning | Ambiguous line break between statements -> put on one line or separate clearly |
| `W1006` | `UnusedLocal` | warning | Local variable never read -> remove or prefix with `_` |
| `W1007` | `UnusedFunction` | warning | Private/local function never called -> remove or mark `public` |
| `W1008` | `UnusedImport` | warning | Module imported but unused -> remove `import` |
| `W1009` | `BuiltinGlobalWrite` | warning | Assigning to stdlib global (`print`, `Int`, ...) -> use a local name |
| `W1010` | `PlaceholderRead` | warning | Reading `_` placeholder -> give the variable a real name |
| `W1011` | `UnreachableCode` | warning | Statements after `return`/`throw`/`break`/`continue` -> delete dead code |
| `W1012` | `UnknownType` | warning | Unresolved type annotation -> import module or fix type name |
| `W1013` | `ForRange` | warning | Suspicious/inverted/degenerate `for` range -> check bounds and stride |
| `W1014` | `UnbalancedAssignment` | warning | Multi-assignment LHS/RHS counts differ -> match counts |
| `W1015` | `ImplicitReturn` | warning | Suspicious implicit return expression -> write explicit `return` or check types |
| `W1016` | `FormatString` | warning | `String(format:)` specifier/argument mismatch -> align `%d`/`%f`/`%s` with args |
| `W1017` | `TableLiteral` | warning | Duplicate keys or suspicious table literal -> remove duplicate key |
| `W1018` | `UninitializedLocal` | warning | Local declared without initializer and used unsafely -> initialize it |
| `W1019` | `DuplicateFunction` | warning | Duplicate function declaration in scope -> rename or merge |
| `W1020` | `TableOperations` | warning | Inefficient/incorrect table operation pattern -> use idiomatic method |
| `W1021` | `DuplicateCondition` | warning | Repeated `if`/`else if` condition -> fix branch condition |
| `W1022` | `MisleadingAndOr` | warning | Confusing mixed `&&`/`||` precedence -> add parentheses |
| `W1023` | `IntegerParsing` | warning | Suspicious integer literal/parsing call -> check radix or `Int(exactly:)` |
| `W1024` | `ComparisonPrecedence` | warning | Misleading comparison precedence -> add parentheses |
| `W1025` | `DuplicateSwitchCase` | warning | Duplicate `case` value in `switch` -> remove duplicate |
| `W1026` | `UndocumentedPublic` | off | `public` declaration missing `///` doc comment -> add doc comment |
| `W1027` | `NamingConvention` | warning | Non-idiomatic casing (types `UpperCamelCase`, locals/funcs `lowerCamelCase`) -> rename |
| `W1028` | `RedundantConversion` | warning | `String(s)` on `String`, `Double(d)` on `Double`, etc. -> remove redundant wrapper |
| `W1029` | `EmptyCatch` | warning | Empty `catch {}` silently swallowing errors -> handle or log the error |
| `W1030` | `UnusedParameter` | off | Function parameter never read -> use `_` or remove |
| `W1031` | `PreferForIn` | warning | Indexed loop `for i in 1...#xs { xs[i] }` -> use `for x in xs` or `xs.enumerated()` |
| `W1032` | `AllocInLoop` | off | Heap allocation (literal, `class`, `..`, interpolation, closure) inside loop -> hoist, reuse buffer, or use `struct` |
