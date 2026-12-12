#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-named-jobs-partitioned-stress
rm -rf "$OUT"
mkdir -p "$OUT"
./bin/jayotee build test/fixtures/compiler/partitioned_job_app.jyt -o "$OUT/partitioned" >/dev/null
printf '1,2,3,4\n1,1,1,1\n' > "$OUT/expected"
run=1
while [ "$run" -le 20 ]; do
  "$OUT/partitioned" > "$OUT/run-$run.out"
  cmp "$OUT/expected" "$OUT/run-$run.out"
  run=$((run + 1))
done
printf 'partitioned named Jobs stress regression ok runs=20\n'
