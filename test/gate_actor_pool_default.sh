#!/usr/bin/env sh
# Pooled actors are the default in the product's compiled lanes (bin/jayotee build and the structured route) and in the
# interpreter. stage0 lane retired: stage 0 deleted. The product always pools: the dedicated-thread model and its
# --thread-actors / --pool-actors flags existed only in stage 0, so its source-shape and thread-model cells went with it. `supervise` is pooled too and has its own gate: test/gate_supervised_actor_pooled.sh.
# The structured lane (source -> HIR -> MIR -> physical MIR -> LLVM) is built by test/support/structured_native_build.rb on the
# stage pipeline, PIPELINE (default build/jyt-selfc-pipeline-product; make build/jyt-selfc-pipeline-product builds it).
set -eu
HEY_RUN="${HEY_RUN:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)/build/jayotee}"
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

# The subject is a DEFAULT, so every env override that could forge it must be unset before any cell runs.
unset JYT_SELFC_DRIVER \
      HEY_STDLIB_HEYC HEY_SELFC_SEED_COMPILER 2>/dev/null || true

OUT="${TMPDIR:-/tmp}/hey-actor-pool-default.$$"
mkdir -p "$OUT"
trap 'rm -rf "$OUT"' EXIT INT TERM

HEY="$ROOT/bin/jayotee"
# A missing product compiler is a failure, never a skip.
[ -x "$ROOT/build/jyt-selfc" ] || { echo "gate_actor_pool_default: FAILED build/jyt-selfc is missing (run make build/jyt-selfc)" >&2; exit 1; }
REGISTRY=compiler/generated/runtime_callables.json
STRUCTURED="ruby test/support/structured_native_build.rb"
export PIPELINE="${PIPELINE:-$ROOT/build/jyt-selfc-pipeline-product}" STRUCTURED_WORK="$OUT/route"
CAP=test/fixtures/workloads/actor_capacity.jyt
FIXTURE=test/fixtures/compiler/actor_model_ab_workload.jyt

# Far above the thread model's ~4,096 host ceiling, so thread-limit luck cannot carry it over.
TARGET_ACTORS=100000
# Loose ceiling over the measured per-actor cost of the compiled lanes (91-100 B at this writing); the deleted stage-0
# thread model measured ~22,600.
FOOTPRINT_CEILING=400

fail_cell() {
  echo "gate_actor_pool_default: FAILED at $1" >&2
  exit 1
}

need() {
  grep -q -- "$2" "$1" || fail_cell "cell 0 (source shape: '$2' is gone from $1 -- FIX THE PATCH, NEVER DELETE THE RED)"
}

# actors= / observed_bytes_per_actor= out of a capacity receipt
receipt_field() { grep -o "^$2=[0-9]*" "$1" | head -1 | cut -d= -f2; }

# The cell 1 and cell 2 verdicts over one capacity receipt; cell 4 runs them on a planted thread-model receipt.
capacity_ok() { # $1=receipt; prints the reason and returns 1 on failure
  ca_actors=$(receipt_field "$1" actors)
  [ -n "$ca_actors" ] || { echo "no actors= receipt line -- the run did not reach its report"; return 1; }
  [ "$ca_actors" -ge "$TARGET_ACTORS" ] || { echo "reached only $ca_actors of $TARGET_ACTORS actors -- the default is thread-bound"; return 1; }
  grep -q '^stopped_for_memory=false' "$1" || { echo "the run stopped for memory, so $ca_actors is a memory reading and not a capacity one"; return 1; }
}
footprint_ok() { # $1=receipt
  fo_bytes=$(receipt_field "$1" observed_bytes_per_actor)
  [ -n "$fo_bytes" ] || { echo "no observed_bytes_per_actor reading"; return 1; }
  [ "$fo_bytes" -gt 0 ] || { echo "observed_bytes_per_actor is $fo_bytes -- a zero reading means RSS did not move and the number is not a measurement"; return 1; }
  [ "$fo_bytes" -le "$FOOTPRINT_CEILING" ] || { echo "$fo_bytes B/actor exceeds the $FOOTPRINT_CEILING B ceiling"; return 1; }
}

echo "== cell 0: the structured route's physical MIR chooses the pooled spawn =="
# (The stage-0 source-shape checks on runtime/heyc.c -- selector, flags, reset sites, no env selector -- are deleted
# with stage 0.)
# The structured lane's model is a MIR decision: every actor operation in the physical MIR names the runtime entry that
# the registry gives the structured route's spawn and supervise operations, which construct pooled record actors.
$STRUCTURED "$CAP" "$OUT/cap-structured" > "$OUT/build-structured.txt" 2>&1 \
  || { tail -5 "$OUT/build-structured.txt" >&2; fail_cell "cell 0 (the structured route did not build the capacity benchmark)"; }
ruby -rjson -e '
  pooled = %w[
    jyt_llvm_actor_spawn_record_values
    jyt_llvm_actor_spawn_definition_values
    jyt_llvm_actor_supervise_record
    jyt_llvm_actor_supervise_definition_values
  ]
  ops = JSON.parse(File.read(ARGV[0]))
  spawns = ops.select { |o| o["kind"] == "actor_spawn" }
  abort "the physical MIR has no actor_spawn record" if spawns.empty?
  other = spawns.reject { |o| pooled.include?(o["symbol"]) }
  abort "actor_spawn records outside the pooled entries: #{other.map { |o| o["symbol"] }.uniq.inspect}" unless other.empty?
  puts "  structured lane: #{spawns.length} actor_spawn record(s), all #{spawns.map { |o| o["symbol"] }.uniq.join(", ")}"
' "$OUT/cap-structured.actor_operations.json" \
  || fail_cell "cell 0 (the structured route's physical MIR does not choose the pooled spawn)"


echo "== cell 1: CAPACITY -- the DEFAULT build reaches $TARGET_ACTORS actors =="
# No flags. This is the whole claim: what an ordinary user gets (bin/jayotee build).
"$HEY" build "$CAP" -o "$OUT/cap-default" > "$OUT/build-default.txt" 2>&1 \
  || { cat "$OUT/build-default.txt" >&2; fail_cell "cell 1 (default bin/jayotee build of the capacity benchmark failed)"; }
"$OUT/cap-default" "$TARGET_ACTORS" > "$OUT/run-default.txt" 2>&1 \
  || { cat "$OUT/run-default.txt" >&2; fail_cell "cell 1 (the default build could not run the capacity benchmark)"; }
why=$(capacity_ok "$OUT/run-default.txt") || { cat "$OUT/run-default.txt" >&2; fail_cell "cell 1 (default build: $why)"; }
default_actors=$(receipt_field "$OUT/run-default.txt" actors)
echo "  default build reached $default_actors actors"

echo "== cell 2: FOOTPRINT -- under $FOOTPRINT_CEILING B/actor =="
why=$(footprint_ok "$OUT/run-default.txt") || fail_cell "cell 2 ($why)"
default_bytes=$(receipt_field "$OUT/run-default.txt" observed_bytes_per_actor)
echo "  $default_bytes B/actor (ceiling $FOOTPRINT_CEILING)"

echo "== cell 3: LANE PARITY -- the same source gets the SAME model in all three lanes (default build, structured route, interpreter) =="
# Assert the lanes AGREE about what an actor costs, not merely that each lane works. Cell 0 built the structured lane and read its MIR.
"$OUT/cap-structured" "$TARGET_ACTORS" > "$OUT/run-selfc.txt" 2>&1 \
  || { cat "$OUT/run-selfc.txt" >&2; fail_cell "cell 3 (the structured-route build could not run the capacity benchmark)"; }
selfc_actors=$(receipt_field "$OUT/run-selfc.txt" actors)
selfc_bytes=$(receipt_field "$OUT/run-selfc.txt" observed_bytes_per_actor)
[ -n "$selfc_actors" ] && [ -n "$selfc_bytes" ] \
  || { cat "$OUT/run-selfc.txt" >&2; fail_cell "cell 3 (the structured-route run produced no capacity receipt)"; }
[ "$selfc_actors" -ge "$TARGET_ACTORS" ] \
  || fail_cell "cell 3 (structured lane reached only $selfc_actors of $TARGET_ACTORS -- the lanes disagree about capacity)"
[ "$selfc_bytes" -le "$FOOTPRINT_CEILING" ] \
  || fail_cell "cell 3 (structured lane costs $selfc_bytes B/actor against the default build's $default_bytes -- the lanes disagree about footprint)"
# (The grep of stage 0's generated C for pooled/thread spawn sites is deleted with stage 0; the structured lane's
# spawn choice is read from its physical MIR in cell 0, never from emitted text.)
# The third lane: the compile-and-run launcher (hey FILE) pools its actors too (test/gate_interpreted_actor_pooled.sh).
"$HEY_RUN" "$CAP" "$TARGET_ACTORS" > "$OUT/run-interp.txt" 2>&1 \
  || { head -5 "$OUT/run-interp.txt" >&2; fail_cell "cell 3 (the interpreted lane could not run the capacity benchmark)"; }
interp_actors=$(receipt_field "$OUT/run-interp.txt" actors)
interp_bytes=$(receipt_field "$OUT/run-interp.txt" observed_bytes_per_actor)
[ -n "$interp_actors" ] && [ -n "$interp_bytes" ] \
  || { cat "$OUT/run-interp.txt" >&2; fail_cell "cell 3 (the interpreted run produced no capacity receipt)"; }
[ "$interp_actors" -ge "$TARGET_ACTORS" ] \
  || fail_cell "cell 3 (interpreted lane reached only $interp_actors of $TARGET_ACTORS -- the lanes disagree about capacity)"
[ "$interp_bytes" -le "$FOOTPRINT_CEILING" ] \
  || fail_cell "cell 3 (interpreted lane costs $interp_bytes B/actor against the default build's $default_bytes -- the lanes disagree about footprint)"
echo "  default $default_actors @ ${default_bytes}B  |  structured $selfc_actors @ ${selfc_bytes}B  |  interpreted $interp_actors @ ${interp_bytes}B; all spawn pooled"

echo "== cell 4 (WATCHED RED): a thread-bound receipt must break cells 1 and 2 =="
# The product has no thread model to force (stage 0's --thread-actors is deleted), so the red is a PLANTED receipt with
# the numbers the deleted dedicated-thread model measured (~4,096 actors before spawn raised; ~22,600 B/actor at 3,000).
# Both halves are needed: 4a proves cell 1 can fail, 4b proves cell 2 can.
printf 'actors=4096\nstopped_for_memory=false\nobserved_bytes_per_actor=22600\n' > "$OUT/planted-thread.txt"
if capacity_ok "$OUT/planted-thread.txt" > /dev/null; then
  fail_cell "cell 4a (a 4,096-actor receipt passed cell 1's capacity verdict -- cell 1 cannot fail and is not an assertion)"
fi
printf 'actors=%s\nstopped_for_memory=true\nobserved_bytes_per_actor=90\n' "$TARGET_ACTORS" > "$OUT/planted-memory.txt"
if capacity_ok "$OUT/planted-memory.txt" > /dev/null; then
  fail_cell "cell 4a (a receipt that stopped for memory passed cell 1 -- a memory reading would be quoted as capacity)"
fi
echo "  4a: a thread-bound receipt and a stopped-for-memory receipt both fail cell 1"
if footprint_ok "$OUT/planted-thread.txt" > /dev/null; then
  fail_cell "cell 4b (a 22,600 B/actor receipt passed cell 2's $FOOTPRINT_CEILING B ceiling -- cell 2 cannot fail and is not an assertion)"
fi
echo "  4b: a 22,600 B/actor receipt fails cell 2's ceiling"

echo "== cell 5: BEHAVIOUR -- byte-identical across the default build, the structured route and the interpreter =="
# The model is a RESOURCE decision; the state-carrying actor is where it would move an answer. (The stage-0
# --thread-actors arm is deleted with stage 0; the product has one actor model.)
"$HEY" build "$FIXTURE" -o "$OUT/ab-default" > "$OUT/build-ab-default.txt" 2>&1 \
  || { cat "$OUT/build-ab-default.txt" >&2; fail_cell "cell 5 (default bin/jayotee build of the A/B fixture failed)"; }
$STRUCTURED "$FIXTURE" "$OUT/ab-selfc" > "$OUT/build-ab-selfc.txt" 2>&1 \
  || { tail -5 "$OUT/build-ab-selfc.txt" >&2; fail_cell "cell 5 (structured-route build of the A/B fixture failed)"; }
"$OUT/ab-default" > "$OUT/ab-default.txt" 2>&1 || fail_cell "cell 5 (the default-model fixture run failed)"
"$OUT/ab-selfc"   > "$OUT/ab-selfc.txt"   2>&1 || fail_cell "cell 5 (the structured-route fixture run failed)"
"$HEY_RUN" "$FIXTURE" > "$OUT/ab-interp.txt" 2>&1 || fail_cell "cell 5 (the interpreted fixture run failed)"

# Check the output is non-empty first, or four empty files compare equal.
lines=$(grep -c . "$OUT/ab-default.txt" || true)
[ "$lines" -ge 11 ] \
  || { cat "$OUT/ab-default.txt" >&2; fail_cell "cell 5 (the fixture produced only $lines lines -- empty outputs compare equal)"; }
grep -q '^visits: 3$' "$OUT/ab-default.txt" \
  || { cat "$OUT/ab-default.txt" >&2; fail_cell "cell 5 (the state-carrying actor did not reach its third update -- the shape that distinguishes the models is not being exercised)"; }
# Pin the zero-parameter stateful actor by value: a count-zero argument block prints `tally: 1` three times at exit 0, with an identical line count.
grep -q '^tally: 3$' "$OUT/ab-default.txt" \
  || { cat "$OUT/ab-default.txt" >&2; fail_cell "cell 5 (a stateful actor with NO parameters did not reach its third update -- its state is not persisting across turns, which is what an argument block declined for count==0 would do)"; }

for other in selfc interp; do
  cmp -s "$OUT/ab-default.txt" "$OUT/ab-$other.txt" \
    || { diff "$OUT/ab-default.txt" "$OUT/ab-$other.txt" >&2; fail_cell "cell 5 (the $other arm's output differs from the default model's -- the actor model moved an ANSWER)"; }
done
echo "  $lines lines, byte-identical across default / structured / interpreted"

echo "== cell 6: LIVENESS -- park/unpark under contention, repeated, with a ceiling =="
# A lost wakeup HANGS rather than crashing, so every run needs a CPU ceiling and a non-zero exit is a failure, not a skip.
CONTEND=test/fixtures/compiler/actor_park_contention.jyt
"$HEY" build "$CONTEND" -o "$OUT/contend" > "$OUT/contend-build.txt" 2>&1 \
  || { cat "$OUT/contend-build.txt" >&2; fail_cell "cell 6 (the contention fixture did not build)"; }
# Repeated because an intermittent stall is invisible in one green run; 8 runs stays inside the fast tier.
runs=8
for i in $(seq 1 "$runs"); do
  set +e
  ( ulimit -t 25; "$OUT/contend" ) > "$OUT/contend-$i.txt" 2>&1
  crc=$?
  set -e
  [ "$crc" -eq 0 ] \
    || { cat "$OUT/contend-$i.txt" >&2; fail_cell "cell 6 (run $i exited $crc -- a park that is never woken shows up here as a CPU-limit kill, not a crash)"; }
  grep -q '^joined=200$' "$OUT/contend-$i.txt" \
    || { cat "$OUT/contend-$i.txt" >&2; fail_cell "cell 6 (run $i did not report joined=200 -- a join returned before its actor had exited)"; }
done
echo "  $runs runs x 200 contended joins, all completed inside the ceiling"

echo "gate_actor_pool_default: PASS"
