<div align="center">

# Tork

**Small to embed. Fast to run.**

A scripting language for games, apps, and tools, with Swift-inspired syntax and a pure C99 runtime.

[Website](https://tork-lang.org) · [Playground](https://tork-lang.org/playground.html) · [Install](#install) · [Embed](#embed-tork) · [Docs](docs/README.md) · [Examples](examples/)

https://github.com/user-attachments/assets/5e227720-a25c-49ba-8573-f20d49588aef

</div>

Tork lets you put the rules of your game or application in scripts. Your host
decides which functions and data those scripts can access. The language is
dynamically typed, and you can check types, effects, and contracts before you run.

**[Try Gear Swarm in your browser](https://tork-lang.org/demo.html)**. Change
`shots` from `2` to `7` and reload the script. Your next volley fires seven
projectiles, and you keep your score.

## What it is

- **Write expressive scripts.** Use [classes, enums, pattern matching, and optionals](docs/language/README.md)
  to model game state. Schedule work across frames with [`async` and `await`](docs/library/task.md).
- **Embed two files.** Add `tork.c` and `tork.h` to your project. The core has
  no external dependencies. Choose which libraries to include, or ship
  precompiled scripts and leave out the compiler.
- **Compile to native code.** [`tork build --aot`](docs/toolchain/aot.md) turns
  scripts into portable C99 for executables, libraries, WebAssembly, iOS,
  Android, and console projects. Use the same scripts interpreted with live
  reload while you develop, and native when you ship.
- **Set boundaries.** Cap memory per runtime, interrupt long-running scripts,
  and use [effects and contracts](docs/language/attributes-effects-contracts.md)
  to catch invalid calls before deployment.
- **Check a fix before applying it.** Editors and coding agents can ask
  [`tork check`](docs/toolchain/check.md) for a JSON explanation, then verify
  a proposed patch in memory without changing files.

The [benchmark suite](https://github.com/tork-lang/tork-benchmarks/blob/main/results.md)
compares interpreted Tork, Lua, and Luau on 32 workloads, and native Tork with
Luau, LuaJIT, Swift, Python, and Blood on 15.

## Install

Download a [prebuilt CLI](https://github.com/tork-lang/tork/releases) or use
the installer for your platform.

**macOS and Linux** (arm64, x64)

```sh
curl -fsSL https://raw.githubusercontent.com/tork-lang/tork/main/scripts/install.sh | sh
```

**Windows** (PowerShell, x64)

```powershell
irm https://raw.githubusercontent.com/tork-lang/tork/main/scripts/install.ps1 | iex
```

Release downloads include platform archives, checksums in `SHA256SUMS.txt`,
and the two-file C distribution.

## Run your first script

Save this as `score.tork`, or paste it into the [Playground](https://tork-lang.org/playground.html).

```swift
func awardBonus(_ scores: [String: Double], player: String) -> Double {
    let score = scores[player] ?? 0
    return score + 10
}

let scores = ["Sam": 30]
print(awardBonus(scores, player: "Sam")) // 40
print(awardBonus(scores, player: "Ada")) // 10
```

A missing key returns `nil`. The `??` operator gives Ada a starting score of
zero, so she gets the same ten-point bonus as Sam.

```sh
tork check score.tork
tork run score.tork
```

Run `tork` on its own to open the REPL. The [toolchain](docs/toolchain/README.md)
also includes a formatter, linter, test runner, benchmarks, package support,
documentation generator, language server, and debugger.

## Embed Tork

Start with the [minimal C host](examples/embed-c/README.md). It exposes a C
function to a script, then calls a function the script defines. The
[embedding guide](docs/embedding/README.md) covers the C API and runtime
configuration.

| Example | What it demonstrates |
|---|---|
| [Game loop](examples/embed-game/README.md) | Bind native objects and advance script tasks each frame. |
| [Gear Swarm](examples/embed-gear-swarm/README.md) | Reload weapon and enemy logic during a live game. |
| [3D engine](examples/embed-game-engine/README.md) | Shape 12,000 cubes with a script you edit while they move. |
| [Tork Obby](examples/embed-obby/README.md) | Trigger scripted events when a player touches a platform. |
| [CLI tool](examples/cli-tool/README.md) | Build a command-line program in Tork. |

### Running and shipping scripts

Your host sets up the [sandbox](docs/embedding/sandbox.md) for scripts
compiled from source. **Treat bytecode like native code. Only load it from
trusted sources.**

For release builds, you can strip debug information, shorten internal names,
encrypt bytecode at rest, and keep a separate symbol map to decode crash
reports. See [release hardening](docs/toolchain/build.md#release-hardening).

## Build and run

From the repository root, build the CLI and run the test suite with Make.

```sh
make
build/make/toolchain/tork --version
make test
```

To build with CMake, run `cmake -S . -B build/cmake && cmake --build build/cmake`.
Both build systems write their output under `build/`.

## Repository

| Folder | Contents |
|---|---|
| `libtork/` | [Runtime, standard library, task scheduler, and compiler](libtork/README.md) |
| `batteries/` | [Optional libraries](docs/batteries/README.md) including Math, Concurrency, Foundation, IO, System, Testing, Logging, and Inspect |
| `hosts/` | [`torkhost`](docs/toolchain/aot.md), a host library that mixes native and hot-reloaded modules |
| `toolchain/` | the `tork` command, type checker, and ahead-of-time compiler |
| `tests/` | conformance, unit, toolchain and fuzz suites |
| `examples/` | example programs and C hosts |
| `skills/` | [Tork skill for coding agents](skills/tork/SKILL.md) |
| `scripts/` | cross-platform CLI installer scripts (`install.sh`, `install.ps1`) |
| `docs/` | [Documentation index](docs/README.md) |

### Related repositories

- Website & Playground: [tork-lang.org](https://tork-lang.org) ([tork-lang/tork.github.io](https://github.com/tork-lang/tork.github.io))
- VS Code extension: [Marketplace](https://marketplace.visualstudio.com/items?itemName=tork.tork) ([tork-lang/tork-vscode](https://github.com/tork-lang/tork-vscode))
- Benchmarks: [tork-lang/tork-benchmarks](https://github.com/tork-lang/tork-benchmarks)

## License

Tork is available under the [Apache License 2.0](LICENSE). See [NOTICE](NOTICE) for attribution.
