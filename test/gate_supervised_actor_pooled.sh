#!/usr/bin/env sh
# A supervisor is a pooled actor (JYT_ACTOR_MODEL_POOLED_SUPERVISOR) and so is its child, so a supervision tree has no
# thread ceiling; and pooling does not move the meaning of `stop sup`: it returns only after the child has exited.
# It replaces the known-red row supervised_actor_thread_bound. The structured LLVM route runs the stop-ordering
# program in test/gate_actor_differential_route.rb (actor_supervise_stop_waits_for_child).
#
#   [SUPERVISED=100000] sh test/gate_supervised_actor_pooled.sh
#
# Negative controls, run when this gate was written (November 5, 2026): the tree before the change fails cell 1 with
# the thread-ceiling diagnostic (the supervisor itself is the thread that is refused); a runtime whose supervisor
# ends on `stop` without waiting for its child prints "stop returned" before "child finished work" and fails cell 3.
# The compiled lane is the product (bin/jayotee build), which always pools actors. stage0 lane retired: stage 0 deleted.
# The stage-0 cells went with it: the generated-C grep in cell 1 and cell 2, the dedicated-thread (--thread-actors)
# build that met the thread ceiling -- that runtime model existed only in stage 0.
set -eu
HEY_RUN="${HEY_RUN:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)/build/jayotee}"
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

OUT="${TMPDIR:-/tmp}/hey-supervised-actor-pooled.$$"
mkdir -p "$OUT"
trap 'rm -rf "$OUT"' EXIT INT TERM

HEY="$ROOT/bin/jayotee"
[ -x "$ROOT/build/jyt-selfc" ] || { echo 'gate_supervised_actor_pooled: FAILED build/jyt-selfc is missing (run make)' >&2; exit 1; }
SUPERVISED="${SUPERVISED:-100000}"
RUNTIME=runtime/jyt_rt_actors.c
CAPACITY=test/fixtures/compiler/supervised_actor_capacity.jyt
STOP_WAITS=test/fixtures/differential/actor_supervise_stop_waits_for_child.jyt
RESTARTS=test/fixtures/actors/containment/supervisor_restarts.jyt

fail_cell() {
  echo "gate_supervised_actor_pooled: FAILED at $1" >&2
  exit 1
}

echo "== cell 0: no supervisor constructor starts a thread of its own =="
! grep -q 'hey_actor_spawn("supervisor"' "$RUNTIME" \
  || fail_cell "cell 0 (a supervisor constructor in $RUNTIME spawns a dedicated thread)"
grep -q 'JYT_ACTOR_MODEL_POOLED_SUPERVISOR = 5' "$RUNTIME" \
  || fail_cell "cell 0 (the pooled supervisor model is gone from $RUNTIME)"
echo "  supervisors are JYT_ACTOR_MODEL_POOLED_SUPERVISOR"

# The capacity program asks for 100,000 supervisions; the count is passed by rewriting its one `requested` line.
sed "s/let requested = 100000/let requested = $SUPERVISED/" "$CAPACITY" > "$OUT/capacity.jyt"

echo "== cell 1: $SUPERVISED supervised actors, compiled (product) and interpreted =="
"$HEY" build "$OUT/capacity.jyt" -o "$OUT/capacity" > "$OUT/capacity-build.txt" 2>&1 \
  || { cat "$OUT/capacity-build.txt" >&2; fail_cell "cell 1 (the capacity program did not build)"; }
set +e
"$OUT/capacity" > "$OUT/capacity-compiled.txt" 2>&1
compiled_rc=$?
"$HEY_RUN" "$OUT/capacity.jyt" > "$OUT/capacity-interpreted.txt" 2>&1
interpreted_rc=$?
set -e
for lane in compiled interpreted; do
  grep -q "^supervised=$SUPERVISED\$" "$OUT/capacity-$lane.txt" \
    || { head -3 "$OUT/capacity-$lane.txt" >&2; fail_cell "cell 1 (the $lane lane did not reach $SUPERVISED supervised actors)"; }
done
[ "$compiled_rc" -eq 0 ] && [ "$interpreted_rc" -eq 0 ] \
  || fail_cell "cell 1 (exit codes: compiled $compiled_rc, interpreted $interpreted_rc)"
echo "  $SUPERVISED supervised actors in both lanes"

echo "== cell 3: \`stop sup\` returns only after the child has exited, in both lanes =="
printf 'child finished work\nstop returned\n' > "$OUT/stop.expected"
"$HEY" build "$STOP_WAITS" -o "$OUT/stop" > "$OUT/stop-build.txt" 2>&1 \
  || { cat "$OUT/stop-build.txt" >&2; fail_cell "cell 3 (the stop-ordering program did not build)"; }
# Repeated: an ordering that holds by luck shows up as an intermittent failure.
for run in 1 2 3 4 5; do
  "$OUT/stop" > "$OUT/stop-compiled.txt" 2>&1 || fail_cell "cell 3 (compiled run $run failed)"
  "$HEY_RUN" "$STOP_WAITS" > "$OUT/stop-interpreted.txt" 2>&1 || fail_cell "cell 3 (interpreted run $run failed)"
  for lane in compiled interpreted; do
    cmp -s "$OUT/stop.expected" "$OUT/stop-$lane.txt" \
      || { diff "$OUT/stop.expected" "$OUT/stop-$lane.txt" >&2; fail_cell "cell 3 (run $run, $lane lane: stop returned before the child exited)"; }
  done
done
echo "  5 runs per lane: the child's turn finished before stop returned"

echo "== cell 4: a pooled supervisor still restarts a failed child, in both lanes =="
printf 'handled 7\n1\nchild_restarted\n' > "$OUT/restart.expected"
"$HEY" build "$RESTARTS" -o "$OUT/restart" > "$OUT/restart-build.txt" 2>&1 \
  || { cat "$OUT/restart-build.txt" >&2; fail_cell "cell 4 (the restart program did not build)"; }
"$OUT/restart" > "$OUT/restart-compiled.txt" 2>/dev/null || fail_cell "cell 4 (the compiled restart run failed)"
"$HEY_RUN" "$RESTARTS" > "$OUT/restart-interpreted.txt" 2>/dev/null || fail_cell "cell 4 (the interpreted restart run failed)"
for lane in compiled interpreted; do
  cmp -s "$OUT/restart.expected" "$OUT/restart-$lane.txt" \
    || { diff "$OUT/restart.expected" "$OUT/restart-$lane.txt" >&2; fail_cell "cell 4 ($lane lane: the restarted child's answer or the restart facts differ)"; }
done
echo "  restarted child answered; restarts=1, last_reason=child_restarted"

echo "gate_supervised_actor_pooled: PASS"
