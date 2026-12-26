# Tork

Tork is a small, fast, embeddable, dynamically typed scripting language with
a Swift-inspired syntax. Its core, `libtork`, is written from zero in pure C99.

Website & Playground: **[tork-lang.org](https://tork-lang.org)**

```swift
import Math
enum Shape {
    case circle(radius: Double)
    case rect(w: Double, h: Double)

    func area() -> Double {
        switch self {
        case .circle(let r): return Math.pi * r * r
        case .rect(let w, let h): return w * h
        }
    }
}

class Inventory {
    var items: [String: Double] = [:]

    func add(_ name: String, _ count: Double = 1) {
        items[name] = (items[name] ?? 0) + count
    }
}

let shapes = [Shape.circle(radius: 1), Shape.rect(w: 2, h: 3)]
for s in shapes {
    print("area: \(s.area())")
}

var bag = Inventory()
bag.add("apple", 3)
print("apples: \(bag.items["apple"] ?? 0)")
```

## What it is

- **A small dynamic core, Swift's spelling.** Tables, metatables, closures,
  coroutines, an incremental generational collector, sandboxing and
  interrupts ([docs/language](docs/language/README.md)). Classes, enums,
  `switch`, optionals, string interpolation and `async`/`await` compile to
  plain tables, closures and calls, at no extra cost.
- **Embeddable.** `libtork` is a drop-in core: the runtime, the standard
  library, the `task` scheduler and the compiler, as one C file and one
  header if you like. It has no dependencies, and every part beyond the
  runtime can be left out ([docs/embedding](docs/embedding/README.md)).
- **Ahead-of-time C99 compiler.** `tork build --aot` lowers Tork to portable
  C99 with automatic type/effect unboxing, `struct` value types and packed
  arrays, zero-annotation C host header calls (`--extern-header`),
  `@forbid(Alloc)` zero-GC enforcement, `--report=alloc` loop/escape/large-copy
  remarks, parallel SHA-256 shard caching, and C99/C11 host headers
  (`--emit-header`). Target kits and packagers (`tork targets`, `tork doctor`,
  `tork kit`) build native executables, static/shared libraries, macOS
  universal binaries, iOS XCFrameworks, Emscripten WebAssembly, and zero-POSIX
  C99 projects for consoles and custom engines, plus hybrid dev/release
  workflows and per-frame GC profiling via `hosts/torkhost`
  ([docs/toolchain/aot.md](docs/toolchain/aot.md)).
- **Safe and hardenable.** Host-controlled sandboxes (`tk_sandbox`,
  `tk_sandboxthread`, memory limits, interrupts), static `@pure`, `@nothrow`,
  `@bounded`, host `effect`/`@effect`/`@forbid` boundaries (including built-in
  `@forbid(Alloc)`), and erased `@requires`/`@ensures` contracts checked by
  `tork check`, plus release bytecode hardening (`--strip`, `--symbol-map`,
  `--mangle`, `--profile`, `--encrypt`) and compiler-free locked AOT releases
  (`--release` with `TORK_NO_COMPILER`)
  ([docs/toolchain/build.md](docs/toolchain/build.md#release-hardening)).
- **A full toolchain.** The `tork` command has a REPL, packages, bytecode
  bundles, a test runner, benchmarks, a formatter, a linter, a type checker
  (with `--json`, `--explain`, `--verify`, and `--stdio` for tools and coding
  agents), a language server (`tork lsp`), a documentation generator and a
  debugger (`tork debug --dap`) ([docs/toolchain](docs/toolchain/README.md)).
- **Batteries.** Optional libraries beyond the standard library: Math,
  Concurrency, Foundation, IO, System, Testing, Logging and Inspect
  ([docs/batteries](docs/batteries/README.md)).
- **Measured.** Performance is tracked against other languages in the
  companion benchmark suite,
  [tork-lang/tork-benchmarks](https://github.com/tork-lang/tork-benchmarks).

## Status

Tork 0.2.0 is the current release.

- **Platforms.** Built and tested in CI on **macOS** (arm64, x64), **Linux**
  (x64, arm64), and **Windows** (x64, MSVC). `libtork` also targets
  WebAssembly (used by the Playground on [tork-lang.org](https://tork-lang.org)).
- **Releases.** Prebuilt `tork` CLI binaries and the two-file `libtork`
  amalgamation are published on
  [GitHub Releases](https://github.com/tork-lang/tork/releases).
- **Compatibility.** There is no compatibility promise yet: the bytecode
  format, the C API and the language may change between versions.
- **Security.** Scripts compiled from source run in a sandbox the host
  sets up; bytecode is trusted like native code. Read
  [docs/embedding/sandbox.md](docs/embedding/sandbox.md) before running code
  you do not control.

## Install

Install a prebuilt `tork` binary from [GitHub Releases](https://github.com/tork-lang/tork/releases):

**macOS & Linux** (arm64, x64):

```sh
curl -fsSL https://raw.githubusercontent.com/tork-lang/tork/main/scripts/install.sh | sh
```

**Windows** (PowerShell, x64):

```powershell
irm https://raw.githubusercontent.com/tork-lang/tork/main/scripts/install.ps1 | iex
```

Each release also ships direct platform archives, `SHA256SUMS.txt`, and the
two-file `libtork` amalgamation (`tork.c` + `tork.h`).

For VS Code support, see [tork-lang/tork-vscode](https://github.com/tork-lang/tork-vscode).

## Build and run

```sh
make                                     # everything, into build/make/
build/make/toolchain/tork run file.tork  # run a program
build/make/toolchain/tork                # the REPL
make test                                # unit, conformance, toolchain, batteries and examples
```

CMake works too: `cmake -S . -B build/cmake && cmake --build build/cmake`.
Every generated file goes under `build/`.

To embed Tork, start with [libtork/README.md](libtork/README.md) and the
hosts in [examples/](examples): `embed-c` is a minimal host, `embed-game`
binds userdata and runs tasks per frame, `embed-game-engine` is a live-reloading
3D scripting host, `embed-gear-swarm` is a `Task`-driven 2D arena game host,
`embed-obby` is a 3D blocky obstacle-course host, and `cli-tool` is a program run with `tork run`.

## Repository

| Folder | Contents |
|---|---|
| `libtork/` | the drop-in core: runtime, standard library, `task`, compiler |
| `batteries/` | optional libraries (Math, Concurrency, Foundation, IO, System, Testing, Logging, Inspect) |
| `hosts/` | standard hybrid host library (`torkhost`) for combining AOT C modules and hot-reloadable VM modules in one `tk_State` |
| `toolchain/` | the `tork` command, static checker, AOT C99 compiler, target kits and packagers |
| `tests/` | conformance, unit, toolchain and fuzz suites |
| `examples/` | example programs and C hosts |
| `skills/` | bundled AI agent skill (`skills/tork/SKILL.md`) |
| `scripts/` | cross-platform CLI installer scripts (`install.sh`, `install.ps1`) |
| `docs/` | the documentation: start with [docs/README.md](docs/README.md) |

### Related repositories

- Website & Playground: [tork-lang.org](https://tork-lang.org) ([tork-lang/tork.github.io](https://github.com/tork-lang/tork.github.io))
- VS Code extension: [tork-lang/tork-vscode](https://github.com/tork-lang/tork-vscode)
- Benchmarks: [tork-lang/tork-benchmarks](https://github.com/tork-lang/tork-benchmarks)

## License

Tork is released under the Apache License 2.0: see [LICENSE](LICENSE) and
[NOTICE](NOTICE).
