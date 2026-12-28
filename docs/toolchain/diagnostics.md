# Diagnostic catalog

Diagnostic identities are allocated explicitly in
[`tkt_diagnostics.def`](../../libtork/src/compiler/tools/tkt_diagnostics.def).
The lexer, parser, resolver and checking rules supply the identity at the
origin. Recovery, imports, cached analyses, human output, JSON, LSP and explain
preserve it. Wording, source line numbers and severity overrides do not define
an identity. Allocations are never renumbered or reused.

The tables list the registry's representative message templates. A rule may
emit more specific wording with the same code; placeholders are filled from
the source. The [checker](check.md) documents the analysis and rendering
contract, and the [linter](lint.md) documents each warning's trigger.

## Source errors

Active source errors have default severity `error`. Parser recovery and fatal
parser paths retain the originating code; forwarding helpers do not replace it
with a generic syntax identity. These identities do not imply that arbitrary
dynamic behavior can be proved.

| Code | Context | Representative message |
|---|---|---|
| `E1001` | TypeError | `'%s' may be nil here, where '%s' is expected` |
| `E1002` | TypeError | `'%s' is not '%s'` |
| `E1003` | TypeError | `Nonexhaustive finite switch` |
| `E1004` | TypeError | `'%s' is read before it is assigned on every path` |
| `E1005` | TypeError | `%s%s%sis async: call it with await` |
| `E1006` | TypeError | `Missing try` |
| `E1007` | TypeError | `a value of type 'Unknown' must be narrowed before '.%s'` |
| `E1008` | TypeError | `'.%s' on a value that is nil` |
| `E1009` | TypeError | `'%s' has no member '%s'` |
| `E1010` | TypeError | `'%s' is a let field of '%s'` |
| `E1011` | TypeError | `'%s' has no field '%s'` |
| `E1012` | TypeError | `type '%s' has no static member '%s'` |
| `E1013` | TypeError | `a value of type '%s' cannot be indexed` |
| `E1014` | TypeError | `'%s' cannot be applied to '%s' and '%s'` |
| `E1015` | TypeError | `'%s' cannot compare '%s' and '%s'` |
| `E1016` | TypeError | `'..' cannot be applied to '%s' and '%s'` |
| `E1017` | TypeError | `'-' cannot be applied to '%s'` |
| `E1018` | TypeError | `'#' cannot be applied to '%s'` |
| `E1019` | TypeError | `the table has no field '%s' of '%s'` |
| `E1020` | TypeError | `the value '%s' is not the 'self' '%s' of the method` |
| `E1021` | TypeError | `%s%s%stakes %u argument%s, but %u %s given` |
| `E1022` | TypeError | `%s%s%stakes %s%u argument%s, but %u %s given` |
| `E1023` | TypeError | `argument %u has no label` |
| `E1024` | TypeError | `argument %u needs the label '%s:'` |
| `E1025` | TypeError | `argument %u has the label '%s:', not '%s:'` |
| `E1026` | TypeError | `a value of type '%s' cannot be called` |
| `E1027` | TypeError | `no form of '%s' takes these arguments` |
| `E1028` | TypeError | `enum '%s' has no case '%s'` |
| `E1029` | TypeError | `'%s' is a static func of '%s': this call passes the type first; call it through the type's name, or as (%s.%s)(...)` |
| `E1030` | TypeError | `'%s' has no case or static member '%s'` |
| `E1031` | TypeError | `'%s' cannot be cast to '%s'` |
| `E1032` | TypeError | `'%s' is a let property of '%s'` |
| `E1033` | TypeError | `the function returns '%s', but this returns %u value%s` |
| `E1034` | TypeError | `the function returns nothing, but this returns '%s'` |
| `E1035` | TypeError | `a value of type '%s' cannot be iterated` |
| `E1036` | TypeError | `a range bound must be a number, not '%s'` |
| `E1037` | TypeError | `'%s' does not implement '%s' of protocol '%s'` |
| `E1038` | TypeError | `'%s' overrides a method of '%s': declare it override` |
| `E1039` | TypeError | `'%s' overrides nothing in '%s'` |
| `E1040` | TypeError | `'%s' takes %u type arguments, but %u are given` |
| `E1041` | TypeError | `'%s' takes no type arguments` |
| `E1042` | TypeError | `unknown type '%s.%s'` |
| `E1043` | TypeError | `module '%s' has no type '%s'` |
| `E1044` | TypeError | `unknown type '%s'` |
| `E1045` | TypeError | `a list of types is not a type here` |
| `E1046` | TypeError | `unknown type pack '%s'` |
| `E1047` | TypeError | `type function '%s' takes %u types, but %u are given` |
| `E1048` | TypeError | `type function '%s': %s` |
| `E1049` | TypeError | `type function '%s' failed: %s` |
| `E1050` | TypeError | `type function '%s' must return a type` |
| `E1051` | SyntaxError | `malformed number` |
| `E1052` | SyntaxError | `integer literal is too large` |
| `E1053` | SyntaxError | `line in multi-line string is indented less than its closing delimiter` |
| `E1054` | SyntaxError | `unfinished string` |
| `E1055` | SyntaxError | `multi-line string delimiter must begin a new line` |
| `E1056` | SyntaxError | `invalid hexadecimal escape` |
| `E1057` | SyntaxError | `invalid unicode escape` |
| `E1058` | SyntaxError | `decimal escape is too large` |
| `E1059` | SyntaxError | `invalid escape sequence` |
| `E1060` | SyntaxError | `multi-line string content must begin on a new line` |
| `E1061` | SyntaxError | `unfinished comment` |
| `E1062` | SyntaxError | `unexpected '~' (floor division is '~/')` |
| `E1063` | SyntaxError | `expected a digit after '$'` |
| `E1064` | SyntaxError | `closure parameter number is too large` |
| `E1065` | SyntaxError | `unexpected character` |
| `E1066` | SyntaxError | `source is too large` |
| `E1067` | SyntaxError | `expected %s, found %s` |
| `E1068` | SyntaxError | `code is nested too deeply` |
| `E1069` | SyntaxError | `too many parameters` |
| `E1070` | SyntaxError | `a variadic parameter must be the last one` |
| `E1071` | SyntaxError | `self must be the first parameter` |
| `E1072` | SyntaxError | `expected '}' to close the block` |
| `E1073` | SyntaxError | `expression is not a statement` |
| `E1074` | SyntaxError | `a table key must be a name, a literal or a parenthesized expression` |
| `E1075` | SyntaxError | `expected 'key: value' in a table literal / expected a value in an array literal` |
| `E1076` | SyntaxError | `too many arguments` |
| `E1077` | SyntaxError | `comparison operators cannot be chained; use parentheses` |
| `E1078` | SyntaxError | `a range loop has one variable` |
| `E1079` | SyntaxError | `a loop over enumerated() has two variables` |
| `E1080` | SyntaxError | `a case must contain at least one statement` |
| `E1081` | SyntaxError | `default must be the last case` |
| `E1082` | SyntaxError | `a property cannot be async` |
| `E1083` | SyntaxError | `only operators can be declared prefix` |
| `E1084` | SyntaxError | `an operator function must be static` |
| `E1085` | SyntaxError | `init cannot be static / deinit cannot be static` |
| `E1086` | SyntaxError | `a subscript cannot be static` |
| `E1087` | SyntaxError | `a subscript cannot be variadic` |
| `E1088` | SyntaxError | `duplicate set / duplicate get` |
| `E1089` | SyntaxError | `a subscript needs a get block` |
| `E1090` | SyntaxError | `only an enum can declare cases` |
| `E1091` | SyntaxError | `a case cannot have modifiers` |
| `E1092` | SyntaxError | `a raw value must be a literal` |
| `E1093` | SyntaxError | `a case with associated values cannot have a raw value` |
| `E1094` | SyntaxError | `cannot assign to this expression` |
| `E1095` | SyntaxError | `compound assignment takes one target and one value` |
| `E1096` | SyntaxError | `an import cannot be public or private` |
| `E1097` | SyntaxError | `'%s' is allowed only in a type body` |
| `E1098` | SyntaxError | `unexpected '}'` |
| `E1099` | SyntaxError | `'%s' is already declared at line %u` |
| `E1100` | SyntaxError | `too many upvalues` |
| `E1101` | SyntaxError | `'%s' can only be used in a closure without explicit parameters` |
| `E1102` | SyntaxError | `cannot assign to '%s'` |
| `E1103` | SyntaxError | `cannot assign to '%s': it is a let property` |
| `E1104` | SyntaxError | `cannot assign to '%s': it is a module import` |
| `E1105` | SyntaxError | `self is only available in methods` |
| `E1106` | SyntaxError | `protocol '%s' cannot be used as a value` |
| `E1107` | SyntaxError | `'%s' is used before its declaration` |
| `E1108` | SyntaxError | `cannot assign to '%s': it is a %s` |
| `E1109` | SyntaxError | `type '%s' has no static member or case '%s'` |
| `E1110` | SyntaxError | `case '%s' needs its associated values` |
| `E1111` | SyntaxError | `case '%s' has no associated values` |
| `E1112` | SyntaxError | `enum '%s' has no initializer` |
| `E1113` | SyntaxError | `arguments of the memberwise initializer of '%s' need labels` |
| `E1114` | SyntaxError | `'%s' has no stored property '%s'` |
| `E1115` | SyntaxError | `property '%s' is set twice` |
| `E1116` | SyntaxError | `'...' can only be used in a function with a '...' parameter` |
| `E1117` | SyntaxError | `super is only available in class methods` |
| `E1118` | SyntaxError | `'%s' has no parent class` |
| `E1119` | SyntaxError | `'await' is only allowed in an async function or closure` |
| `E1120` | SyntaxError | `multiple values in parentheses are allowed only after return and await` |
| `E1122` | SyntaxError | `duplicate parameter '%s'` |
| `E1123` | SyntaxError | `'%s' is already declared in '%s'` |
| `E1124` | SyntaxError | `a type can have only one init` |
| `E1125` | SyntaxError | `only a class can declare deinit` |
| `E1126` | SyntaxError | `a class can have only one deinit` |
| `E1127` | SyntaxError | `only class methods can override` |
| `E1128` | SyntaxError | `an enum cannot have stored properties` |
| `E1129` | SyntaxError | `'%s' cannot be inherited` |
| `E1130` | SyntaxError | `only a class can inherit, and only from a class` |
| `E1131` | SyntaxError | `the parent class must come first` |
| `E1132` | SyntaxError | `class '%s' inherits from itself` |
| `E1133` | SyntaxError | `'%s' is already a property of the parent class` |
| `E1134` | SyntaxError | `'%s' overrides a parent method and needs 'override'` |
| `E1135` | SyntaxError | `'%s' does not override a parent method` |
| `E1136` | SyntaxError | `an extension cannot add stored properties` |
| `E1137` | SyntaxError | `an extension cannot declare %s` |
| `E1138` | SyntaxError | `a subscript has one key` |
| `E1139` | SyntaxError | `public and private declarations must be at module level` |
| `E1141` | SyntaxError | `async let needs a function call or a closure here` |
| `E1142` | SyntaxError | `'async let' is only allowed in an async function or closure` |
| `E1143` | SyntaxError | `a let needs a value` |
| `E1144` | SyntaxError | `'.%s' names cases with different raw values; write the enum's name` |
| `E1145` | SyntaxError | `too many bindings in a pattern` |
| `E1146` | SyntaxError | `every pattern of a case must bind the same names` |
| `E1147` | SyntaxError | `a stride loop has one variable` |
| `E1148` | SyntaxError | `init cannot return a value` |
| `E1149` | SyntaxError | `break outside a loop or switch` |
| `E1150` | SyntaxError | `continue outside a loop` |
| `E1151` | SyntaxError | `the else block of guard must end with return, throw, break or continue` |
| `E1152` | SyntaxError | `a function declared into a table cannot be public` |
| `E1153` | SyntaxError | `an extension must be at module level` |
| `E1154` | SyntaxError | `import must be at module level` |
| `E1156` | SyntaxError | `a module cannot both declare public names and return a value` |
| `E1157` | SyntaxError | `string is too long` |
| `E1158` | SyntaxError | `Invalid discardable-result attribute placement` |
| `E1159` | SyntaxError | `Repeated discardable-result attribute` |
| `E1160` | TypeError | `Async call outside an async context` |
| `E1161` | TypeError | `Suspending callable violates synchronous contract` |
| `E1162` | TypeError | `Throwing callable violates nonthrowing contract` |
| `E1163` | TypeError | `Unhandled throwing effect` |
| `E1164` | TypeError | `Unknown effect violates strict guarantee` |
| `E1167` | TypeError | `'%s' is private to '%s'` |
| `E1168` | TypeError | `'%s' is a let table: it cannot be changed; declare it with var` |
| `E1166` | TypeError | `the label '%s:' is dropped here: call %s.%s(...)` |
| `E1169` | SyntaxError | `parameter '%s' has no label but follows '%s:', which has a default value` |
| `E1171` | TypeError | `'%s:' comes after '%s:' in the parameters` |
| `E1172` | TypeError | `the call leaves out '%s', which has no default value` |
| `E1173` | TypeError | `'%s' is a group of labeled parameters: paste it into a function type with ...%s` |
| `E1174` | TypeError | `the label '%s:' is twice in the parameters` |
| `E1175` | SyntaxError | `Invalid attribute or contract expression` |
| `E1176` | TypeError | `Unknown effect '%s'` |
| `E1177` | TypeError | `@pure function violates purity` |
| `E1178` | TypeError | `@bounded function violates boundedness` |
| `E1179` | TypeError | `Forbidden effect '%s' reached here` |
| `E1180` | TypeError | `@requires precondition not proven at call site` |
| `E1181` | TypeError | `@ensures postcondition not proven at return` |
| `E1182` | TypeError | `Override or conformance violates base contract or effect constraint` |
| `E1183` | SyntaxError | `cannot change '%s': it is a constant struct (copy it with var)` |
| `E1184` | SyntaxError | `cannot change self: the method is not mutating` |
| `E1185` | SyntaxError | `mutating is only for an instance method of a struct` |

## Lint warnings

`Wnnnn` codes and rule names select the same rule in `.torkrc`. Conflicting
name/code settings are rejected. Promotion to `error` preserves the warning's
code; names remain configuration aliases and are not repeated in diagnostic
messages. Standalone lint follows the selected rules. `tork check` includes
the lint findings in its source results.

| Code | Rule | Default severity |
|---|---|---|
| `W1001` | `UnusedResult` | warning |
| `W1002` | `UnknownGlobal` | warning |
| `W1003` | `GlobalUsedAsLocal` | warning |
| `W1004` | `ShadowedLocal` | warning |
| `W1005` | `MultilineStatement` | warning |
| `W1006` | `UnusedLocal` | warning |
| `W1007` | `UnusedFunction` | warning |
| `W1008` | `UnusedImport` | warning |
| `W1009` | `BuiltinGlobalWrite` | warning |
| `W1010` | `PlaceholderRead` | warning |
| `W1011` | `UnreachableCode` | warning |
| `W1012` | `UnknownType` | warning |
| `W1013` | `ForRange` | warning |
| `W1014` | `UnbalancedAssignment` | warning |
| `W1015` | `ImplicitReturn` | warning |
| `W1016` | `FormatString` | warning |
| `W1017` | `TableLiteral` | warning |
| `W1018` | `UninitializedLocal` | warning |
| `W1019` | `DuplicateFunction` | warning |
| `W1020` | `TableOperations` | warning |
| `W1021` | `DuplicateCondition` | warning |
| `W1022` | `MisleadingAndOr` | warning |
| `W1023` | `IntegerParsing` | warning |
| `W1024` | `ComparisonPrecedence` | warning |
| `W1025` | `DuplicateSwitchCase` | warning |
| `W1026` | `UndocumentedPublic` | off |
| `W1027` | `NamingConvention` | warning |
| `W1028` | `RedundantConversion` | warning |
| `W1029` | `EmptyCatch` | warning |
| `W1030` | `UnusedParameter` | off |
| `W1031` | `PreferForIn` | warning |
| `W1032` | `AllocInLoop` | off |

## Inactive and internal allocations

Reserved allocations are inactive and cannot be enabled through lint settings.
They do not promise an available language feature. Internal allocations cover
compiler invariants and are operation failures rather than user mistakes.

| Code | State | Representative message |
|---|---|---|
| `E1121` | internal | `unexpected node` |
| `E1140` | internal | `internal error: '%s' was not hoisted` |
| `E1155` | internal | `unexpected statement` |
| `E1165` | reserved | `Delayed constant initialized more than once` |

Allocation failure, cancellation, exhausted analysis resources, unreadable
inputs and invariants are operation errors, separate from source findings.
An unsuccessful operation publishes no pending diagnostics or partial module
updates. See [the analysis contract](check.md#diagnostic-and-analysis-contract)
for ranges, provenance, retention and resource limits.
