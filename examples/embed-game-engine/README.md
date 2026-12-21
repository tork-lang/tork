# embed-game-engine

A real-time 3D demo host with an in-game live Tork script editor, file-save
hot-reload, built-in `Vector` userdata bindings, and a pure-C99 Z-buffered 3D
software rasterizer on SDL3.

It demonstrates:

- **Typed host module with effects.** `Package.tork` points `tork check` to
  `Engine/types.tork`, declaring `effect WorldWrite` / `effect CameraWrite`
  and `Engine.Entity` so `scene.tork` is statically checked with zero errors.
- **Native `Vector` properties.** Entities expose `position`, `rotation`,
  `scale`, `color` and `name` via tagged userdata (`__index` / `__newindex`)
  plus `move`, `rotate` and `remove` methods.
- **In-game live editor & safe hot-reload.** Edit `scene.tork` directly inside
  the window (or in any external editor) to add meshes, change positions, colors
  or animation logic while the 3D scene keeps running. Syntax or runtime errors
  are shown in the status bar without crashing the host.
- **Headless verification mode.** Pass `--headless [frames]` (or compile with
  `-DENGINE_HEADLESS` without SDL3) to run deterministic simulation +
  hot-reload + software rasterization checks in CI and `make examples`.
- **WebAssembly mode.** Compile the same C99 core with Emscripten (`emcc`) to
  run the 3D software rasterizer and live Tork hot-reload directly in a browser
  (powers the live demo on [tork-lang.org](https://tork-lang.org/demo.html)).

## Build and run (interactive 3D + in-game editor, requires SDL3)

Quick start (auto-detects SDL3 via `pkg-config`, falling back to headless mode if absent):

```sh
./run.sh
```

Or manually from the repository root, after `make`:

```sh
cc -std=c99 -O2 -Ilibtork/include -Ibatteries/math/include \
  $(pkg-config --cflags sdl3) \
  examples/embed-game-engine/*.c \
  build/make/libtork/libtork.a build/make/batteries/libtork_math.a \
  $(pkg-config --libs sdl3) -lm -o build/make/examples/embed-game-engine

cd examples/embed-game-engine && ../../build/make/examples/embed-game-engine scene.tork
```

### Controls

- **In-game editor (right pane):** click or drag to place/select text;
  **Shift+Arrows / Shift+Home / Shift+End / Shift+PageUp/Down / Shift+Click**
  to select (**Option+Arrows** jumps by word, **Cmd+Left/Right** jumps to line
  start/end); **Cmd/Ctrl+A / C / X / V** for select-all, copy, cut and paste;
  **Cmd/Ctrl+R** (or `[Run]`) hot-reloads the 3D scene; **Cmd/Ctrl+S** (or
  `[Save]`) writes `scene.tork` to disk and reloads; click **`[+Cube]`**,
  **`[+Pyr]`**, **`[+Sphere]`** to append a new `Engine.spawn(...)` call and
  run immediately; **`[Reset]`** restores the saved file.
- **3D viewport (left pane):** drag left mouse to orbit camera, scroll wheel to
  zoom, **WASD / Q / E** to pan/elevate (when viewport is focused), **Space**
  to pause/resume simulation, **F1** to hide/show the editor pane.
- **External editing:** saving `scene.tork` in another editor automatically
  refreshes the in-game buffer and reloads the 3D scene.

## Build and run (headless, no SDL3 required)

```sh
cc -std=c99 -O2 -DENGINE_HEADLESS -Ilibtork/include -Ibatteries/math/include \
  examples/embed-game-engine/*.c \
  build/make/libtork/libtork.a build/make/batteries/libtork_math.a \
  -lm -o build/make/examples/embed-game-engine-headless

cd examples/embed-game-engine && ../../build/make/examples/embed-game-engine-headless --headless scene.tork
```

## Build for WebAssembly (requires Emscripten)

Builds `build/make/examples/wasm/engine.js` and `engine.wasm` with no SDL3 or
WebGL dependency (pure C99 software rasterizer rendered to an HTML5 `<canvas>`):

```sh
./run.sh --wasm
```

Pass `--out <dir>` to copy the built `engine.js` and `engine.wasm` artifacts
into another directory (such as a local checkout of `tork-lang/tork.github.io`):

```sh
./run.sh --wasm --out ../tork.github.io/demo
```
