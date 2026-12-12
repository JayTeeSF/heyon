#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-parallel-streams-product-lanes
CACHE="${JYT_COMPILER_BUILD_DIR:-$ROOT/build/selfhost-compiler-cache}"
rm -rf "$OUT"
mkdir -p "$OUT" "$CACHE"

SOURCE=test/fixtures/compiler/parallel_streams_app.jyt
# The native-c compiler host (the stage-0 pipeline) and its MIR byte comparison with the llvm host are gone:
# stage0 lane retired: stage 0 deleted. The llvm host is the product; the MIR checks below read its MIR.
for host in llvm; do
  JYT_COMPILER_BUILD_DIR="$CACHE" \
  ./bin/subcmds/jayotee-selfc \
    --emit-mir "$SOURCE" \
    -o "$OUT/streams-$host.mir" >/dev/null
done

grep -F '"format":"hey-mir-artifact"' "$OUT/streams-llvm.mir" >/dev/null
grep -F '"StreamAddOne"' "$OUT/streams-llvm.mir" >/dev/null
./bin/jayotee build "$SOURCE" -o "$OUT/streams" >/dev/null
"$OUT/streams" > "$OUT/streams.out"
printf '7,9,11,13\n4\n2\ntrue\n' > "$OUT/streams.expected"
cmp "$OUT/streams.expected" "$OUT/streams.out"
printf 'parallel streams compiler lanes regression ok\n'
