#!/bin/sh
# Build and run the embed-gear-swarm arena demo (all generated files stay under build/).
# Modes:
#   ./run.sh                 Interactive SDL3 window + in-game editor (falls back to headless)
#   ./run.sh --headless      Deterministic headless simulation + hot-reload check
#   ./run.sh --wasm          Build WebAssembly module into build/make/examples/wasm/
#   ./run.sh --wasm --out D  Build WebAssembly module and copy swarm.{js,wasm} into D
set -eu

DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
OUT="$ROOT/build/make/examples"

if [ "${1:-}" = "--wasm" ]; then
    shift
    if ! command -v emcc >/dev/null 2>&1; then
        echo "embed-gear-swarm: emcc (Emscripten) is required for --wasm builds" >&2
        exit 1
    fi
    WASM_BUILD="$ROOT/build/make/wasm"
    WASM_OUT="$OUT/wasm"
    mkdir -p "$WASM_OUT"
    make -C "$ROOT/libtork" CC=emcc AR=emar \
        CFLAGS="-O2 -fwasm-exceptions" \
        BUILD="$WASM_BUILD/libtork" all >/dev/null
    make -C "$ROOT/batteries" CC=emcc AR=emar \
        CFLAGS="-O2 -fwasm-exceptions" \
        BUILD="$WASM_BUILD/batteries" \
        NATIVE_EMBED="$WASM_BUILD/libtork/tools/embed" \
        "$WASM_BUILD/batteries/libtork_math.a" >/dev/null
    emcc -std=c99 -Wall -Wextra -pedantic -Werror -O2 -fwasm-exceptions \
        -sSUPPORT_LONGJMP=wasm \
        -sMODULARIZE=1 -sEXPORT_NAME=createTorkSwarm \
        -sALLOW_MEMORY_GROWTH=0 -sINITIAL_MEMORY=25165824 \
        -sFILESYSTEM=0 -sENVIRONMENT=web,node \
        -sEXPORTED_RUNTIME_METHODS=cwrap,UTF8ToString,HEAPF32 \
        -I"$ROOT/libtork/include" -I"$ROOT/batteries/math/include" \
        "$DIR/swarm.c" "$WASM_BUILD/libtork/libtork.a" "$WASM_BUILD/batteries/libtork_math.a" \
        -o "$WASM_OUT/swarm.js"
    echo "built $WASM_OUT/swarm.js and $WASM_OUT/swarm.wasm"
    if [ "${1:-}" = "--out" ] && [ -n "${2:-}" ]; then
        mkdir -p "$2"
        cp "$WASM_OUT/swarm.js" "$WASM_OUT/swarm.wasm" "$2/"
        echo "copied swarm.js and swarm.wasm to $2"
    fi
    exit 0
fi

make -C "$ROOT/libtork" all >/dev/null
make -C "$ROOT/batteries" all >/dev/null
mkdir -p "$OUT"

if [ "${1:-}" != "--headless" ] && command -v pkg-config >/dev/null 2>&1 && pkg-config --exists sdl3; then
    # shellcheck disable=SC2046
    ${CC:-cc} -std=c99 -Wall -Wextra -pedantic -Werror -O2 \
        -I"$ROOT/libtork/include" -I"$ROOT/batteries/math/include" -I"$ROOT/examples/common" \
        $(pkg-config --cflags sdl3) \
        "$DIR/swarm.c" "$DIR/desktop.c" "$ROOT/examples/common/live_editor.c" \
        "$ROOT/build/make/libtork/libtork.a" "$ROOT/build/make/batteries/libtork_math.a" \
        $(pkg-config --libs sdl3) -lm \
        -o "$OUT/embed-gear-swarm"
    cd "$DIR"
    if [ "$#" -eq 0 ]; then
        exec "$OUT/embed-gear-swarm" swarm.tork
    else
        exec "$OUT/embed-gear-swarm" "$@"
    fi
else
    if [ "${1:-}" != "--headless" ]; then
        echo "embed-gear-swarm: SDL3 not found via pkg-config; running headless demo" >&2
    else
        shift
    fi
    ${CC:-cc} -std=c99 -Wall -Wextra -pedantic -Werror -O2 -DENGINE_HEADLESS \
        -I"$ROOT/libtork/include" -I"$ROOT/batteries/math/include" \
        "$DIR/swarm.c" "$ROOT/build/make/libtork/libtork.a" "$ROOT/build/make/batteries/libtork_math.a" \
        -lm -o "$OUT/embed-gear-swarm-headless"
    cd "$DIR"
    exec "$OUT/embed-gear-swarm-headless" --headless "${1:-swarm.tork}"
fi
