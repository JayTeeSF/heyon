#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-stream-resequencing-product-lanes
CACHE="${JYT_COMPILER_BUILD_DIR:-$ROOT/build/selfhost-compiler-cache}"
rm -rf "$OUT"
mkdir -p "$OUT" "$CACHE"

# stage0 lane retired: stage 0 deleted. The `--compiler-backend native-c` host (a pipeline built by stage 0) and its
# MIR byte comparison went with stage 0; the product host's MIR carries the stream calls and `hey build` (formerly
# heyc build) answers the pinned transcript. RED: a different transcript.
[ -x build/jyt-selfc ] || { echo 'stream_resequencing_product_lanes: build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }
SOURCE=test/fixtures/compiler/stream_resequencing_app.jyt
for host in llvm; do
  JYT_COMPILER_BUILD_DIR="$CACHE" \
  ./bin/subcmds/jayotee-selfc \
    --emit-mir "$SOURCE" \
    -o "$OUT/resequence-$host.mir" >/dev/null
done

grep -F '"format":"hey-mir-artifact"' "$OUT/resequence-llvm.mir" >/dev/null
./bin/jayotee build "$SOURCE" -o "$OUT/resequence" >/dev/null
"$OUT/resequence" > "$OUT/resequence.out"
printf '4,3,2,1\n1,2,3,4\n' > "$OUT/resequence.expected"
cmp "$OUT/resequence.expected" "$OUT/resequence.out"
printf 'stream resequencing compiler lanes regression ok\n'
