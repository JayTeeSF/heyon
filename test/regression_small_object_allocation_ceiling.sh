#!/bin/sh
# Not a language spec: JYT_ALLOC_STATS counters read 0 when unset, so a default-corpus spec would compare 0 against 0 and pass forever -- this runs the probe with the flag EXPLICITLY ON and separately asserts the off-state still reads zero.
set -eu

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

# Caches must be private per run: the run cache keys on FIXTURE SOURCE, so a shared one can certify a binary built against a different runtime object.
JYT_RUN_CACHE_DIR="$WORK/run"
JYT_PARSER_CACHE_DIR="$WORK/parser"
JYT_SOURCE_INDEX_CACHE_DIR="$WORK/source-index"
JYT_RUNTIME_OBJECT_CACHE_DIR="$WORK/runtime-objects"
export JYT_RUN_CACHE_DIR JYT_PARSER_CACHE_DIR JYT_SOURCE_INDEX_CACHE_DIR JYT_RUNTIME_OBJECT_CACHE_DIR
mkdir -p "$JYT_RUN_CACHE_DIR" "$JYT_PARSER_CACHE_DIR" "$JYT_SOURCE_INDEX_CACHE_DIR" "$JYT_RUNTIME_OBJECT_CACHE_DIR"

fail() { printf 'regression_small_object_allocation_ceiling: %s\n' "$1" >&2; exit 1; }
step() { printf '== %s\n' "$1"; }

PROBE=test/fixtures/compiler/small_object_allocation_probe.jyt
[ -f "$PROBE" ] || fail "probe fixture missing: $PROBE"

step "1/4 build the probe"
[ -x build/jyt-selfc ] || fail 'build/jyt-selfc is missing (run make build/jyt-selfc)'
./bin/jayotee build "$PROBE" -o "$WORK/probe" > "$WORK/build.log" 2>&1 ||
  { cat "$WORK/build.log" >&2; fail "probe build failed"; }

step "2/4 off-state reads zero (the flag itself still works)"
env -u JYT_ALLOC_STATS "$WORK/probe" > "$WORK/off.txt" 2>/dev/null ||
  fail "probe failed with the counters off"
OFF_SMALL="$(sed -n '1p' "$WORK/off.txt")"
[ "$OFF_SMALL" = "0" ] ||
  fail "expected 0 xmalloc_calls with JYT_ALLOC_STATS unset, got '$OFF_SMALL' (the gate below would be measuring nothing)"

step "3/4 measure with the counters on"
JYT_ALLOC_STATS=1 "$WORK/probe" > "$WORK/on.txt" 2>/dev/null ||
  fail "probe failed with the counters on"
cat "$WORK/on.txt"

SMALL_XMALLOC="$(sed -n '1p' "$WORK/on.txt")"
WIDE_XMALLOC="$(sed -n '2p' "$WORK/on.txt")"
SMALL_COPIES="$(sed -n '3p' "$WORK/on.txt")"
WIDE_COPIES="$(sed -n '4p' "$WORK/on.txt")"

for v in "$SMALL_XMALLOC" "$WIDE_XMALLOC" "$SMALL_COPIES" "$WIDE_COPIES"; do
  case "$v" in
    ''|*[!0-9]*) fail "probe emitted a non-numeric counter: '$v'" ;;
  esac
done

step "4/4 assert the ceilings"

# (a) Counters must be live; a zero here makes every assertion below vacuous.
[ "$SMALL_XMALLOC" -gt 0 ] || fail "counters read zero with JYT_ALLOC_STATS=1; gate is vacuous"
[ "$SMALL_COPIES" -gt 0 ] || fail "strdup counter read zero with JYT_ALLOC_STATS=1; gate is vacuous"

# Keep this an `if`, not `[ ... ] && x=y`: under `set -e` the AND-OR list exits non-zero when the test is false.
if [ "$WIDE_XMALLOC" -ge "$SMALL_XMALLOC" ]; then
  CLONE_SPREAD="$(( WIDE_XMALLOC - SMALL_XMALLOC ))"
else
  CLONE_SPREAD="$(( SMALL_XMALLOC - WIDE_XMALLOC ))"
fi
# (b) Gate the DIFFERENCE, not an absolute ceiling: both sizes measure 502 today, and per-entry allocation would put n=46 ~4400 above n=2, a gap no loose ceiling separates.
[ "$CLONE_SPREAD" -lt 100 ] ||
  fail "clone allocation is no longer size-independent: n=2 cost $SMALL_XMALLOC xmalloc calls, n=46 cost $WIDE_XMALLOC, spread $CLONE_SPREAD (>= 100 means per-entry allocation is back)"

# (c) No fixed cost on small objects: n=2 must never cost more allocator calls than n=46.
[ "$SMALL_XMALLOC" -le "$WIDE_XMALLOC" ] ||
  fail "n=2 cost $SMALL_XMALLOC xmalloc calls but n=46 cost $WIDE_XMALLOC: the representation has a fixed cost that falls on small objects"

# (c2) ABSOLUTE SANITY CEILING on the small case, well clear of today's 502.
[ "$SMALL_XMALLOC" -lt 800 ] ||
  fail "small-object (n=2) allocation regressed: 100 clones cost $SMALL_XMALLOC xmalloc calls, ceiling 800"

# (d) Perceus take_receiver + SDS key sharing makes `set build_wide = put(build_wide, k, 1)` linear O(N)
# (ratio ~24x for n=46 vs n=2: 48 vs 2 key copies), never quadratic O(N^2) (> 100x). Enforce both the linear
# floor (all 46 keys counted) and the linear ceiling (no regression back to quadratic spine copying).
LINEAR_FLOOR="$(( SMALL_COPIES * 20 ))"
QUAD_CEILING="$(( SMALL_COPIES * 40 ))"
if [ "$WIDE_COPIES" -lt "$LINEAR_FLOOR" ] || [ "$WIDE_COPIES" -ge "$QUAD_CEILING" ]; then
  fail "construction curve left linear O(N) band: n=2 cost $SMALL_COPIES key copies, n=46 cost $WIDE_COPIES, expected [$LINEAR_FLOOR, $QUAD_CEILING)"
fi

printf 'receipt: 100 clones n=2=%s xmalloc, n=46=%s xmalloc, spread=%s (size-independent); key copies n=2=%s n=46=%s (linear band [%s,%s))\n' \
  "$SMALL_XMALLOC" "$WIDE_XMALLOC" "$CLONE_SPREAD" "$SMALL_COPIES" "$WIDE_COPIES" "$LINEAR_FLOOR" "$QUAD_CEILING"
echo 'small object allocation ceiling regression ok'
