#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"
work="$(mktemp -d)"
port="${HEY_WEB_HEALTH_PORT:-3072}"
srv=""
cleanup() {
  if [ -n "$srv" ]; then
    kill "$srv" 2>/dev/null || true
    wait "$srv" 2>/dev/null || true
  fi
  rm -rf "$work"
}
trap cleanup EXIT

fail() { echo "web-secure-health: FAIL: $*" >&2; exit 1; }

if lsof -nP -iTCP:"$port" -sTCP:LISTEN >/dev/null 2>&1; then
  fail "port $port already in use"
fi

# The product lane (`hey build`; the Web middleware constructors and Web.stack are stdlib archive members since
# 2026-09-08, before which this fixture built only on stage0) serves the fixture. stage0 lane retired: stage 0
# deleted -- the former stage0-build oracle lane is gone and HEY_WEB_HEALTH_LANE=stage0 is refused. A lane that
# refuses to build is a FAIL, not a fallback. RED: a non-200 status, a wrong body, any missing security header.
lane="${HEY_WEB_HEALTH_LANE:-build}"
[ -x build/jyt-selfc ] || fail "build/jyt-selfc is missing (run make build/jyt-selfc)"
# The fixture is checked in on port 3072 (held by another live server on some hosts): HEY_WEB_HEALTH_PORT re-pins
# a work copy so the fixture under test and the port curled are always the same one.
fixture="test/fixtures/compiler/web_secure_health_server.jyt"
if [ "$port" != 3072 ]; then
  sed "s/port: 3072/port: $port/" "$fixture" >"$work/web_secure_health_server.jyt"
  fixture="$work/web_secure_health_server.jyt"
fi
serve_lane() {
  local how="$1"
  ./bin/jayotee build "$fixture" -o "$work/server-$how" >"$work/build-$how.log" 2>&1 \
    || fail "fixture failed to build on the $how lane: $(tail -20 "$work/build-$how.log")"
  "$work/server-$how" >"$work/server.log" 2>&1 &
  srv=$!
}

check_lane() {
  local how="$1"
  serve_lane "$how"

  for _ in $(seq 1 60); do
    if lsof -nP -iTCP:"$port" -sTCP:LISTEN >/dev/null 2>&1; then
      break
    fi
    sleep 0.25
  done

  lsof -nP -iTCP:"$port" -sTCP:LISTEN >/dev/null 2>&1 \
    || fail "server never listened: $(tail -20 "$work/server.log")"

  curl -sS -i --max-time 5 "http://127.0.0.1:$port/health" >"$work/response.txt" \
    || fail "curl failed: $(cat "$work/response.txt" 2>/dev/null || true)"

  status_line="$(sed -n '1p' "$work/response.txt" | tr -d '\r')"
  body="$(tail -n 1 "$work/response.txt" | tr -d '\r')"
  [ "$status_line" = "HTTP/1.1 200 OK" ] || fail "expected HTTP 200, got: $status_line"
  [ "$body" = '{"status":"ok"}' ] || fail "expected health JSON body, got: $body"
  grep -qi '^x-content-type-options: nosniff' "$work/response.txt" || fail "missing nosniff header"
  grep -qi '^x-frame-options: DENY' "$work/response.txt" || fail "missing frame-deny header"
  grep -qi '^referrer-policy: no-referrer' "$work/response.txt" || fail "missing referrer-policy header"
  grep -qi "^content-security-policy: default-src 'self'" "$work/response.txt" || fail "missing csp header"
  kill "$srv" 2>/dev/null || true
  wait "$srv" 2>/dev/null || true
  srv=""
  for _ in $(seq 1 40); do
    lsof -nP -iTCP:"$port" -sTCP:LISTEN >/dev/null 2>&1 || break
    sleep 0.25
  done
  echo "web-secure-health: $how lane OK"
}

case "$lane" in
  both|build) check_lane build ;;
  stage0) fail "HEY_WEB_HEALTH_LANE=stage0: stage0 lane retired (stage 0 deleted)" ;;
  *) fail "unknown HEY_WEB_HEALTH_LANE: $lane" ;;
esac

echo "web-secure-health: PASS"
