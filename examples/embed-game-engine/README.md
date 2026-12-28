# embed-game-engine

12,000 cubes, and a Tork script that says where each one goes. The host calls
the script's `place(i, n, t)` for every cube, every frame, and springs carry the
cubes there, so a new script turns one shape into the next. Edit the script
while it runs, or switch the shapes to native code.

```sh
./run.sh                 # SDL3 window with a live editor
./run.sh --aot           # the same, with the shapes also compiled to native code
./run.sh --headless      # load, draw and edit every shape, without a window
./run.sh --wasm          # the web module: engine.js, engine.wasm and shapes.js
```

Everything is built under `build/`. The window needs SDL3 (`brew install sdl3`),
and the web module needs Emscripten. `--headless --aot` also checks that native
code puts every cube exactly where the interpreter puts it.

## In the window

- Drag to turn, click to throw the cubes outward, use the wheel to zoom.
  **Space** pauses and **F1** hides the editor.
- **Run** (`Ctrl+R` or `Cmd+R`) loads the script as it is in the editor, and
  **Save** also writes the file. A file saved by another editor reloads by itself.
- **Next** opens the next shape, and **Native** switches between the interpreter
  and native code (with `--aot`). An edited script runs in the interpreter.

## A shape

A script is a whole program with one public function:

```swift
import Engine
import Math

Engine.paint(
    cube: Vector(1, 0.32, 0.04),
    glow: Vector(1, 0.86, 0.45),
    sky: Vector(0.075, 0.062, 0.056)
)

public func place(
    _ i: Double, n: Double, t: Double
) -> Vector {
    let a = i / n * 6.28319 + t
    let spot = Vector(Math.cos(a) * 3, 0, Math.sin(a) * 3)
    return spot
}
```

## What it shows

- **A script that can't break the host** (`host.c`). A new script runs in its own
  state and replaces the old one only after it has placed every cube. An
  interrupt callback stops one that never ends, and `heap_limit` caps its memory.
- **A typed host module.** `Engine/types.tork` declares `Engine.paint`, so
  `tork check` checks the shapes.
- **Native code behind the same interface.** `run.sh --aot` compiles
  `Sources/Shapes` with `tork build --aot --emit-header`. The host then calls
  `tork_gear_place(i, n, t)` as a plain C function that returns a `tka_Vec3`.
- **One host, three programs.** `world.c` (springs and camera) and `host.c` are
  shared by the window (`main.c`, `render.c`) and the web page (`web.c`), which
  draws the cubes with WebGL.
