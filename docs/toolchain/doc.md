# tork doc

- In a package, it writes `.build/doc/<Target>.md` (or to `dir` with
  `-o dir`) for each library target and an `index.md` listing them with the
  first line of each target's documentation. With a file, it prints that
  file's page.
- A documentation comment is a run of `///` lines directly before a
  declaration (no blank line between); `/// ` or `///` is removed from each
  line, and the rest is Markdown.
- A page has a `# Target` heading, then each public declaration in source
  order: a `## name` heading (`## Type.name` for members), the declaration's
  signature as written (up to its `{` or `=`, spaces normalized) in a
  `swift` code block, and its comment. A public type's members follow it,
  those without a comment too.
- A file's own comment is a `///` run at the top of the file followed by a
  blank line; it opens the target's page, and its first line is the index
  summary.

## Markup

A comment may use Swift's documentation markup, which `tork doc` and the
language server's hover render as labeled sections:

```swift
/// Returns a new string with every match of a pattern replaced.
///
/// - Parameters:
///   - pattern: The Tork pattern to search for.
///   - replacement: The text for each match.
/// - Returns: The new string, and the number of replacements.
/// - Throws: An error when `pattern` is malformed.
/// - Complexity: O(n) in the length of the string.
///
///     print("a-b".replacingMatches(of: "%-", with: "+"))   // a+b 1
```

- `- Parameter name: text` and a `- Parameters:` list of `- name: text`
  items become a **Parameters** list.
- `- Returns:`, `- Throws:`, `- Complexity:`, `- Note:` and `- Important:`
  become a paragraph that starts with the bold label.
- A block indented four spaces past `/// ` after an empty `///` line is an
  example, written as a `swift` code block. Each line that calls `print`
  (or Inspect's `dump`) and ends in `// text` must print `text`, in order,
  when the example runs, with a space for each tab between results;
  `make test` runs every example of the standard library's definition file
  and of the batteries with `tork run`.

## Definition files

`tork doc --definitions FILE` documents a definition file
([Definition files](check.md#definition-files)), which declares the
standard library and the batteries' native parts for the checker:

- each top-level `let` is a section, and each field of a table type
  (`let Bit32: { bitNot: (Double) -> Double, ... }`) is one too, named
  `Bit32.bitNot`, with the field's signature and its own `///` comment; a
  checker method table (`__stringmethods`, `__buffermethods`,
  `__tablemethods`) names its methods on a receiver: `s.bytes`,
  `b.readUInt8`, `t.append`;
- `extension` members are sections as in other files;
- `--fragment` leaves out the page's `# ` heading and puts every heading one
  level lower, so the output can be placed inside a hand-written page.

The reference sections of `docs/library/README.md` are this output, between
`<!-- tork doc begin -->` and `<!-- tork doc end -->` lines; `make test`
regenerates them into `build/` and fails when they differ.

### Writing library comments

Start every public entry with a one-sentence summary that says what it does.
Add discussion for edge cases, nil behavior, units, ranges, 1-based indices
and differences from related operations. Document every parameter and result,
including each value of a multiple return, and describe errors for operations
that can raise them. Include time and allocation complexity when it is not
constant or the operation allocates, plus at least one runnable example with
its result. `Note` and `Important` can call out cross-references and pitfalls.

The definition files and public battery sources own these comments. They are
tooling input: comments add nothing to bytecode or runtime prototypes. The
repository enables `UndocumentedPublic` as an error for its public library
sources and checks examples and generated references in `make test`.
The [compact reference format](reference-format.md) describes additional
generation and validation requirements for a compact view; its generator and
command are not implemented.

## Modules that export through a table

`tork doc --module NAME FILE...` documents a module that builds its export
table by assignment (`M.Logger = Logger`, as the batteries do) instead of
`public`: each top-level declaration so exported is a section named
`NAME.Logger`, with its members as for a public type; an export assigned a
closure (`M.exit = { (code) in ... }`) is a section with the `///` comment
before the assignment. `--fragment` works as for definition files. The
batteries' pages in `docs/batteries/` keep their reference between the same
`<!-- tork doc begin -->` and `<!-- tork doc end -->` lines.
