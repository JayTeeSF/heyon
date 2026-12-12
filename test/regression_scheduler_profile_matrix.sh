#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-scheduler-profile
rm -rf "$OUT"
mkdir -p "$OUT"

# The profiles are built by the product (`hey build`; formerly heyc build, stage 0 deleted).
[ -x build/jyt-selfc ] || { echo 'scheduler_profile_matrix: build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }
echo 'built_by=bin/jayotee build'

build_profile() {
  name="$1"
  source="$2"
  cache="$OUT/cache-$name"
  mkdir -p "$cache/compiler" "$cache/parser" "$cache/runtime"
  if JYT_COMPILER_BUILD_DIR="$cache/compiler" \
     JYT_PARSER_CACHE_DIR="$cache/parser" \
     JYT_RUNTIME_OBJECT_CACHE_DIR="$cache/runtime" \
     ./bin/jayotee build "$source" -o "$OUT/$name" >"$OUT/build-$name.log" 2>&1
  then
    printf '%s\n' 0 >"$OUT/build-$name.status"
  else
    printf '%s\n' "$?" >"$OUT/build-$name.status"
  fi
}

build_profile actor test/fixtures/workloads/scheduler_actor_profile.jyt &
pid_actor=$!
build_profile worker test/fixtures/workloads/scheduler_worker_profile.jyt &
pid_worker=$!
build_profile job test/fixtures/workloads/scheduler_job_profile.jyt &
pid_job=$!
build_profile stream test/fixtures/workloads/scheduler_stream_profile.jyt &
pid_stream=$!

wait "$pid_actor" || true
wait "$pid_worker" || true
wait "$pid_job" || true
wait "$pid_stream" || true

for name in actor worker job stream
do
  status="$(cat "$OUT/build-$name.status")"
  if [ "$status" -ne 0 ]
  then
    cat "$OUT/build-$name.log" >&2
    echo "scheduler profile build failed: $name status=$status" >&2
    exit "$status"
  fi
done

./bin/subcmds/jayotee-scheduler-profile \
  --skip-build \
  --out "$OUT" \
  --max-workers 2 \
  --runs 1 \
  --actor-items 100 \
  --worker-items 100 \
  --job-items 50 \
  --stream-items 20 \
  --rounds 2 >/dev/null

test "$(wc -l < "$OUT/matrix.tsv" | tr -d ' ')" -eq 9
test "$(wc -l < "$OUT/summary.tsv" | tr -d ' ')" -eq 9
grep '^actor[[:space:]]1[[:space:]]1[[:space:]]' "$OUT/matrix.tsv" >/dev/null
grep '^worker[[:space:]]2[[:space:]]1[[:space:]]' "$OUT/matrix.tsv" >/dev/null
grep '^job[[:space:]]1[[:space:]]1[[:space:]]' "$OUT/matrix.tsv" >/dev/null
grep '^stream[[:space:]]2[[:space:]]1[[:space:]]' "$OUT/matrix.tsv" >/dev/null
for marker in registry_lock_wait_ns mailbox_lock_wait_ns message_pool_lock_wait_ns queue_lock_wait_ns steal_attempts steal_lock_attempts steal_empty_skips steal_probe_rounds yield_events actor_turn_runtime_ns value_clone_calls
do
  grep "$marker" "$OUT/matrix.tsv" >/dev/null
done
printf 'scheduler profile matrix regression ok workloads=4 workers=2\n'
