#!/usr/bin/env sh
# An exited actor's record is freed once nothing refers to it (a counted actor handle), so spawning and exiting
# millions of short-lived actors keeps memory flat. Replaces the known-red row actor_join_tombstone_unbounded.
#
#   [SMALL=20000] [LARGE=400000] sh test/gate_actor_record_reclaimed.sh
#
# The compiled route is the product (bin/jayotee build). stage0 lane retired: stage 0 deleted (cell 1 was the Stage-0 C
# backend; the product route carries the same flat-memory and stale-handle assertions).
#
# Watched red (November 5, 2026): the tree before the counted handle grows about 150 bytes per spawn on both routes.
set -eu
HEY_RUN="${HEY_RUN:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)/build/jayotee}"
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
. "$ROOT/tools/time_rss.sh"
cd "$ROOT"
unset JYT_SELFC_DRIVER HEY_STDLIB_HEYC HEY_SELFC_SEED_COMPILER 2>/dev/null || true

OUT="${TMPDIR:-/tmp}/hey-actor-record-reclaimed.$$"
mkdir -p "$OUT"
trap 'rm -rf "$OUT"' EXIT INT TERM

HEY="$ROOT/bin/jayotee"
# A missing product compiler is a failure, never a skip.
[ -x "$ROOT/build/jyt-selfc" ] || { echo "gate_actor_record_reclaimed: FAILED build/jyt-selfc is missing (run make build/jyt-selfc)" >&2; exit 1; }
SMALL="${SMALL:-20000}"
LARGE="${LARGE:-400000}"
CHURN=test/fixtures/actors/actor_churn.jyt
# Bytes of peak memory per extra spawn. A kept record costs about 100-150; a freed one costs nothing.
SLOPE_CEILING=16

fail_cell() {
  echo "gate_actor_record_reclaimed: FAILED at $1" >&2
  exit 1
}

# peak <label> <command...>: runs it, checks it finished and counted every message, prints its peak resident bytes.
peak() {
  label=$1; shift
  if ! hey_time_run "$@" > "$OUT/$label.out" 2> "$OUT/$label.time"; then
    cat "$OUT/$label.out" "$OUT/$label.time" >&2
    fail_cell "$label (the run failed; no memory reading is taken from a failed process)"
  fi
  hey_max_rss_bytes "$OUT/$label.time" \
    || fail_cell "$label (no peak memory line)"
}

check_route() { # check_route <name> <command prefix...>
  name=$1; shift
  a=$(peak "$name-small" "$@" "$SMALL")
  grep -q "^seen=$SMALL\$" "$OUT/$name-small.out" || fail_cell "$name (the small run lost messages)"
  b=$(peak "$name-large" "$@" "$LARGE")
  grep -q "^seen=$LARGE\$" "$OUT/$name-large.out" || fail_cell "$name (the large run lost messages)"
  slope=$(awk -v a="$a" -v b="$b" -v s="$SMALL" -v l="$LARGE" 'BEGIN{printf "%.1f", (b-a)/(l-s)}')
  echo "  $name: peak $a B at $SMALL spawns, $b B at $LARGE spawns: $slope B per extra spawn (ceiling $SLOPE_CEILING)"
  awk -v x="$slope" -v c="$SLOPE_CEILING" 'BEGIN{exit !(x <= c)}' \
    || fail_cell "$name ($slope B per spawn: exited actors' records are being kept)"
}

echo "== cell 1: compiled (product, bin/jayotee build) churn keeps memory flat =="
"$HEY" build "$CHURN" -o "$OUT/churn" > "$OUT/build.txt" 2>&1 || { cat "$OUT/build.txt" >&2; fail_cell "cell 1 (build)"; }
check_route compiled "$OUT/churn"

echo "== cell 2: interpreted churn keeps memory flat =="
check_route interpreted "$HEY_RUN" "$CHURN"

echo "== cell 3: a second handle to a joined actor (join sets its own operand to nil) still answers cleanly =="
cat > "$OUT/stale.jyt" <<'EOF'
actor once
  receive msg
  exit
end

actor sender(target)
  receive msg
  send target, msg
  says "sent to a finished actor"
  exit
end

program
  let a = spawn once
  let kept = a
  send a, 1
  join a
  says actor_info(kept).status
  send kept, 2
  let other = spawn sender(kept)
  let watched = other
  send other, 3
  join other
  says actor_info(watched).status
  says 'main continues'
end
EOF
"$HEY_RUN" "$OUT/stale.jyt" > "$OUT/stale.out" 2>&1 || { cat "$OUT/stale.out" >&2; fail_cell "cell 3 (interpreted run failed)"; }
"$HEY" build "$OUT/stale.jyt" -o "$OUT/stale" > "$OUT/stale-build.txt" 2>&1 || { cat "$OUT/stale-build.txt" >&2; fail_cell "cell 3 (build)"; }
"$OUT/stale" > "$OUT/stale-native.out" 2>&1 || { cat "$OUT/stale-native.out" >&2; fail_cell "cell 3 (compiled run failed)"; }
printf 'joined\nsent to a finished actor\njoined\nmain continues\n' > "$OUT/stale.expected"
cmp -s "$OUT/stale.out" "$OUT/stale.expected" || { diff "$OUT/stale.expected" "$OUT/stale.out" >&2; fail_cell "cell 3 (interpreted)"; }
cmp -s "$OUT/stale-native.out" "$OUT/stale.expected" || { diff "$OUT/stale.expected" "$OUT/stale-native.out" >&2; fail_cell "cell 3 (compiled)"; }
echo "  both routes: joined / sent to a finished actor / joined / main continues"

echo "gate_actor_record_reclaimed: PASS"
