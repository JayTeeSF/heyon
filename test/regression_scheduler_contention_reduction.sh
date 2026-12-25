#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-scheduler-contention
rm -rf "$OUT"
mkdir -p "$OUT"

# The profiles are built by the product (`hey build`; formerly heyc build, stage 0 deleted). RED: the thresholds in
# tools/check_scheduler_contention_reduction.hey.
[ -x build/hey-selfc ] || { echo 'scheduler_contention_reduction: build/hey-selfc is missing (run make build/hey-selfc)' >&2; exit 1; }
echo 'built_by=bin/heyon build'
./bin/heyon build test/fixtures/workloads/scheduler_actor_profile.hey -o "$OUT/actor" >/dev/null
./bin/heyon build test/fixtures/workloads/scheduler_worker_profile.hey -o "$OUT/worker" >/dev/null

./bin/subcmds/heyon-scheduler-profile \
  --skip-build \
  --workloads actor,worker \
  --out "$OUT" \
  --max-workers 4 \
  --runs 1 \
  --actor-items 1000 \
  --worker-items 1000 \
  --rounds 5 >/dev/null

./bin/heyon tools/check_scheduler_contention_reduction.hey "$OUT/matrix.tsv"
