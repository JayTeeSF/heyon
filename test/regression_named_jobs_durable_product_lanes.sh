#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-durable-jobs-product-lanes
CACHE="${JYT_COMPILER_BUILD_DIR:-$ROOT/build/selfhost-compiler-cache}"
rm -rf "$OUT"
mkdir -p "$OUT" "$CACHE"

SOURCE=test/fixtures/compiler/durable_job_app.jyt
# The native-c compiler host (the stage-0 pipeline) and its MIR byte comparison with the llvm host are gone:
# stage0 lane retired: stage 0 deleted. The llvm host is the product; the MIR checks below read its MIR.
for host in llvm; do
  JYT_COMPILER_BUILD_DIR="$CACHE" \
  ./bin/subcmds/jayotee-selfc \
    --emit-mir "$SOURCE" \
    -o "$OUT/jobs-$host.mir" >/dev/null
done

grep -F '"format":"hey-mir-artifact"' "$OUT/jobs-llvm.mir" >/dev/null
grep -F 'build/regression-durable-jobs-product-lanes/durable.jsonl' "$OUT/jobs-llvm.mir" >/dev/null
./bin/jayotee build "$SOURCE" -o "$OUT/jobs" >/dev/null
rm -f "$OUT/durable.jsonl"
"$OUT/jobs" > "$OUT/first.out"
"$OUT/jobs" > "$OUT/second.out"
printf 'false\n42\n0\n' > "$OUT/first.expected"
printf 'true\n42\n1\n' > "$OUT/second.expected"
cmp "$OUT/first.expected" "$OUT/first.out"
cmp "$OUT/second.expected" "$OUT/second.out"
printf 'durable named Jobs compiler lanes regression ok\n'
