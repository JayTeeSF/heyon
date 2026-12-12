#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-adaptive-jobs-product-lanes
CACHE="${JYT_COMPILER_BUILD_DIR:-$ROOT/build/selfhost-compiler-cache}"
rm -rf "$OUT"
mkdir -p "$OUT" "$CACHE"

SOURCE=test/fixtures/compiler/adaptive_job_app.jyt
# The native-c compiler host (the stage-0 pipeline) and its MIR byte comparison with the llvm host are gone:
# stage0 lane retired: stage 0 deleted. The llvm host is the product; the MIR checks below read its MIR.
for host in llvm; do
  JYT_COMPILER_BUILD_DIR="$CACHE" \
  ./bin/subcmds/jayotee-selfc \
    --emit-mir "$SOURCE" \
    -o "$OUT/jobs-$host.mir" >/dev/null
done

grep -F '"format":"hey-mir-artifact"' "$OUT/jobs-llvm.mir" >/dev/null
grep -F '1000000' "$OUT/jobs-llvm.mir" >/dev/null
./bin/jayotee build "$SOURCE" -o "$OUT/jobs" >/dev/null
"$OUT/jobs" > "$OUT/jobs.out"
printf 'true\n3\n3\n2\n4\n6\n1\n2\n' > "$OUT/jobs.expected"
cmp "$OUT/jobs.expected" "$OUT/jobs.out"
printf 'adaptive named Jobs compiler lanes regression ok\n'
