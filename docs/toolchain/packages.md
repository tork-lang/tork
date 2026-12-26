# Packages

A package is a folder with a manifest, sources and tests, like a Swift
package:

```
greet/
├── Package.tork            manifest: name, products, dependencies
├── .torkrc                 aliases, lint rules
├── Sources/
│   ├── greet/              executable product
│   │   └── main.tork
│   └── GreetCore/          library product
│       └── greeting.tork
└── Tests/
    └── GreetCoreTests/
        └── greeting_test.tork
```

```swift
// Package.tork
let package = Package(
    name: "greet",
    products: [
        .executable(name: "greet", targets: ["greet"]),
        .library(name: "GreetCore", targets: ["GreetCore"]),
    ],
    dependencies: [],
    targets: [
        .executable(name: "greet", dependencies: ["GreetCore"]),
        .library(name: "GreetCore"),
        .test(name: "GreetCoreTests", dependencies: ["GreetCore"]),
    ]
)
```

The manifest is Tork code evaluated in a sandbox (`tk_sandbox`) with no
batteries, `print` suppressed, a memory limit and an execution timeout, so it
cannot touch the file system, corrupt tool stdout streams or hang the
toolchain. Package, target and product names must be plain single-segment
names (no `/`, `\`, `..` or NUL bytes), and `types:` paths must stay within
the package's folder.

## Layout

A package's files:

| Path | Contents |
|---|---|
| `Package.tork` | the manifest |
| `.torkrc` | aliases and lint rules for the package ([.torkrc](../language/modules.md#torkrc)) |
| `Sources/<target>/` | an executable or library target's `.tork` files |
| `Tests/<target>/` | a test target's `.tork` files |
| `Benchmarks/` | benchmark files for `tork bench` ([tork bench](test.md#tork-bench)) |
| `.build/` | everything `tork` writes for the package |

Commands find the package in the current directory.

## The manifest

`Package.tork` runs in a state with the standard library only and no
`require`. Its global `Package` takes the package's `name:`, then
`products:`, `dependencies:`, `targets:` and `types:`, each of which may be
left out ([Argument labels](../language/functions.md#argument-labels)).
Products, dependencies and targets are enum case values
([Implicit member expressions](../language/types.md#implicit-member-expressions)):

| Value | Meaning |
|---|---|
| `.executable(name: n, targets: [t])` | a product: an executable built from target `t` |
| `.library(name: n, targets: [t, ...])` | a product: a library of those targets |
| `.package(path: p)` | a dependency: the package in the folder `p`, relative to this one's ([Dependencies](#dependencies)) |
| `.executable(name: n, dependencies: [...], mode: .aot\|.hybrid)` | a target in `Sources/n/` with a `main.tork`; optional `mode:` selects AOT or hybrid VM hot-reload in `--aot --debug` builds |
| `.library(name: n, dependencies: [...], mode: .aot\|.hybrid)` | a target in `Sources/n/`; optional `mode:` defaults to `.aot` |
| `.test(name: n, dependencies: [...])` | a target in `Tests/n/` |

An unknown case, an unknown `mode:`, a target whose folder is missing, a
dependency on a target that does not exist or a cycle among dependencies is an
error that names the manifest. In `--aot --debug` builds, `.aot` targets
compile to native C99 while `.hybrid` targets stay hot-reloadable inside the
same `tk_State` via `torkhost`. In `--aot --release` builds, all targets
compile to locked native C99 with zero `.tkb` bytecode payload.

## Dependencies

```swift
// timer/Package.tork
let package = Package(
    name: "timer",
    products: [.executable(name: "timer", targets: ["timer"])],
    dependencies: [.package(path: "../uikit")],
    targets: [.executable(name: "timer")],
)
```

- `.package(path: p)` is the package in the folder `p`, relative to this
  package's folder; the folder must have a `Package.tork`. A dependency is
  named by its path only: nothing is downloaded and there are no versions.
- A dependency gives this package's files the modules its `types:` declares
  ([Types of host modules](#types-of-host-modules)), for `tork check` and
  the language server. A dependency's own dependencies are read too, and a
  package that several dependencies reach is read once.
- A missing folder or manifest, a cycle among packages, or two packages
  declaring the same module is an error that names the manifest.
- A dependency's targets are not part of this package: `tork run`,
  `tork test` and `tork build` load this package's own targets.

## Types of host modules

A module that a host registers, such as `UIKit` from a C library, has no
Tork source for the tools to read. The package that provides it says where
its types are, as a TypeScript package's `"types"` does:

```swift
// uikit/Package.tork
let package = Package(
    name: "UIKit",
    types: [
        UIKit: ["libuikit/tork/types.tork", "libuikit/tork/uikit.tork"],
    ],
)
```

- `types:` maps each module's name to its files, relative to the package's
  folder. The first is the module's definition file
  ([Definition files](check.md#definition-files)); the others are its Tork
  part, the code the host runs over the module's table, read as a battery's
  `.tork` files are. Only the listed files are read: no folder is searched.
- A module the host registers from Tork source, such as a package's script
  module, is `.source(path)` instead of a list:
  `types: [Navigation: .source("Scripts/navigation.tork")]`. The module's
  type is that file's interface, its `public` declarations or the value it
  returns, as for `import "path"` of the file
  ([A module's interface as a type](../language/modules.md#a-modules-interface-as-a-type)).
  The file is checked as an ordinary module: its own imports are relative
  to it, and its package is the nearest `Package.tork` above it.
- A definition file may import modules by name, to use their types:
  `import Engine.{ Component, Vector3 }` or `import Physics`. The names
  resolve from the definition's own package, wherever the module is
  imported, so that package must declare them or depend on the packages
  that do. A definition file cannot import a file by path.
- A definition file may declare host domain effects with `effect Name` and
  attach `@pure`, `@nothrow`, `@bounded`, `@effect(...)`, `@forbid(...)`,
  `@requires(...)`, and `@ensures(...)` to host functions, methods, and
  callback parameter types ([Attributes, effects and contracts](../language/attributes-effects-contracts.md)).
  Declared effects are exported with the module so importers can reference
  them in `@effect` and `@forbid`.
- A module may instead be a namespace of modules: a dictionary from each
  module's name to its files or `.source(path)`.

  ```swift
  types: [
      Store: [
          Cart: .source("Scripts/cart.tork"),
          Money: .source("Scripts/money.tork"),
      ],
  ]
  ```

  `import Store.Money` imports the module `Money` of `Store`, and
  `import Store` the namespace, whose fields are its modules
  ([Sub-modules](../language/modules.md#sub-modules)). Namespaces do not
  nest.
- In this package and in the packages that depend on it, `import UIKit` has
  the module's type: the definition file's declarations and the fields its
  Tork part adds. Elsewhere a host module is `Any`, as before.
- The files serve the tools only. At run time the host registers the
  module, with its own copy of its Tork part.
- A package may have `types:` and nothing else: its products and targets
  may be left out.
- A name that is one of the batteries, an empty list, a missing file or a
  value that is neither a list, `.source(path)` nor a namespace of those is
  an error that names the manifest.

## Modules

- A library target is one module named after the target. `import GreetCore`
  loads every `.tork` file in `Sources/GreetCore/`, in name order, and merges
  their public names into one frozen table. Files in subfolders are part of
  the target for relative imports but are not merged. A name made public by two files
  is an error, and so is a file that returns a value other than a table.
- Files of one target reach each other with relative imports
  (`import "./greeting" as Greeting`); each file is loaded once.
- An executable target's entry is `Sources/<target>/main.tork`; its top-level
  code is the program ([Standalone executables](README.md#standalone-executables)). Its other files are reached with
  relative imports.
- A target can import the library targets it depends on, the batteries, and
  paths through the aliases of the package's root `.torkrc`. Relative and
  aliased imports may not leave the package.

## Running

`tork run` with no file runs the package's executable product, or the one
named by its first argument when there are several. The rest of the arguments
are the program's (`CommandLine.arguments[1]` is the product name). It loads
the package as the bundle `tork build` would write, from memory.

## `tork new name`

Creates the folder `name` with a manifest, a `.torkrc` with no settings, an
executable target `name` whose `main.tork` prints a greeting from a library
target `<Name>Core` (the name with its first letter uppercased), and a test
target `<Name>CoreTests` with one test.
