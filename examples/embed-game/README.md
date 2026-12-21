# embed-game

A game host. `game.c` shows the three things a game needs:

- **Userdata bindings.** Entities are tagged userdata. The tag's metatable
  reads `x`, `y` and `name` straight from the C struct and gives the method
  `move`.
- **A host module.** `Game` is registered with `tkL_registermodule`, so the
  script writes `import Game` and its calls are plain ([docs/language/types.md](../../docs/language/types.md#method-calls-and-plain-calls)).
- **Per-frame tasks.** Each frame calls the script's `update(dt)`, then
  `tk_taskstep` with the game time. A `Task` that sleeps wakes on that
  clock ([docs/library/task.md](../../docs/library/task.md)).

Quick start:

```
./run.sh
```

Or manually from the repository root, after `make`:

```
cc -std=c99 -O2 -Ilibtork/include examples/embed-game/game.c build/make/libtork/libtork.a -lm -o build/make/examples/embed-game
cd examples/embed-game && ../../build/make/examples/embed-game game.tork
```

It prints:

```
frame 6: wave 1, enemy at 8.8
frame 11: wave 2, enemy at 7.8
frame 16: wave 3, enemy at 6.8
player reached 6.4
```
