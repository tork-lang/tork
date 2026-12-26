# embed-obby

A playable **Tork Obby** 3D blocky obstacle course driven by `libtork` and the
`Math` battery. Running `./run.sh` opens an interactive SDL3 window with a
Z-buffered 3D blocky software renderer and the live Tork script editor side by
side (falling back to `--headless` when SDL3 is not installed).

- **Roblox-style `Workspace` & `Part` bindings**: `Workspace.addPart(...)`,
  `Part.onTouched { (pl) async in ... }`, `Player` movement/jump/checkpoint
  userdata, and strict `WorldWrite` effect annotations in `Workspace/types.tork`.
- **Async hazards & moving parts**: disappearing bridge tiles (`await Task.sleep`),
  boost pads, spinning laser sweeper, moving elevator, coins, checkpoints, and
  golden finish trophy—all scripted in `obby.tork`.
- **Shared live editor**: uses `../common/live_editor.{h,c}` and
  `../common/sdl_editor.h` alongside `embed-game-engine` and `embed-gear-swarm`.

## Build and run

```sh
./run.sh                 # Interactive SDL3 window + live Tork editor
./run.sh --headless      # Deterministic headless simulation + hot-reload check
./run.sh --wasm          # Build WebAssembly module into build/make/examples/wasm/
```

## Controls (SDL3 window)

- **WASD / Arrows** — move relative to camera (when the viewport is focused)
- **Space** — jump / double-jump
- **Left-drag / Q & E** — orbit camera · **Scroll** — zoom
- **R / P** — respawn at checkpoint / pause
- **F1** — toggle the live script editor
- **Cmd/Ctrl+R** or **Cmd/Ctrl+Enter** — reload course
- **Cmd/Ctrl+S** — save `obby.tork` and reload
- **Esc** — quit

## Type-check the script

```sh
../../build/make/toolchain/tork check --effects=strict obby.tork
```
