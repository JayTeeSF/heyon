#!/usr/bin/env sh
# Acceptance: a Hey TLS server (Tls.listen + Tls.accept / SSL_accept) and a Hey
# Tls.connect client complete a handshake and round-trip a binary payload both ways
# over Io.write_all / Io.read_exact (Bytes, binary-safe), and the client rejects a
# mismatched-hostname peer. Server accept reuses the JYT_IO_TLS read/write path.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
PORT=$((42000 + ($$ % 20000)))
SERVER_APP="build/tls-server-accept"
CLIENT_APP="build/tls-roundtrip-client"
SERVER_LOG="build/tls-server-accept.log"
mkdir -p build
rm -f "$SERVER_APP" "$SERVER_APP.c" "$SERVER_APP.ll" "$CLIENT_APP" "$CLIENT_APP.c" "$CLIENT_APP.ll" "$SERVER_LOG"

# Both apps are built by the product (`hey build`). They were built with stage0-build (the C-transpile backend, then
# the only compiled route with full Bytes support); stage0 lane retired: stage 0 deleted.
[ -x build/jyt-selfc ] || { echo 'tls_server_accept: build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }
./bin/jayotee build test/fixtures/tls/server_accept.jyt -o "$SERVER_APP" >/dev/null
./bin/jayotee build test/fixtures/tls/roundtrip_client.jyt -o "$CLIENT_APP" >/dev/null

"$SERVER_APP" "$PORT" >"$SERVER_LOG" 2>&1 &
SERVER_PID=$!
cleanup() {
  kill "$SERVER_PID" 2>/dev/null || true
  wait "$SERVER_PID" 2>/dev/null || true
}
trap cleanup EXIT INT TERM
sleep 0.5

CLIENT_OUTPUT="$("$CLIENT_APP" "$PORT")"
wait "$SERVER_PID"
trap - EXIT INT TERM
SERVER_OUTPUT="$(cat "$SERVER_LOG")"

CLIENT_EXPECTED='true
true
true
true
true'
SERVER_EXPECTED='true
true
true
true'

status=0
if [ "$CLIENT_OUTPUT" != "$CLIENT_EXPECTED" ]; then
  echo "client output mismatch:" >&2
  printf '%s\n' "$CLIENT_OUTPUT" >&2
  status=1
fi
if [ "$SERVER_OUTPUT" != "$SERVER_EXPECTED" ]; then
  echo "server output mismatch:" >&2
  printf '%s\n' "$SERVER_OUTPUT" >&2
  status=1
fi
if [ "$status" -ne 0 ]; then
  exit 1
fi
printf 'TLS server-side accept round-trip regression ok\n'
