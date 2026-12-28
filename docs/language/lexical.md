# Lexical structure

## Source files

- Source files use the extension **`.tork`**. Project configuration lives in
  **`.torkrc`** ([.torkrc](modules.md#torkrc)).
- Source is UTF-8. Identifiers are ASCII letters, digits and `_`, not starting
  with a digit.
- A first line starting with `#!` is ignored, so scripts can be executable.
- Statements end at a newline or `;`. A statement continues onto the next line
  when the line ends with a binary operator, `,`, `(`, `[`, `{`, or `.`, or when
  the next line starts with `.` or a binary operator other than `-` or `!`.
- A call `(` or index `[` must be on the same line as the expression it applies
  to. `f\n(x)` is two statements, so the line break is never ambiguous.

## Comments

```swift
// line comment
/* block comment, /* nests */ like Swift */
/// documentation comment (attached to the next declaration)
```

There are no comment directives: checking modes and optimization
settings are never set from a comment (excluded by decision). Lint warnings cannot be silenced from a comment either; lint rules
are configured only in `.torkrc` ([.torkrc](modules.md#torkrc)).

## Keywords

```
as async await break case catch class continue default deinit do else enum
extension false for func guard if import in init is let nil override prefix
private protocol public repeat return self static struct subscript super switch
throw true try typealias var where while
```

Contextual keywords (identifiers elsewhere): `get` and `set` inside
`subscript`, `type` before `func` ([Type functions](type-annotations.md#type-functions)), `each` in generic parameter lists.

## Attributes

`@` followed by a name, with no space, is an attribute. The only one is
`@discardableResult`, before a function declaration
([Functions](functions.md#results-that-may-be-ignored)).

## Literals

| Literal | Value |
|---|---|
| `42`, `0x2A`, `0b101010`, `1_000_000` | number (double) |
| `3.25`, `1e-9`, `0x1p4` | number (double) |
| `42i`, `0xFFi`, `0b1010i`, `1_000i` | integer (64-bit) |
| `true`, `false`, `nil` | boolean, nil |
| `"text"`, `"tab\t\u{1F600}"` | string |
| `"hp: \(hp)"` | interpolated string ([Strings](values.md#strings)) |
| `"""` multi-line `"""` | string; common indentation of the closing delimiter is stripped at compile time |
| `#"raw \n stays"#` | raw string, no escapes |

Numeric literals without a suffix are doubles.

String escapes are Swift's (`\0 \\ \t \n \r \" \' \u{1F600}`) plus
`\a \b \f \v`, `\xXX` and `\ddd` (any byte), and `\z` (skips the
following whitespace). A one-line string cannot contain a
newline. In a `"""` string, a backslash at the end of a line joins it with the
next line, as in Swift.

## Operators

| Precedence (high to low) | Operators | Associativity |
|---|---|---|
| postfix | `x!` `x?.y` `f(...)` `a[i]` `a.b` `x as T` | left |
| exponent | `^` (its right operand may start with a prefix operator: `2^-3`) | right |
| prefix | `-x` `!x` `#x` | right |
| multiplicative | `*` `/` `~/` `%` | left |
| additive | `+` `-` | left |
| concatenation | `..` | right |
| range | `..<` `...` (only in `for` and `case`) | none |
| nil-coalescing | `??` | right |
| comparison | `==` `!=` `<` `<=` `>` `>=` `is` | none |
| logical and | `&&` | left |
| logical or | `\|\|` | left |
| ternary | `c ? a : b` | right |
| assignment | `=` `+=` `-=` `*=` `/=` `~/=` `%=` `^=` `..=` `??=` | right |

| Operator | Meaning |
|---|---|
| `+ - * / % ^` | arithmetic; `/` is float division, `%` floored modulo, `^` exponent |
| `~/` | floor division (`//` starts a comment) |
| `..` | string concatenation |
| `#` | length |
| `== != < <= > >=` | comparison |
| `&& \|\| !` | logic: `&&` and `\|\|` return one of their operands ([Conditionals and logical operators](control-flow.md#conditionals-and-logical-operators)) |
| `c ? a : b` | conditional expression |

`-x^2` is `-(x^2)`. Comparisons do not chain: `a == b == c` and `a < b < c`
are compile errors; parentheses compare a result.

There are no bitwise operators; bit operations are the `Bit32` and `Int`
library functions.
