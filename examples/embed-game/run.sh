#!/bin/sh
# Build and run the embed-game example (all generated files stay under build/).
set -eu

DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
OUT="$ROOT/build/make/examples"

make -C "$ROOT/libtork" all >/dev/null
mkdir -p "$OUT"
${CC:-cc} -std=c99 -O2 -I"$ROOT/libtork/include" \
    "$DIR/game.c" "$ROOT/build/make/libtork/libtork.a" -lm \
    -o "$OUT/embed-game"

cd "$DIR"
exec "$OUT/embed-game" "${1:-game.tork}"
