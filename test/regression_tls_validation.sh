#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
PORT=$((22000 + ($$ % 20000)))
LOG="build/tls-s-server.log"
APP="build/tls-live-client"
HTTP_APP="build/tls-live-http-client"
DOWNLOAD_APP="build/tls-live-download-client"
mkdir -p build
rm -f "$LOG" "$APP" "$APP.ll" "$HTTP_APP" "$HTTP_APP.c" "$DOWNLOAD_APP" "$DOWNLOAD_APP.ll" build/tls-live-download.bin
openssl s_server \
  -accept "127.0.0.1:$PORT" \
  -cert test/fixtures/tls/server-cert.pem \
  -key test/fixtures/tls/server-key.pem \
  -www -naccept 4 -quiet >"$LOG" 2>&1 &
SERVER_PID=$!
cleanup() {
  kill "$SERVER_PID" 2>/dev/null || true
  wait "$SERVER_PID" 2>/dev/null || true
}
trap cleanup EXIT INT TERM
sleep 0.3
# Every client is built by the product (`hey build`; formerly heyc build --backend llvm-direct and, for the HTTP
# client, heyc stage0-build: stage0 lane retired, stage 0 deleted).
[ -x build/jyt-selfc ] || { echo 'tls_validation: build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }
./bin/jayotee build test/fixtures/tls/live_client.jyt -o "$APP" >/dev/null
OUTPUT="$($APP "$PORT")"
EXPECTED='true
true
true
true
true
true
true'
if [ "$OUTPUT" != "$EXPECTED" ]; then
  printf '%s\n' "$OUTPUT" >&2
  cat "$LOG" >&2 || true
  exit 1
fi
./bin/jayotee build test/fixtures/tls/live_http_client.jyt -o "$HTTP_APP" >/dev/null
HTTP_OUTPUT="$($HTTP_APP "$PORT")"
HTTP_EXPECTED='true
true'
if [ "$HTTP_OUTPUT" != "$HTTP_EXPECTED" ]; then
  printf '%s\n' "$HTTP_OUTPUT" >&2
  cat "$LOG" >&2 || true
  exit 1
fi
./bin/jayotee build test/fixtures/tls/live_download_client.jyt -o "$DOWNLOAD_APP" >/dev/null
DOWNLOAD_OUTPUT="$("$DOWNLOAD_APP" "$PORT")"
DOWNLOAD_EXPECTED='true
true
true'
if [ "$DOWNLOAD_OUTPUT" != "$DOWNLOAD_EXPECTED" ]; then
  printf '%s\n' "$DOWNLOAD_OUTPUT" >&2
  cat "$LOG" >&2 || true
  exit 1
fi
wait "$SERVER_PID"
trap - EXIT INT TERM
printf 'TLS certificate and hostname validation regression ok\n'
