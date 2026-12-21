# Modules

## Files and exports

```swift
// file: physics.tork
import Foundation                    // let Foundation = require("Foundation"): a module the host registered
import "shared/config" as Config      // require by string path
import "@game/input" as Input         // require through an alias from .torkrc

public let gravity = -9.8
public func step(_ dt: Double) { ... }
public class Body { var mass = 1.0 }

func helper() { }                     // private to the module
```

- One `.tork` file is one module. Top-level declarations are module locals.
  `public` is allowed only on module-level declarations, and `private` on
  module-level declarations and on type members
  ([Private members](types.md#private-members)).
- `public` declarations are collected into the table the module returns. The
  table is created once at the end of module load.
- When a module finishes loading, the table of each type it exports (a
  `class` or `enum`, written as `public` or returned in its table) is
  read-only, as its `let` tables are ([Constant tables](variables.md#constant-tables)).
  Its instances and its `public var` values stay mutable; its statics,
  `static var` ones included, do not. An `extension` of such a type from
  another module raises the read-only error when it runs.
- A module may instead end with `return value`. A module cannot
  both declare `public` names and return a value.
- A module accesses a `public` name of another module through the module
  value, as in `Physics.step(dt)`, or through a selective import, which is
  shorthand for that access ([Method calls and plain calls](types.md#method-calls-and-plain-calls)).

Cost: parity with a module that builds and returns a table.

## `import` and `require`

- `import Name` binds `Name` to `require("Name")` at module load: the name
  must be a module the host registered. Files are imported with the string form.
  The tools type a host's module from the files its package lists
  ([Types of host modules](../toolchain/packages.md#types-of-host-modules)).
- `import "path" as Name` passes the path string, with the require-by-string
  rules: `./` and `../` are relative to the current file, and `@alias/...`
  uses an alias from `.torkrc`.
- `require(path)` remains callable directly, for paths computed at runtime.
- A module required again while it is still loading (a cycle) gives the
  cyclic importer a locked placeholder whose reads and writes raise "Cannot
  access (set) the exported field 'x' because it has a cyclic dependency on
  its requiring module"; when the module finishes, its public names are
  copied into the placeholder, which becomes the module value. A module that
  returns a value and is required while loading raises an error.
- The host resolves paths; the runtime itself has no file system
  ([Sandbox and interrupts](../embedding/sandbox.md)).

## A module's interface as a type

For the type checker, the name an import binds (`import "path" as Name` or
`import Name`) is also a type: the module's **interface**, its public
members, with each function called as a method of a value of the type. The
module value itself keeps its own type, whose functions are called plainly
through its name. An interface describes an object that offers the module's
API, such as a plugin, a test double, or a host's view of a running script:

```swift
import "./health" as Health          // public func damage(_ amount: Double) -> Bool

func hurt(_ target: Health) {        // any value offering Health's API
    target.damage(1)                 // a method call: target receives it
}
func lookup<T>(_ module: T.Type) -> T? { ... }
let h = lookup(Health)               // Health?: the module's name binds T to its interface
```

The interface of a module that is still loading (an import cycle) comes from
the annotations of its public declarations. Import aliases in those signatures
keep their interface types while the cycle loads; diagnostics do not depend
on which file is checked first. Nothing changes at runtime: the
annotations are erased, and a value of an interface type is whatever the
program or its host passes.

## Selective imports

`import Module.Member` makes only `Member` available as shorthand for
`Module.Member`. For example:

```swift
import Foundation.JSON
import Foundation.Set
let doc = JSON.decode("{}")
let items = Set([1, 2])
```

`import Module.{ A, b, C }` selects several members in one statement. It is
exactly the separate selections `import Module.A`, `import Module.b` and
`import Module.C`, and everything below applies to each name. The list is not
empty, may end with a comma, and may span lines:

```swift
import Foundation.{ JSON, Set }
import UIKit.{
    Button,
    Stack,
    Text,
}
```

The module is loaded at the import statement, once for all selections from
that root in a file. An explicit `import Module` shares that binding but
exposes the module name only at its own declaration. The selected member is
read on each use, not at import time: lazy loading and later changes to the
module table behave exactly as with qualified accesses. Calls preserve the
qualified expression's plain-call or method-call convention.

Selected names follow module-local visibility and shadowing rules and cannot
be reassigned. Members of their values can still be mutated normally.
When the member names a type, the selected name can also be used in type
annotations, as in `import Foundation.Date` followed by `let d: Date = Date(0)`.
A name the module declares only as a type, such as a `public typealias`, can
be selected too and is then usable only in type annotations: after
`import Routes.Leg`, `func walk(_ leg: Leg)`. Reading it as a value is the
same error as reading `Routes.Leg`.
A name selected twice, in one list or in two imports, is an error, as any other
redeclaration. Only one member segment is accepted (`import Module.A.B` is
not; a namespace's module is one segment, see [Sub-modules](#sub-modules)).
Aliases, selective string-path imports, wildcards, and `public` or
`private` imports are not supported.

The shorthand adds no runtime binding or wrapper; closures capture the root
module just as qualified accesses do. The REPL retains this shorthand across
entries without reading the member at its declaration.

## Sub-modules

A host may register a namespace: one name for several modules, such as a
package's `Store` with its modules `Cart` and `Money`. Selecting one
imports that module:

```swift
import Store.Money

let price: Money.Amount = Money.amount(250)
```

- `import Namespace.Module` binds `Module` as `import Module` would: its
  values, called plainly (`Money.amount(...)`), its types (`Money.Amount`), and
  its interface as a type
  ([A module's interface as a type](#a-modules-interface-as-a-type)).
- `import Namespace` binds the namespace, a value whose fields are its
  modules (`Store.Money.amount(...)`). A module's types are named through an
  import of that module.
- Namespaces do not nest, so a selection stays one segment.
- At run time this is a selective import like any other: `require("Store")`
  returns the namespace, and each use reads its `Money` field. A host that
  registers a namespace returns a table holding its modules, and tells the
  compiler its modules' names so that calls through them are plain
  ([Compiler](../embedding/c-api.md)).
- The tools learn a namespace from its package's `types:`
  ([Types of host modules](../toolchain/packages.md#types-of-host-modules)).

Cost: parity with a selective import of any module member.

## `.torkrc`

`.torkrc` is a JSON file applying to its directory and everything below it, merged with `.torkrc` files in parent
directories.

```json
{
    "aliases": { "game": "./src/game", "shared": "../shared" },
    "globals": ["Game", "Workspace"],
    "lint": { "UnusedLocal": "warning", "ShadowedLocal": "off" }
}
```

| Key | Meaning |
|---|---|
| `aliases` | `@alias` names for `import` and `require` |
| `globals` | extra global names the type checker and linter should treat as defined |
| `lint` | per-rule linter settings ([tork lint](../toolchain/lint.md)) |

There is no checking-mode key: checking modes are excluded.
