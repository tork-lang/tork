#!/bin/sh
# Build tork (if needed) and run the cli-tool wordcount example.
set -eu

DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
TORK="$ROOT/build/make/toolchain/tork"

make -C "$ROOT" all >/dev/null

cd "$DIR"
if [ "$#" -eq 0 ]; then
    exec "$TORK" run wordcount.tork --top 3 sample.txt
else
    exec "$TORK" run wordcount.tork "$@"
fi
