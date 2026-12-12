#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-scheduler-contention
rm -rf "$OUT"
mkdir -p "$OUT"

# The profiles are built by the product (`hey build`; formerly heyc build, stage 0 deleted). RED: the thresholds in
# tools/check_scheduler_contention_reduction.jyt.
[ -x build/jyt-selfc ] || { echo 'scheduler_contention_reduction: build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }
echo 'built_by=bin/jayotee build'
./bin/jayotee build test/fixtures/workloads/scheduler_actor_profile.jyt -o "$OUT/actor" >/dev/null
./bin/jayotee build test/fixtures/workloads/scheduler_worker_profile.jyt -o "$OUT/worker" >/dev/null

./bin/subcmds/jayotee-scheduler-profile \
  --skip-build \
  --workloads actor,worker \
  --out "$OUT" \
  --max-workers 4 \
  --runs 1 \
  --actor-items 1000 \
  --worker-items 1000 \
  --rounds 5 >/dev/null

./bin/jayotee tools/check_scheduler_contention_reduction.jyt "$OUT/matrix.tsv"
