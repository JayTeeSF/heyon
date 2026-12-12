#!/bin/bash
# Drive a two-process same-host distributed demo (DEVELOPMENT milestone over
# plain TCP; the TLS/two-node run is the acceptance bar).
#
# Usage: run_demo.sh <example.jyt> [port]
#   Starts node B (server) in the background, then node A (client) in the
#   foreground, printing both processes' output with a [B]/[A] prefix.
#
# Env: HEY may name the hey command (default: this checkout's bin/jayotee). The example is
#      built once with `hey build`; both nodes run that binary in their role.
set -u

HERE="$(cd -- "$(dirname -- "$0")" && pwd)"
ROOT="$(cd -- "$HERE/../.." && pwd)"
EXAMPLE="${1:-$HERE/01_ping_pong.jyt}"
PORT="${2:-9101}"
MODE="${3:-tls}"   # 'tls' (default; acceptance path, needs certs via HEY_DIST_*) | 'tcp' (explicit same-host dev, no certs)

HEY="${HEY:-$ROOT/bin/jayotee}"
BIN_DIR="$(mktemp -d "${TMPDIR:-/tmp}/hey-dist.XXXXXX")"
trap 'rm -rf "$BIN_DIR"' EXIT
BIN="$BIN_DIR/$(basename "$EXAMPLE" .jyt)"
"$HEY" build "$EXAMPLE" -o "$BIN" >/dev/null || { echo "== build failed: $(basename "$EXAMPLE") =="; exit 1; }

run_node() { # role port
  "$BIN" "$1" "$2" "$MODE"
}

echo "== demo: $(basename "$EXAMPLE") on port $PORT (mode $MODE) =="

# Start server (node B) in the background.
run_node server "$PORT" 2>&1 | sed 's/^/[B] /' &
SERVER_PIPE=$!

# Give B a moment to bind + start accepting.
sleep 1

# Run client (node A) in the foreground.
run_node client "$PORT" 2>&1 | sed 's/^/[A] /'
CLIENT_RC=${PIPESTATUS[0]}

wait "$SERVER_PIPE" 2>/dev/null
echo "== client exit rc=$CLIENT_RC =="
exit "$CLIENT_RC"
