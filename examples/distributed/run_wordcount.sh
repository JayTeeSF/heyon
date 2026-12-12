#!/bin/bash
# Driver: distributed MapReduce word-count over K real worker PROCESSES + 1
# coordinator, built once with `hey build` and run over plain TCP (localhost).
#
# Launches K workers on distinct ports (default 9310-9313), waits for them to
# bind, runs the coordinator (which connects to every worker and farms shards
# round-robin, then reduces the counts), then tears the workers down.
set -u

HERE="$(cd -- "$(dirname -- "$0")" && pwd)"
ROOT="$(cd -- "$HERE/../.." && pwd)"
cd "$ROOT"

HEY="${HEY:-$ROOT/bin/jayotee}"
EX="$HERE/06_wordcount.jyt"
BIN_DIR="$(mktemp -d "${TMPDIR:-/tmp}/hey-dist.XXXXXX")"
trap 'rm -rf "$BIN_DIR"' EXIT
BIN="$BIN_DIR/$(basename "$EX" .jyt)"
"$HEY" build "$EX" -o "$BIN" >/dev/null || { echo "== build failed: $(basename "$EX") =="; exit 1; }
MODE="tcp"
K="${K:-4}"
BASE="${BASE_PORT:-9310}"

mkdir -p "$ROOT/build/demo-data"

echo "== distributed wordcount: $K workers (tcp), base port $BASE =="

PIDS=()
SPECS=()
for ((i=0; i<K; i++)); do
  p=$((BASE + i))
  SPECS+=("127.0.0.1:$p")
  "$BIN" worker "$p" "$MODE" 2>&1 | sed "s/^/[worker:$p] /" &
  PIDS+=($!)
done

sleep 2

echo "== launching coordinator =="
START=$(date +%s)
"$BIN" coordinator "$BASE" "$MODE" "${SPECS[@]}" 2>&1 | sed "s/^/[coord] /"
CRC=${PIPESTATUS[0]}
END=$(date +%s)

sleep 1
for pid in "${PIDS[@]}"; do
  kill "$pid" 2>/dev/null
done
wait 2>/dev/null

echo "== coordinator exit rc=$CRC, wall $((END-START))s =="
echo "== output: $ROOT/build/demo-data/wordcount.json =="
exit "$CRC"
