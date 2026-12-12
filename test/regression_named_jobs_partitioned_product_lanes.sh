#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-named-jobs-partitioned-product-lanes
CACHE="${JYT_COMPILER_BUILD_DIR:-$ROOT/build/selfhost-compiler-cache}"
rm -rf "$OUT"
mkdir -p "$OUT" "$CACHE"

SOURCE=test/fixtures/compiler/partitioned_job_app.jyt
# The native-c compiler host (the stage-0 pipeline) and its MIR byte comparison with the llvm host are gone:
# stage0 lane retired: stage 0 deleted. The llvm host is the product; the MIR checks below read its MIR.
for host in llvm; do
  JYT_COMPILER_BUILD_DIR="$CACHE" \
  ./bin/subcmds/jayotee-selfc \
    --emit-mir "$SOURCE" \
    -o "$OUT/partitioned-$host.mir" >/dev/null
done

grep -F '"format":"hey-mir-artifact"' "$OUT/partitioned-llvm.mir" >/dev/null
grep -F '"PartitionKey"' "$OUT/partitioned-llvm.mir" >/dev/null
./bin/jayotee build "$SOURCE" -o "$OUT/partitioned" >/dev/null
"$OUT/partitioned" > "$OUT/partitioned.out"
printf '1,2,3,4\n1,1,1,1\n' > "$OUT/partitioned.expected"
cmp "$OUT/partitioned.expected" "$OUT/partitioned.out"
printf 'partitioned named Jobs compiler lanes regression ok\n'
