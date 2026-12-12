#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-named-jobs-reliability-product-lanes
CACHE="${JYT_COMPILER_BUILD_DIR:-$ROOT/build/selfhost-compiler-cache}"
rm -rf "$OUT"
mkdir -p "$OUT" "$CACHE"
SOURCE=test/fixtures/compiler/named_job_reliability.jyt
# The native-c compiler host (the stage-0 pipeline) and its MIR byte comparison with the llvm host are gone:
# stage0 lane retired: stage 0 deleted. The llvm host is the product (its MIR emission must still succeed).
for host in llvm; do
  JYT_COMPILER_BUILD_DIR="$CACHE" \
  ./bin/subcmds/jayotee-selfc \
    --emit-mir "$SOURCE" \
    -o "$OUT/jobs-$host.mir" >/dev/null
done
./bin/jayotee build "$SOURCE" -o "$OUT/jobs" >/dev/null
"$OUT/jobs" > "$OUT/jobs.out" 2> "$OUT/jobs.err"
printf 'completed\n42\nfailed\n3\nboom\n1\n3\n2\n1\ntrue\n' > "$OUT/expected.out"
cmp "$OUT/expected.out" "$OUT/jobs.out"
printf 'named Jobs reliability compiler lanes regression ok\n'
