# examples: agent instructions

Small, complete programs that show how Tork is used: `common/` (shared framebuffer, 8x8 bitmap font, and in-window live Tork script editor for SDL3 hosts), `embed-c/` (minimal C host), `embed-game/` (userdata bindings and per-frame tasks), `embed-game-engine/` (12,000 cubes placed by one Tork function each frame, with live editing, native shapes, an SDL3 window, `--headless` mode and a WebAssembly build), `embed-gear-swarm/` (SDL3 + `--headless` + WebAssembly 2D arena game host with cooperative `Task` coroutines and mid-run hot-reload), `embed-obby/` (SDL3 + `--headless` + WebAssembly 3D blocky obstacle-course host with `Workspace`/`Part` userdata and `onTouched` async coroutines), `cli-tool/` (command-line program run with `tork run`).

## Rules for all work

- **Few, useful tests.** Every test must be able to catch a plausible, real bug. No tests for trivial code, no one-test-per-function, no snapshot tests. Extend an existing test before adding a file.
- **The docs come first.** `docs/` describes Tork as it is built. A change to the language, the runtime, the C API or a tool is confirmed by the owner and written into the relevant `docs/` page before the code changes. Never treat an unconfirmed choice as decided.
- **Original code only.** Nothing from another language's implementation is copied, translated, compiled or linked into Tork.
- **Generated files go under the root `build/`.** Builds, tests and tools never write next to sources.

## Focus

- Each example is complete, idiomatic and as small as it can be while showing its point.
- Each example has a README.md with the exact command to build and run it.
- Every example is built (and run, where it can be) by the build, so it never goes stale.
- Hosts use only libtork's and the batteries' public headers.

## Forbidden

- Features, APIs or commands not described in docs/ (there is no `tork build --exe` yet).
- Copying other languages' examples.
- Example-only helpers in libtork, batteries or toolchain.

Docs: docs/embedding/, docs/language/, docs/toolchain/.
