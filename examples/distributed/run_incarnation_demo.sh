#!/bin/bash
# Stale-incarnation falsification + reconnect-after-restart, end-to-end over the
# real transport. Runs 04_stale_incarnation.hey TWICE on the same port: each run
# starts a FRESH node B (a new random incarnation = a "restart"). Asserts:
#   (1) in each run, the stale RemotePid (prior incarnation) is REJECTED server-
#       side (B serve event=stale_incarnation) and NOT routed, while the current-
#       incarnation call is answered (reply=pong);
#   (2) across the two runs A observes B under DIFFERENT incarnations — i.e. a
#       reconnect after a restart sees a NEW logical runtime, not a resurrected one.
# This is the same-host L2-PREFLIGHT of the stale-incarnation invariant; the real
# two-machine gate runs the same script on the Linux seat.
set -u
HERE="$(cd -- "$(dirname -- "$0")" && pwd)"
MODE="${1:-tcp}"      # tcp | tls
PORT="${2:-9620}"
EXAMPLE="$HERE/04_stale_incarnation.hey"
fail=0

run_once() { timeout 30 "$HERE/run_demo.sh" "$EXAMPLE" "$PORT" "$MODE" 2>&1; }

check_run() { # label output
  local label="$1" out="$2"
  if printf '%s' "$out" | grep -qF "B serve event=stale_incarnation" \
     && printf '%s' "$out" | grep -qF "A current-incarnation call reply=pong"; then
    echo "OK: $label — stale REJECTED (not routed) + current-incarnation call answered"
  else
    echo "FAIL: $label — expected a stale_incarnation rejection AND a pong reply"
    printf '%s\n' "$out" | grep -E "event=|reply=|WRONGLY|dispatched|peer_incarnation" | sed 's/^/    /'
    fail=1
  fi
  if printf '%s' "$out" | grep -qF "WRONGLY DELIVERED"; then
    echo "FAIL: $label — a stale-incarnation frame was WRONGLY DELIVERED"
    fail=1
  fi
}

inc_of() { printf '%s' "$1" | grep -oE 'peer_incarnation=[A-Za-z0-9-]+' | head -1 | cut -d= -f2; }

echo "== stale-incarnation falsification ($MODE), port $PORT =="
out1="$(run_once)"; check_run "run1 (B#1)" "$out1"; inc1="$(inc_of "$out1")"
out2="$(run_once)"; check_run "run2 (B#2)" "$out2"; inc2="$(inc_of "$out2")"

echo "== reconnect-after-restart: B#1 incarnation=$inc1  B#2 incarnation=$inc2 =="
if [ -n "$inc1" ] && [ -n "$inc2" ] && [ "$inc1" != "$inc2" ]; then
  echo "OK: restarted node presents a DIFFERENT incarnation (no silent resurrection)"
else
  echo "FAIL: expected two non-empty, DIFFERENT incarnations across the restart"
  fail=1
fi

if [ "$fail" = 0 ]; then
  echo "STALE-INCARNATION PREFLIGHT PASSED ($MODE)"
else
  echo "STALE-INCARNATION PREFLIGHT FAILED ($MODE)"
fi
exit "$fail"
