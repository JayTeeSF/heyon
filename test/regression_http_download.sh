#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
PORT=$((24000 + ($$ % 20000)))
DEST="build/http-download-fixture.bin"
SERVER="build/http-download-server"
CLIENT="build/http-download-client"
rm -f "$DEST" "$SERVER" "$SERVER.c" "$CLIENT" "$CLIENT.ll"
# Server and client are built with the product compiler (`hey build`); stage 0 is deleted. A missing product
# compiler is a failure, never a skip.
[ -x "$ROOT/build/jyt-selfc" ] || { echo 'http download: build/jyt-selfc is missing; run make build/jyt-selfc' >&2; exit 1; }
./bin/jayotee build test/fixtures/http/download_server.jyt -o "$SERVER" >/dev/null
./bin/jayotee build test/fixtures/http/download_client.jyt -o "$CLIENT" >/dev/null
"$SERVER" "$PORT" >build/http-download-server.log 2>&1 &
SERVER_PID=$!
cleanup() {
  kill "$SERVER_PID" 2>/dev/null || true
  wait "$SERVER_PID" 2>/dev/null || true
}
trap cleanup EXIT INT TERM
sleep 0.2
OUTPUT="$("$CLIENT" "$PORT" "$DEST")"
EXPECTED='true
true
true
true'
if [ "$OUTPUT" != "$EXPECTED" ]; then
  printf '%s\n' "$OUTPUT" >&2
  cat build/http-download-server.log >&2 || true
  exit 1
fi
wait "$SERVER_PID"
trap - EXIT INT TERM
printf 'byte-preserving redirect and chunked HTTP download regression ok\n'
