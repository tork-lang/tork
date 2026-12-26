# embed-gear-swarm

A playable **Gear Swarm** 2D arena survival game driven by `libtork` and the
`Math` battery. Running `./run.sh` opens an interactive SDL3 window with the
live Tork script editor side by side (falling back to `--headless` when SDL3
is not installed).

- **Cooperative `Task` coroutines** drive weapon firing cadence and escalating
  enemy wave spawns (`await Task.sleep(...)`), stepped each frame by
  `tk_taskstep`.
- **Mid-run transactional hot-reload**: edit `shots`, `pierce`, `fireDelay`,
  orbitals, or `onLevelUp` in the in-window editor (or externally on disk) and
  press `Cmd/Ctrl+R` or click **Run ^R**—your live score, HP, level, and active
  enemies survive while the new VM swaps in atomically.
- **Shared live editor**: uses `../common/live_editor.{h,c}` and
  `../common/sdl_editor.h` alongside `embed-game-engine` and `embed-obby`.

## Build and run

```sh
./run.sh                 # Interactive SDL3 window + live Tork editor
./run.sh --headless      # Deterministic headless simulation + hot-reload check
./run.sh --wasm          # Build WebAssembly module into build/make/examples/wasm/
```

## Controls (SDL3 window)

- **WASD / Arrows** — move your core (when the arena is focused)
- **Mouse** — aim (auto-locks nearest enemy when outside the arena)
- **Space / Left-click** — Phase Dash
- **R / P** — restart run / pause
- **F1** — toggle the live script editor
- **Cmd/Ctrl+R** or **Cmd/Ctrl+Enter** — hot-reload mid-run
- **Cmd/Ctrl+S** — save `swarm.tork` and hot-reload
- **Esc** — quit

## Type-check the script

```sh
../../build/make/toolchain/tork check --effects=strict swarm.tork
```
