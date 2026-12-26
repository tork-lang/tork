#!/bin/sh
# Build and run the embed-gear-swarm arena demo (all generated files stay under build/).
# Modes:
#   ./run.sh                    Interactive SDL3 window + in-game editor (falls back to headless)
#   ./run.sh --headless         Deterministic headless simulation + hot-reload check
#   ./run.sh --aot              Build & run native AOT C99 version (desktop or --headless --aot)
#   ./run.sh --wasm [--aot]     Build WebAssembly module into build/make/examples/wasm/
#   ./run.sh --wasm [--aot] --out D
#                               Build WebAssembly module and copy swarm.{js,wasm} into D
set -eu

DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
OUT="$ROOT/build/make/examples"
TORK="$ROOT/build/make/toolchain/tork"

if [ "${1:-}" = "--wasm" ]; then
    shift
    WASM_AOT=0
    if [ "${1:-}" = "--aot" ]; then
        WASM_AOT=1
        shift
    fi
    if ! command -v emcc >/dev/null 2>&1; then
        echo "embed-gear-swarm: emcc (Emscripten) is required for --wasm builds" >&2
        exit 1
    fi
    WASM_BUILD="$ROOT/build/make/wasm"
    WASM_OUT="$OUT/wasm"
    mkdir -p "$WASM_OUT"
    if [ "$WASM_AOT" -eq 1 ]; then
        make -C "$ROOT" all >/dev/null
        AOT_DIR="$WASM_BUILD/swarm-aot-c"
        mkdir -p "$AOT_DIR"
        (cd "$DIR" && "$TORK" build --aot -O 2 --interrupts=off --kind lib \
            --extern-header swarm_extern.h --emit-c "$AOT_DIR" swarm.tork >/dev/null)
        make -C "$ROOT/libtork" CC=emcc AR=emar \
            CFLAGS="-O2 -fwasm-exceptions -DTORK_NO_COMPILER" \
            BUILD="$WASM_BUILD/libtork-aot" all >/dev/null
        make -C "$ROOT/batteries" CC=emcc AR=emar \
            CFLAGS="-O2 -fwasm-exceptions" \
            BUILD="$WASM_BUILD/batteries" \
            NATIVE_EMBED="$WASM_BUILD/libtork-aot/tools/embed" \
            "$WASM_BUILD/batteries/libtork_math.a" >/dev/null
        emcc -std=c99 -Wall -Wextra -pedantic -O2 -fwasm-exceptions \
            -DTORK_AOT_SWARM -DTORK_NO_COMPILER \
            -sSUPPORT_LONGJMP=wasm \
            -sMODULARIZE=1 -sEXPORT_NAME=createTorkSwarm \
            -sALLOW_MEMORY_GROWTH=0 -sINITIAL_MEMORY=25165824 \
            -sFILESYSTEM=0 -sENVIRONMENT=web,node \
            -sEXPORTED_RUNTIME_METHODS=cwrap,UTF8ToString,HEAPF32 \
            -I"$DIR" -I"$AOT_DIR" \
            -I"$ROOT/libtork/include" -I"$ROOT/libtork/src/vm" -I"$ROOT/libtork/src/bytecode" \
            -I"$ROOT/toolchain/native/runtime" -I"$ROOT/batteries/math/include" \
            "$DIR/swarm.c" "$AOT_DIR/mod_000.c" "$ROOT/toolchain/native/runtime/tork_aot_rt.c" \
            "$WASM_BUILD/libtork-aot/libtork.a" "$WASM_BUILD/batteries/libtork_math.a" \
            -o "$WASM_OUT/swarm.js"
        echo "built AOT $WASM_OUT/swarm.js and $WASM_OUT/swarm.wasm"
    else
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
    fi
    if [ "${1:-}" = "--out" ] && [ -n "${2:-}" ]; then
        mkdir -p "$2"
        cp "$WASM_OUT/swarm.js" "$WASM_OUT/swarm.wasm" "$2/"
        echo "copied swarm.js and swarm.wasm to $2"
    fi
    exit 0
fi

USE_AOT=0
HEADLESS=0
SCRIPT="swarm.tork"
for arg in "$@"; do
    case "$arg" in
        --aot) USE_AOT=1 ;;
        --headless) HEADLESS=1 ;;
        *) SCRIPT="$arg" ;;
    esac
done

make -C "$ROOT/libtork" all >/dev/null
make -C "$ROOT/batteries" all >/dev/null
mkdir -p "$OUT"

if [ "$USE_AOT" -eq 1 ]; then
    make -C "$ROOT/toolchain" all >/dev/null
    AOT_DIR="$OUT/swarm-aot-c"
    mkdir -p "$AOT_DIR"
    (cd "$DIR" && "$TORK" build --aot -O 2 --interrupts=off --kind lib \
        --extern-header swarm_extern.h --emit-c "$AOT_DIR" "$SCRIPT" >/dev/null)
    if [ "$HEADLESS" -eq 0 ] && command -v pkg-config >/dev/null 2>&1 && pkg-config --exists sdl3; then
        # shellcheck disable=SC2046
        ${CC:-cc} -std=c99 -Wall -Wextra -pedantic -Werror -O3 -DTORK_AOT_SWARM \
            -I"$DIR" -I"$AOT_DIR" -I"$ROOT/libtork/include" -I"$ROOT/libtork/src/vm" \
            -I"$ROOT/libtork/src/bytecode" -I"$ROOT/toolchain/native/runtime" \
            -I"$ROOT/batteries/math/include" -I"$ROOT/examples/common" \
            $(pkg-config --cflags sdl3) \
            "$DIR/swarm.c" "$DIR/desktop.c" "$ROOT/examples/common/live_editor.c" "$AOT_DIR/mod_000.c" \
            "$ROOT/build/make/native/libtork_aot.a" "$ROOT/build/make/libtork/libtork.a" \
            "$ROOT/build/make/batteries/libtork_math.a" \
            $(pkg-config --libs sdl3) -lm \
            -o "$OUT/embed-gear-swarm-aot"
        cd "$DIR"
        exec "$OUT/embed-gear-swarm-aot" "$SCRIPT"
    else
        ${CC:-cc} -std=c99 -Wall -Wextra -pedantic -Werror -O3 -DENGINE_HEADLESS -DTORK_AOT_SWARM \
            -I"$DIR" -I"$AOT_DIR" -I"$ROOT/libtork/include" -I"$ROOT/libtork/src/vm" \
            -I"$ROOT/libtork/src/bytecode" -I"$ROOT/toolchain/native/runtime" \
            -I"$ROOT/batteries/math/include" \
            "$DIR/swarm.c" "$AOT_DIR/mod_000.c" \
            "$ROOT/build/make/native/libtork_aot.a" "$ROOT/build/make/libtork/libtork.a" \
            "$ROOT/build/make/batteries/libtork_math.a" \
            -lm -o "$OUT/embed-gear-swarm-aot-headless"
        cd "$DIR"
        exec "$OUT/embed-gear-swarm-aot-headless" --headless "$SCRIPT"
    fi
fi

if [ "$HEADLESS" -eq 0 ] && command -v pkg-config >/dev/null 2>&1 && pkg-config --exists sdl3; then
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
    if [ "$HEADLESS" -eq 0 ]; then
        echo "embed-gear-swarm: SDL3 not found via pkg-config; running headless demo" >&2
    fi
    ${CC:-cc} -std=c99 -Wall -Wextra -pedantic -Werror -O2 -DENGINE_HEADLESS \
        -I"$ROOT/libtork/include" -I"$ROOT/batteries/math/include" \
        "$DIR/swarm.c" "$ROOT/build/make/libtork/libtork.a" "$ROOT/build/make/batteries/libtork_math.a" \
        -lm -o "$OUT/embed-gear-swarm-headless"
    cd "$DIR"
    exec "$OUT/embed-gear-swarm-headless" --headless "$SCRIPT"
fi
