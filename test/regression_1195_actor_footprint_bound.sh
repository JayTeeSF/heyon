#!/usr/bin/env sh
# BOUND decomposition (arm64 macOS): 80 sizeof(struct JytActor) + 32 boxed JytValue handle = 112 bytes/actor, from JYT_ALLOC_STATS xmalloc_bytes and never RSS; remove a term and lower BOUND in the SAME commit.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
WORK=build/regression-1195-actor-footprint-bound
rm -rf "$WORK"
mkdir -p "$WORK"

# Built with the product compiler (`bin/jayotee build`; formerly heyc build --backend llvm-direct, stage 0 is deleted).
# BOUND was measured on the stage-0 llvm-direct lane; it is not raised here. Re-measure on the product lane before
# touching it (the product always pools actors).
BOUND=112
[ -x build/jyt-selfc ] || { echo "regression 1195: FAIL build/jyt-selfc is missing (run make build/jyt-selfc)" >&2; exit 1; }

# Three rungs, not one: two independent marginals are needed because a single rung measures an average, which hides growth in N behind the fixed startup cost.
N1=1000
N2=5000
N3=9000

emit_ladder() {
  cat > "$2" <<HEY
actor FootprintIdle
  receive message
  exit
end

program
  let n = 0
  while n < $1
    let a = spawn FootprintIdle
    set n = n + 1
  end
  says n
end
HEY
}

bytes_for() {
  count="$1"
  emit_ladder "$count" "$WORK/ladder_$count.jyt"
  ./bin/jayotee build "$WORK/ladder_$count.jyt" -o "$WORK/ladder_$count" >/dev/null
  # JYT_ALLOC_STATS=1 is required: the allocation counters are opt-in and xmalloc_bytes reads 0 without it.
  JYT_ALLOC_STATS=1 "$WORK/ladder_$count" 2>"$WORK/stats_$count.txt" >/dev/null
  sed -n 's/.*"xmalloc_bytes":\([0-9]*\).*/\1/p' "$WORK/stats_$count.txt"
}

B1=$(bytes_for "$N1")
B2=$(bytes_for "$N2")
B3=$(bytes_for "$N3")

if [ -z "$B1" ] || [ -z "$B2" ] || [ -z "$B3" ]; then
  echo "regression 1195: no xmalloc_bytes in JYT_ALLOC_STATS output" >&2
  exit 1
fi

LOW=$(( (B2 - B1) / (N2 - N1) ))
HIGH=$(( (B3 - B2) / (N3 - N2) ))
LOW_REM=$(( (B2 - B1) % (N2 - N1) ))
HIGH_REM=$(( (B3 - B2) % (N3 - N2) ))

echo "regression 1195: xmalloc_bytes ${N1}=${B1} ${N2}=${B2} ${N3}=${B3}"
echo "regression 1195: marginal bytes/actor ${N1}->${N2}=${LOW} ${N2}->${N3}=${HIGH} bound=${BOUND} built_by=bin/jayotee build"

if [ "$LOW_REM" -ne 0 ] || [ "$HIGH_REM" -ne 0 ]; then
  echo "regression 1195: FAIL marginal cost is not a whole number of bytes per actor" >&2
  exit 1
fi

# SHAPE: the two marginals must be identical -- a cost rising with N fails here even when both rungs sit under the bound.
if [ "$LOW" -ne "$HIGH" ]; then
  echo "regression 1195: FAIL per-actor bytes not constant across N (${LOW} then ${HIGH})" >&2
  exit 1
fi

# BOUND: exact ceiling, not a trend.
if [ "$HIGH" -gt "$BOUND" ]; then
  echo "regression 1195: FAIL ${HIGH} bytes/actor exceeds the ${BOUND}-byte budget" >&2
  echo "regression 1195: see the decomposition at the top of this file before raising it" >&2
  exit 1
fi

echo 'actor footprint bound regression ok'
