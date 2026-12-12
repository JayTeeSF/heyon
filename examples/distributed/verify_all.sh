#!/bin/bash
# Drive all three same-host distributed demos (DEVELOPMENT milestone over plain
# TCP) and assert each produced its expected observable. This is NOT the
# acceptance bar — TLS-authenticated two-node operation is. See module headers
# for the TLS/two-node seams.
#
# run_demo.sh builds each example once with `hey` (HEY, default this checkout's
# bin/jayotee) and runs the binary in both roles. Ports are overridable via $BASE_PORT.
set -u
HERE="$(cd -- "$(dirname -- "$0")" && pwd)"
BASE_PORT="${BASE_PORT:-9201}"
fail=0

check() { # label file port needle
  echo "--- $1 ---"
  # This harness is the same-host TCP dev milestone: force mode 'tcp' explicitly
  # (run_demo.sh now defaults to the 'tls' acceptance path, which needs certs).
  out="$("$HERE/run_demo.sh" "$HERE/$2" "$3" tcp 2>&1)"
  echo "$out"
  if printf '%s' "$out" | grep -qF "$4"; then
    echo "OK: $1"
  else
    echo "FAIL: $1 (missing: $4)"
    fail=1
  fi
  echo
}

check "01 ping/pong (Remote.call request/reply)" 01_ping_pong.jyt   "$BASE_PORT"       "A got reply=pong"
check "02 remote actor (Remote.send to mailbox)" 02_remote_actor.jyt "$((BASE_PORT+1))" "B inbox received event=user_joined"
check "03 remote monitor (NODE_DOWN/DOWN)"       03_remote_monitor.jyt "$((BASE_PORT+2))" "A watcher NODE_DOWN node=B"

if [ "$fail" = 0 ]; then
  echo "ALL DISTRIBUTED DEMOS PASSED (same-host TCP dev milestone)"
else
  echo "SOME DISTRIBUTED DEMOS FAILED"
fi
exit "$fail"
