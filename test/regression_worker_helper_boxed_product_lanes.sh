#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-worker-helper-boxed-product-lanes
CACHE="${JYT_COMPILER_BUILD_DIR:-$ROOT/build/selfhost-compiler-cache}"
rm -rf "$OUT"
mkdir -p "$OUT" "$CACHE"
# stage0 lane retired: stage 0 deleted -- the `--compiler-backend native-c` host (a pipeline built by stage 0) and its
# MIR byte comparison went with it. The product host's MIR keeps the boxed helper signature and `hey build` (formerly
# heyc build) answers the pinned transcript. RED: a different transcript.
[ -x build/jyt-selfc ] || { echo 'worker_helper_boxed_product_lanes: build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }
SOURCE=test/fixtures/compiler/worker_helper_boxed_result.jyt
for host in llvm; do
  JYT_COMPILER_BUILD_DIR="$CACHE" \
  ./bin/subcmds/jayotee-selfc \
    --emit-mir "$SOURCE" \
    -o "$OUT/helper-$host.mir" >/dev/null
done
grep -F '"format":"hey-mir-artifact"' "$OUT/helper-llvm.mir" >/dev/null
grep -F 'ResultBuilder.wrap' "$OUT/helper-llvm.mir" >/dev/null
./bin/jayotee build "$SOURCE" -o "$OUT/helper" >/dev/null
"$OUT/helper" > "$OUT/helper.out" 2> "$OUT/helper.err"
printf 'completed\nx\n' > "$OUT/expected.out"
cmp "$OUT/expected.out" "$OUT/helper.out"
printf 'worker helper boxed parameter compiler lanes regression ok\n'
