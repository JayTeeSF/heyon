#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-adaptive-jobs-stress
rm -rf "$OUT"
mkdir -p "$OUT"
./bin/jayotee build test/fixtures/compiler/adaptive_job_app.jyt -o "$OUT/jobs" >/dev/null
printf 'true\n3\n3\n2\n4\n6\n1\n2\n' > "$OUT/expected"
i=0
while [ "$i" -lt 20 ]; do
  "$OUT/jobs" > "$OUT/run-$i.out"
  cmp "$OUT/expected" "$OUT/run-$i.out"
  i=$((i + 1))
done
printf 'adaptive named Jobs stress regression ok runs=20\n'
