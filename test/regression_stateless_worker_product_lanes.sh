#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-stateless-worker-product-lanes
CACHE="${JYT_COMPILER_BUILD_DIR:-$ROOT/build/selfhost-compiler-cache}"
rm -rf "$OUT"
mkdir -p "$OUT" "$CACHE"

# stage0 lane retired: stage 0 deleted. The `--compiler-backend native-c` host (a pipeline built by stage 0) and its
# MIR byte comparison with the llvm host went with stage 0; the product host emits the MIR and `hey build` (formerly
# heyc build) builds the program, which answers the pinned transcript. RED: any difference from expected.out.
[ -x build/jyt-selfc ] || { echo 'stateless_worker_product_lanes: build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }
SOURCE=test/fixtures/compiler/stateless_worker_pool.jyt
for host in llvm; do
  JYT_COMPILER_BUILD_DIR="$CACHE" \
  ./bin/subcmds/jayotee-selfc \
    --emit-mir "$SOURCE" \
    -o "$OUT/worker-$host.mir" >/dev/null
  test -s "$OUT/worker-$host.mir"
done
grep -F '"format":"hey-mir-artifact"' "$OUT/worker-llvm.mir" >/dev/null

./bin/jayotee build "$SOURCE" -o "$OUT/worker" >/dev/null
"$OUT/worker" > "$OUT/worker.out" 2> "$OUT/worker.err"
printf 'true\n30\n4\n2\n8\ntrue\ntrue\n' > "$OUT/expected.out"
cmp "$OUT/expected.out" "$OUT/worker.out"
printf 'stateless worker product compiler lanes regression ok\n'
