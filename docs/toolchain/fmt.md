# tork fmt

- With no paths, in a package, it formats `Package.tork` and every `.tork`
  file under `Sources/`, `Tests/` and `Benchmarks/`; paths name files or
  folders (searched for `.tork` files). `-` reads standard input and writes
  the result to standard output. Files are rewritten only when they change,
  via an atomic temporary-file rename in the same folder.
- With `--check`, nothing is written: it prints each file that is not
  formatted and exits 1 when there is one.
- A file that does not parse is reported with the compiler's message and
  left unchanged, and the command exits 1. A definition file
  ([Definition files](check.md#definition-files)) is formatted too: a file
  that parses only with a definition file's syntax (a keyword as a method
  name, an attribute before a `let` signature) is read as one.
- Settings come from the `format` key of the nearest `.torkrc` that has one,
  from the file's folder up: `indent` (spaces per level, default 4) and
  `tabs` (a tab per level instead, default false).

The formatter changes only the whitespace between tokens, so the tokens and
the line breaks between them are the author's. Its rules:

- **Lines.** Trailing whitespace is removed, `\r\n` becomes `\n`, and the
  file ends with one newline. Runs of blank lines become one; blank lines at
  the start (after a `#!` line, one is kept) and end of the file go.
- **Indentation.** A line's level is the number of open `{`, `(` and `[`
  whose line it follows, counting at most one per line: the lines after a
  line that leaves brackets open are one level deeper than it, and a line
  starting with the closing bracket is back at the opener's line. A `case`
  or `default` line directly inside a `switch` block is at the `switch`'s
  level. A line that continues a statement ([Source files](../language/lexical.md#source-files): the previous
  line ends with a binary operator, `=` or an assignment operator, `,`,
  `.`, `->` or `in`, or this line starts with `.`, `?.` or a binary operator
  other than `-` and `!`) is one level deeper than the statement's first
  line, except a `,` inside `(`, `[`, a table type's `{` (one after `:`,
  `&`, `|`, `->` or a `typealias`'s `=`) or an import group's `{` (one
  after `.`), which lists items at their level.
  The text of a multi-line string or block comment after its first line is
  kept as written. At file level, zero indentation removes leading padding,
  including on the first line.
- **Spaces.** One space around `=`, the assignment operators, `==`, `!=`,
  `<=`, `>=`, `&&`, `||`, `??`, `->`, `..`, `*`, `/`, `~/`, `%` and `^`,
  and around `+` and `-` after an operand (a name, literal, `self`, `super`,
  `$0`, or a closing bracket or string); one after `,` and after `:`, none
  before them except a ternary's `:`; none after `(` and `[`,
  before `)` and `]`, and after `.` and `?.`; one before `{` and inside a
  `{ }` that holds something on one line. Elsewhere one space is kept where
  the source has any space and none where it has none (`T?` and
  `a ? b : c`, `f<T>` and `a < b`, `.zero` and `x .. y`). The spaces before a comment
  that follows code on its line are kept as written, so aligned comments
  stay aligned.

The formatter reads the tokens the parser records, so formatting a file
costs one parse and one pass over its tokens.
