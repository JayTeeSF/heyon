#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-generation2-scheduler
rm -rf "$OUT"
mkdir -p "$OUT"
# The workloads are built with the product compiler (`hey build`). A missing product compiler fails, never skips.
[ -x "$ROOT/build/jyt-selfc" ] || { echo 'generation2 scheduler: build/jyt-selfc is missing; run make build/jyt-selfc' >&2; exit 1; }

for workload in actor worker job stream
do
  ./bin/jayotee build "test/fixtures/workloads/scheduler_${workload}_profile.jyt" -o "$OUT/$workload" >/dev/null
done

./bin/subcmds/jayotee-scheduler-profile \
  --skip-build \
  --workloads actor,worker,job,stream \
  --out "$OUT" \
  --max-workers 4 \
  --runs 1 \
  --actor-items 1000 \
  --worker-items 1000 \
  --job-items 400 \
  --stream-items 100 \
  --rounds 5 >/dev/null

./bin/jayotee tools/check_generation2_scheduler.jyt "$OUT/matrix.tsv"
