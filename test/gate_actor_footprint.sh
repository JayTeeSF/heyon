#!/usr/bin/env sh
# THREE UNITS THAT MUST NOT MIX: struct bytes (compiler-computed, ungreppable), RSS slope over a live population (the unit of Hey's published 258 B), and malloc bytes (not asserted). Pony's 240 B is a STRUCT SIZE, not a slope, and our slope is inclusive where theirs is exclusive, so beating it is a deliberately conservative claim -- never record the two as the same KIND of measurement; Tokio's 64 B is a header budget and is reported, never asserted; the struct bound is host-dependent (the libc mutex/cond sizes differ) and must stay a CEILING, never an equality.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

# Scrub the environment FIRST: JYT_SELFC_DRIVER can point the shipping lane at an arbitrary binary.
unset JYT_SELFC_DRIVER \
      HEY_STDLIB_HEYC HEY_SELFC_SEED_COMPILER 2>/dev/null || true

CC="${CC:-cc}"
OUT="${TMPDIR:-/tmp}/hey-actor-footprint.$$"
mkdir -p "$OUT"
trap 'rm -rf "$OUT"' EXIT INT TERM

# stage0 lane retired: stage 0 deleted. The shipping lane is the only compiled lane; cell 3 now bounds it directly.
# The shipping lane is the structured route, built on the stage pipeline (make build/jyt-selfc-pipeline-product).
export PIPELINE="${PIPELINE:-$ROOT/build/jyt-selfc-pipeline-product}" STRUCTURED_WORK="$OUT/route"
RUNTIME=runtime/jyt_rt_actors.c
PROBE=test/fixtures/native/actor_footprint_probe.c
CAP=test/fixtures/workloads/actor_capacity.jyt

# THE GOAL, and its source. Beating this is why the gate exists.
PONY_REFERENCE=240
# Reported only. See the header for why this is not an assertion.
TOKIO_REFERENCE=64
# Struct ceiling. Tighten it whenever a slice shrinks the record so a growth cannot land unnoticed; 80 B = 72 B of pointers plus a 4-byte lock word and packed flags (was 192 before the mutex/cond pair moved to a shared address-keyed parking table).
STRUCT_CEILING=80
# Population for the slope: large enough that page granularity and the scheduler's fixed worker stacks are noise against the per-actor term.
POPULATION=100000

TLS_CFLAGS="$(./bin/subcmds/jayotee-openssl-flags cflags 2>/dev/null || true)"
TLS_LIBS="$(./bin/subcmds/jayotee-openssl-flags libs 2>/dev/null || true)"
case "$(uname -s)" in
  Linux) LOADER_LIBS="-ldl" ;;
  *)     LOADER_LIBS="" ;;
esac

fail_cell() {
  echo "gate_actor_footprint: FAILED at $1" >&2
  exit 1
}

probe_field() { grep -o "^$2=[0-9]*" "$1" | head -1 | cut -d= -f2; }

# Build the census probe against a given runtime include dir; ONLY the -I ORDER selects the mutant (-I"$_inc" precedes -Iruntime, and the quoted-include rule contributes nothing because the probe lives in test/fixtures/native/), so reordering those two flags would silently compile the UNMUTATED runtime.
build_probe() { # $1=runtime-include-dir $2=out-binary
  _inc="$1"; _bin="$2"
  # shellcheck disable=SC2086
  $CC -O0 -g -std=c11 -DHEY_RUNTIME_TEST_HOOKS=1 -pthread $TLS_CFLAGS -I"$_inc" -Iruntime \
    -DHEY_VERSION='"footprint"' "$PROBE" $TLS_LIBS $LOADER_LIBS -o "$_bin" \
    > "$_bin.build.log" 2>&1 || return 1
  return 0
}

echo "== cell 0: the record is where the gate thinks, and the name is not per-actor =="
grep -q 'struct JytActor {' "$RUNTIME" \
  || fail_cell "cell 0 (struct JytActor is gone from $RUNTIME -- this gate measures a record that no longer exists)"
# An un-interned name would become a per-actor malloc the struct census cannot see, and the slope would drift above the struct with no way to say why.
grep -q 'actor->name_id = jyt_actor_name_intern(name);' "$RUNTIME" \
  || fail_cell "cell 0 (the actor name is no longer interned -- it has become a per-actor allocation and cell 3's reconciliation no longer holds)"
# The pooled-default check on runtime/heyc.c is retired with stage 0: the product always pools actors, and a thread
# actor's ~22 KB stack could not pass cell 2's bound.
echo "  JytActor present, name interned"

echo "== cell 1: STRUCT BYTES -- sizeof(JytActor) under $STRUCT_CEILING =="
build_probe "runtime" "$OUT/probe" \
  || { tail -20 "$OUT/probe.build.log" >&2; fail_cell "cell 1 (the census probe did not build)"; }
"$OUT/probe" > "$OUT/census.txt" 2>&1 || { cat "$OUT/census.txt" >&2; fail_cell "cell 1 (the census probe did not run)"; }
struct_bytes=$(probe_field "$OUT/census.txt" actor_struct_bytes)
sync_bytes=$(probe_field "$OUT/census.txt" actor_sync_pair_bytes)
sync_pct=$(probe_field "$OUT/census.txt" sync_pair_percent)
[ -n "$struct_bytes" ] && [ -n "$sync_bytes" ] || { cat "$OUT/census.txt" >&2; fail_cell "cell 1 (the census produced no reading)"; }
[ "$struct_bytes" -le "$STRUCT_CEILING" ] \
  || fail_cell "cell 1 (sizeof(JytActor) grew to $struct_bytes, over the $STRUCT_CEILING B ceiling -- every actor pays this)"
echo "  sizeof(JytActor)=$struct_bytes B, of which the mutex/cond pair is $sync_bytes B (${sync_pct}%)"

echo "== cell 2: THE GOAL -- RSS slope under Pony's $PONY_REFERENCE B, IN THE SHIPPING LANE =="
# The headline asserts the SHIPPING lane (the structured route). (Historically a Stage-0 lane was reported beside it; stage 0 is deleted.)
ruby test/support/structured_native_build.rb "$CAP" "$OUT/cap" > "$OUT/capbuild.txt" 2>&1 \
  || { tail -20 "$OUT/capbuild.txt" >&2; fail_cell "cell 2 (the shipping-lane build of the capacity benchmark failed)"; }
"$OUT/cap" "$POPULATION" > "$OUT/run.txt" 2>&1 \
  || { cat "$OUT/run.txt" >&2; fail_cell "cell 2 (the capacity benchmark did not run)"; }
# NON-DEGENERACY FIRST: the benchmark prints a clean report for a run that did far less work than asked, so check the population BEFORE believing the slope derived from it.
actors=$(grep -o '^actors=[0-9]*' "$OUT/run.txt" | cut -d= -f2)
[ -n "$actors" ] && [ "$actors" -ge "$POPULATION" ] \
  || { cat "$OUT/run.txt" >&2; fail_cell "cell 2 (only $actors of $POPULATION actors were created -- the slope below is derived from a population that does not exist)"; }
grep -q '^stopped_for_memory=false' "$OUT/run.txt" \
  || fail_cell "cell 2 (the run stopped for memory, so its slope is a limit reading and not a per-actor cost)"
slope=$(grep -o '^observed_bytes_per_actor=[0-9]*' "$OUT/run.txt" | cut -d= -f2)
[ -n "$slope" ] && [ "$slope" -gt 0 ] \
  || { cat "$OUT/run.txt" >&2; fail_cell "cell 2 (observed_bytes_per_actor is '$slope' -- a zero or missing reading is not a measurement)"; }
[ "$slope" -lt "$PONY_REFERENCE" ] \
  || fail_cell "cell 2 ($slope B/actor is not under Pony's $PONY_REFERENCE B -- the stated goal is not met)"
gap=$(( slope - TOKIO_REFERENCE ))
echo "  shipping lane: $slope B/actor over $actors live actors -- under Pony's $PONY_REFERENCE B by $(( PONY_REFERENCE - slope )) B"
echo "  reported, not asserted: $gap B above Tokio's $TOKIO_REFERENCE B"

echo "== cell 3: ONE CAUSE PER READING -- the slope is the record plus one named term =="
# stage0 lane retired: stage 0 deleted. Cells 2b/3/3b reconciled the shipping slope through a Stage-0 slope (the bare
# pooled constructor): Stage-0 slope within [record, record + 12.5% + 8 B], and the shipping excess over it within
# [0, 64 B]. With no Stage-0 lane the same two bounds are composed on the shipping slope itself, no looser:
# record <= slope <= record + 12.5% + 8 B + 64 B. The second term is the boxed actor handle the LLVM lane mints
# (32 B, regression_1195's allocated-bytes counter; value_boundary_box_leak reports the same cost).
[ "$slope" -ge "$struct_bytes" ] \
  || fail_cell "cell 3 (the shipping slope $slope B is BELOW the record's $struct_bytes B -- RSS is undercounting and no headline here can be trusted)"
term_bound=$(( struct_bytes + struct_bytes / 8 + 8 + 64 ))
[ "$slope" -le "$term_bound" ] \
  || fail_cell "cell 3 (the shipping slope $slope B exceeds the record's $struct_bytes B plus 12.5% + 8 B plus one 64 B handle allocation ($term_bound B) -- a further per-actor allocation appeared and THAT is the next slice, not the struct)"
echo "  shipping slope $slope B vs record $struct_bytes B: the per-actor cost is the record plus $(( slope - struct_bytes )) B (bound $term_bound B)"

echo "== cell 4 (WATCHED RED): a grown record must break cell 1 =="
# Without this, cell 1 passes on a probe that stopped measuring; the mutation is made in a COPY of the runtime, never in the tree.
mkdir -p "$OUT/mutant/runtime"
# Only the runtime sources are copied; the mutation is confined to hey_runtime.c.
cp runtime/*.c runtime/*.h runtime/*.inc "$OUT/mutant/runtime/" 2>/dev/null \
  || fail_cell "cell 4 (could not copy the runtime sources to mutate -- without this the anchor check below misreports as 'the anchor is gone')"
[ -f "$OUT/mutant/$RUNTIME" ] \
  || fail_cell "cell 4 (the copied runtime is missing -- the mutation cannot be applied and the anchor check would misdiagnose it)"
# Anchored on the field the census reports an offset for, so a rename breaks the mutation loudly instead of silently applying to nothing.
if ! grep -q '  struct JytActor \*next_actor;' "$OUT/mutant/$RUNTIME"; then
  fail_cell "cell 4 (the mutation anchor 'next_actor' is gone -- the falsification would apply to nothing and pass vacuously)"
fi
awk '{ print; if ($0 == "  struct JytActor *next_actor;") print "  void *hey_footprint_mutation_probe;" }' \
  "$OUT/mutant/$RUNTIME" > "$OUT/mutant/$RUNTIME.new" && mv "$OUT/mutant/$RUNTIME.new" "$OUT/mutant/$RUNTIME"
grep -q 'hey_footprint_mutation_probe' "$OUT/mutant/$RUNTIME" \
  || fail_cell "cell 4 (the mutation did not apply)"
build_probe "$OUT/mutant/runtime" "$OUT/mutant-probe" \
  || { tail -20 "$OUT/mutant-probe.build.log" >&2; fail_cell "cell 4 (the mutated probe did not build, so the falsification never ran)"; }
"$OUT/mutant-probe" > "$OUT/mutant-census.txt" 2>&1 \
  || { cat "$OUT/mutant-census.txt" >&2; fail_cell "cell 4 (the mutated probe did not run)"; }
mutant_bytes=$(probe_field "$OUT/mutant-census.txt" actor_struct_bytes)
[ -n "$mutant_bytes" ] || fail_cell "cell 4 (the mutated census produced no reading)"
[ "$mutant_bytes" -gt "$struct_bytes" ] \
  || fail_cell "cell 4 (adding a pointer to the record did not move the census: $struct_bytes -> $mutant_bytes -- the probe is not measuring the struct)"
[ "$mutant_bytes" -gt "$STRUCT_CEILING" ] \
  || fail_cell "cell 4 (the grown record at $mutant_bytes B still fits under the $STRUCT_CEILING B ceiling -- cell 1 cannot fail and is not an assertion)"
echo "  a grown record measures $mutant_bytes B and breaks the ceiling: cell 1 can still fail"

echo "== cell 5: the slope is LINEAR, not a high-water reading =="
# The standing objection to any RSS claim: a per-live-actor high-water mark makes the slope fall as the population grows, a real per-actor cost holds it constant. Two populations, 4x apart.
small=$(( POPULATION / 4 ))
"$OUT/cap" "$small" > "$OUT/run-small.txt" 2>&1 \
  || { cat "$OUT/run-small.txt" >&2; fail_cell "cell 5 (the small-population run failed)"; }
small_actors=$(grep -o '^actors=[0-9]*' "$OUT/run-small.txt" | cut -d= -f2)
small_slope=$(grep -o '^observed_bytes_per_actor=[0-9]*' "$OUT/run-small.txt" | cut -d= -f2)
[ -n "$small_slope" ] && [ "$small_actors" -ge "$small" ] \
  || { cat "$OUT/run-small.txt" >&2; fail_cell "cell 5 (the small-population run produced no usable reading)"; }
# Within 25% of each other in BOTH directions. A ratio, never a pinned value.
[ "$small_slope" -le $(( slope * 5 / 4 )) ] && [ "$slope" -le $(( small_slope * 5 / 4 )) ] \
  || fail_cell "cell 5 (the slope moved from $small_slope B at $small_actors actors to $slope B at $actors -- it is not linear, so it is not a per-actor cost)"
echo "  $small_slope B at $small_actors actors, $slope B at $actors: constant across 4x"

echo "gate_actor_footprint: PASS"
