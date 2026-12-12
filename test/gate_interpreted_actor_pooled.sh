#!/usr/bin/env sh
# An actor run through the launcher (hey FILE, and interactive hey) is a pooled record run by the worker pool, not an OS thread,
# so a person at the REPL can run a million actors. It replaces the known-red row interpreted_actor_thread_bound.
#
#   [HEY_RUN=build/jayotee] [HEY_REPL_BIN=build/jyt-repl] [REPL_ACTORS=1000000] sh test/gate_interpreted_actor_pooled.sh
#
# Negative controls, run when this gate was written (November 5, 2026): the tree before the change (thread actors)
# fails cells 2 and 3 with the thread-ceiling diagnostic near 4,096 actors; the tree with the fiber host-state hooks
# withdrawn (repl_register_fiber_hooks registering nothing) fails cell 4 with "function is not visible: square_of".
set -eu
HEY_RUN="${HEY_RUN:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)/bin/jayotee}"
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

OUT="${TMPDIR:-/tmp}/hey-launcher-actor-pooled.$$"
mkdir -p "$OUT"
trap 'rm -rf "$OUT"' EXIT INT TERM

HEY_REPL_BIN="${HEY_REPL_BIN:-./build/jyt-repl}"
REPL_ACTORS="${REPL_ACTORS:-1000000}"
REPL=tools/jyt_repl.jyt
EMITTER=stdlib/JytMirLlvm.jyt
CAP=test/fixtures/workloads/actor_capacity.jyt
SLEEPER=test/fixtures/differential/actor_sleep_inside_function_call.jyt

fail_cell() {
  echo "gate_interpreted_actor_pooled: FAILED at $1" >&2
  exit 1
}

# A wall-clock ceiling for one command: a lost wake-up hangs rather than failing. Its standard input is $BOUNDED_INPUT
# (default /dev/null), named explicitly because sh gives a background command /dev/null.
bounded() {
  limit=$1; shift
  "$@" < "${BOUNDED_INPUT:-/dev/null}" &
  pid=$!
  ( sleep "$limit"; kill "$pid" 2>/dev/null ) &
  watchdog=$!
  rc=0
  wait "$pid" || rc=$?
  kill "$watchdog" 2>/dev/null || true
  wait "$watchdog" 2>/dev/null || true
  return "$rc"
}

echo "== cell 1: the compiled REPL spawns user actors pooled, never on a dedicated thread =="
[ ! -e runtime/hey_repl.c ] || fail_cell "cell 1 (legacy runtime/hey_repl.c still exists)"
pooled_sites=$(grep -c 'jyt_llvm_actor_spawn_record_values' "$EMITTER" || true)
thread_sites=$(grep -c 'hey_actor_spawn(' "$EMITTER" || true)
[ "$pooled_sites" -ge 1 ] || fail_cell "cell 1 ($EMITTER names no pooled record actor spawn)"
[ "$thread_sites" -eq 0 ] || fail_cell "cell 1 ($EMITTER calls dedicated-thread hey_actor_spawn)"
grep -q 'jyt_llvm_actor_name_register' "$EMITTER" \
  || fail_cell "cell 1 ($EMITTER no longer registers session actor definitions)"
echo "  $pooled_sites pooled site(s), 0 thread sites, compiled session actors registered"

echo "== cell 2: hey reaches 20,000 actors, five times the thread ceiling =="
set +e
bounded 120 "$HEY_RUN" "$CAP" 20000 > "$OUT/cap.txt" 2>&1
rc=$?
set -e
[ "$rc" -eq 0 ] || { head -5 "$OUT/cap.txt" >&2; fail_cell "cell 2 (the interpreted capacity run exited $rc)"; }
grep -q '^actors=20000$' "$OUT/cap.txt" || { cat "$OUT/cap.txt" >&2; fail_cell "cell 2 (fewer than 20,000 interpreted actors)"; }
grep -q '^stopped_for_memory=false$' "$OUT/cap.txt" || fail_cell "cell 2 (the run stopped for memory, so it is not a capacity reading)"
echo "  $(grep '^observed_bytes_per_actor=' "$OUT/cap.txt")"

echo "== cell 3: the REPL runs $REPL_ACTORS actors, each receiving one message =="
# A chain of relays typed at the REPL: each relay holds the next one, takes one message, passes it on and exits.
cat > "$OUT/repl.txt" <<EOF
actor relay(next)
  receive msg
  send next, msg + 1
  exit
end
actor sink
  receive msg
  says "hops=#{msg}"
  exit
end
let tail = spawn sink
let head = tail
let made = 0
let started = now_ns()
while made < $REPL_ACTORS
  set head = spawn relay(head)
  set made = made + 1
end
says "spawned=#{made} spawn_ms=#{div(now_ns() - started, 1000000)}"
send head, 0
join tail
says "delivered_ms=#{div(now_ns() - started, 1000000)}"
EOF
set +e
BOUNDED_INPUT="$OUT/repl.txt" bounded 600 "$HEY_REPL_BIN" --quiet > "$OUT/repl.out" 2>&1
rc=$?
set -e
[ "$rc" -eq 0 ] || { tail -5 "$OUT/repl.out" >&2; fail_cell "cell 3 (the REPL session exited $rc)"; }
grep -q "^spawned=$REPL_ACTORS " "$OUT/repl.out" || { tail -5 "$OUT/repl.out" >&2; fail_cell "cell 3 (the REPL did not spawn $REPL_ACTORS actors)"; }
grep -q "^hops=$REPL_ACTORS\$" "$OUT/repl.out" || { tail -5 "$OUT/repl.out" >&2; fail_cell "cell 3 (the message did not pass through all $REPL_ACTORS actors)"; }
grep -E '^(spawned|hops|delivered_ms)=' "$OUT/repl.out" | sed 's/^/  /'

echo "== cell 4: a turn that sleeps inside a function keeps its own interpreter state =="
# Sixty actors sleep inside a call while other turns run on the same workers; after the sleep each still sees its
# file's private function. Without the fiber hooks the resumed turn has lost the function it was in.
for run in 1 2 3; do
  set +e
  bounded 60 "$HEY_RUN" "$SLEEPER" > "$OUT/sleep-$run.txt" 2>&1
  rc=$?
  set -e
  [ "$rc" -eq 0 ] || { grep -v '^  at' "$OUT/sleep-$run.txt" | sort | uniq -c | head -5 >&2; fail_cell "cell 4 (run $run exited $rc)"; }
  grep -q '^seen 60 total 70270$' "$OUT/sleep-$run.txt" || { cat "$OUT/sleep-$run.txt" >&2; fail_cell "cell 4 (run $run computed the wrong total)"; }
done
echo "  3 runs, seen 60 total 70270"

echo "== cell 5: a supervisor and its child are pooled: 20,000 supervisions need no thread each =="
# With a thread per supervisor and per child, 20,000 supervisions would need 40,000 threads, far past the host ceiling of about 4,096.
cat > "$OUT/supervised.jyt" <<'EOF'
actor parked
  receive msg
  if msg == 'stop'
    exit
  end
end

program
  let made = 0
  while made < 20000
    let sup = supervise parked max 1
    set made = made + 1
  end
  says "supervised=#{made}"
end
EOF
set +e
bounded 120 "$HEY_RUN" "$OUT/supervised.jyt" > "$OUT/supervised.txt" 2>&1
rc=$?
set -e
[ "$rc" -eq 0 ] || { grep -v '^  at' "$OUT/supervised.txt" | head -3 >&2; fail_cell "cell 5 (20,000 interpreted supervisions exited $rc)"; }
grep -q '^supervised=20000$' "$OUT/supervised.txt" || { cat "$OUT/supervised.txt" >&2; fail_cell "cell 5 (fewer than 20,000 supervisions)"; }
echo "  20,000 supervisions, supervisors and children pooled"

echo "gate_interpreted_actor_pooled: PASS"
