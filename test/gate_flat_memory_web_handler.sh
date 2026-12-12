#!/usr/bin/env sh
# =====================================================================================================
# THE FLAT-MEMORY GATE FOR A WEB HANDLER
# =====================================================================================================
# With precise reference counting a server's memory tracks the requests in flight, not the requests served.
# This gate calls each handler of the bench web server (benchmarks/web/harness/gen_real_server.sh: /plain,
# /json and /params) N and 4N times in one process, dropping every response before making the next, and
# fails when the peak memory footprint at 4N exceeds the footprint at N by more than ALLOWANCE bytes.
#
# A per-request leak of B bytes grows the footprint by about 3N*B, so with N = 5000 a single lost 128-byte
# buffer per response adds about 2 MB, eight times the allowance. Allocator noise between the two runs of a
# flat handler stays under 100 KB on macOS.
#
# KNOWN_RED lists handlers that are measured to grow on this release. They are reported, not failed. A
# handler on the list that turns flat FAILS the gate, so the list is shortened on purpose and the check
# starts guarding that handler at once.
#   Empty since 0.99.589a: json_ep and params_ep grew on 588a because Json.encode lowers to the to_json runtime
#   row, whose result was not declared owned, so every response lost the encoded body (one 128-byte block per
#   call). 589a declares every box and raw-string result (and every boxed argument) owned or borrowed.
#
# The plain handler is the control that proves the measurement can pass: it is never on KNOWN_RED.
#
# Usage: test/gate_flat_memory_web_handler.sh
set -eu
REPO_ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$REPO_ROOT"
. ./libexec/htgz-env.sh >/dev/null
REPO_ROOT="$HTGZ_ROOT"

WORK="${BUILD_DIR:-$REPO_ROOT/build}/gate-flat-memory-web-handler"
rm -rf "$WORK"; mkdir -p "$WORK"
FIXTURE=test/fixtures/flat_memory/web_handler_loop.jyt
SMALL=5000
LARGE=20000
ALLOWANCE=262144
KNOWN_RED=''

fail() { printf 'flat-memory: FAIL %s\n' "$1" >&2; exit 1; }
say() { printf 'flat-memory: %s\n' "$1"; }

[ -x /usr/bin/time ] || { say 'SKIPPED -- no /usr/bin/time on this host'; exit 0; }
case "$(uname -s)" in
  Darwin) ;;
  *) say 'SKIPPED -- the peak memory footprint is read from macOS /usr/bin/time -l'; exit 0 ;;
esac

build() { # $1 = handler, $2 = iterations
  out="$WORK/$1_$2"
  sed -e "s/@N@/$2/g" -e "s/@HANDLER@/$1/g" "$FIXTURE" > "$out.jyt"
  bin/jayotee build "$out.jyt" -o "$out" > "$out.build.log" 2>&1 || fail "$1 at $2: build failed; see $out.build.log"
  [ "$(env -i "$out")" = "$(($2 * 200))" ] || fail "$1 at $2: wrong answer (every response must have status 200)"
}

footprint() { # $1 = binary; prints the peak memory footprint in bytes
  env -i /usr/bin/time -l "$1" 2>"$1.time" >/dev/null || fail "$1 did not run cleanly; see $1.time"
  bytes=$(sed -n 's/^ *\([0-9][0-9]*\) *peak memory footprint.*/\1/p' "$1.time")
  [ -n "$bytes" ] || fail "could not read the peak memory footprint; see $1.time"
  printf '%s' "$bytes"
}

# The growth of one handler: the smallest 4N footprint minus the largest N footprint over three runs each,
# so allocator noise can only make a growing handler look flatter, never make a flat one look grown.
growth() { # $1 = handler
  small_max=0; large_min=''
  for run in 1 2 3; do
    s=$(footprint "$WORK/$1_$SMALL"); [ "$s" -gt "$small_max" ] && small_max=$s
    l=$(footprint "$WORK/$1_$LARGE"); { [ -z "$large_min" ] || [ "$l" -lt "$large_min" ]; } && large_min=$l
  done
  printf '%s %s %s' "$small_max" "$large_min" "$((large_min - small_max))"
}

failures=0
for handler in plain_ep json_ep params_ep; do
  build "$handler" "$SMALL"
  build "$handler" "$LARGE"
  measured=$(growth "$handler") || fail "$handler: the footprint measurement failed"
  set -- $measured
  line="$handler: peak footprint $1 bytes at $SMALL calls, $2 bytes at $LARGE calls, growth $3 (allowance $ALLOWANCE)"
  known=no
  case " $KNOWN_RED " in *" $handler "*) known=yes ;; esac
  if [ "$3" -le "$ALLOWANCE" ]; then
    if [ "$known" = yes ]; then
      say "$line -- UNEXPECTED FLAT: remove $handler from KNOWN_RED in $0"
      failures=$((failures + 1))
    else
      say "$line -- flat"
    fi
  else
    if [ "$known" = yes ]; then
      say "$line -- KNOWN RED on this release (0.99.589a fixes the to_json result ownership)"
    else
      say "$line -- GROWS: a value is lost per response"
      failures=$((failures + 1))
    fi
  fi
done

[ "$failures" -eq 0 ] || fail "$failures handler(s) disagree with the gate's expectation; evidence in $WORK"
say "GREEN (known red: $KNOWN_RED)"
