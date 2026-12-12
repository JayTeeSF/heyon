#!/usr/bin/env bash
# The stack-limit half of the safepoint contract (owner B): a frame below the thread's guard becomes the
# ordinary runtime error "stack overflow" at the safe point. In a unit with a recovery point only that unit
# ends; on the main thread with none the process fails fast with exit 70; a spurious slow-path call returns.
set -euo pipefail
for v in $(env | sed -n 's/^\(HEY_[A-Z0-9_]*\)=.*/\1/p'); do unset "$v"; done
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT="$(mktemp -d "${TMPDIR:-/tmp}/hey-safepoint.XXXXXX")"
trap 'rm -rf "$OUT"' EXIT
DL=''
[ "$(uname -s)" != Linux ] || DL='-ldl'
${CC:-cc} -O0 -g -Wall -Wextra -Werror -std=c11 -pthread -Iruntime -DHEY_VERSION='"gate"' \
  $(bin/subcmds/jayotee-openssl-flags cflags) test/fixtures/native/safepoint_stack_driver.c runtime/jyt_runtime_bundle.c \
  $(bin/subcmds/jayotee-openssl-flags libs) $DL -lm -o "$OUT/probe"

"$OUT/probe" unit
"$OUT/probe" spurious
"$OUT/probe" timeout
( ulimit -s 4096 2>/dev/null || true; "$OUT/probe" main_headroom )

set +e
"$OUT/probe" main > "$OUT/main.out" 2> "$OUT/main.err"
status=$?
set -e
[ "$status" -eq 70 ] || { echo "main-thread overflow exited $status, expected 70" >&2; cat "$OUT/main.err" >&2; exit 1; }
grep -qx 'before' "$OUT/main.out" || { echo 'main-thread overflow lost earlier stdout' >&2; exit 1; }
grep -Eq '^hey error: (stack_overflow: )?stack overflow' "$OUT/main.err" || { echo 'main-thread overflow did not report stack overflow' >&2; head -3 "$OUT/main.err" >&2; exit 1; }
! grep -q unreachable "$OUT/main.out" || { echo 'main thread ran past the overflow' >&2; exit 1; }
echo 'gate_safepoint_stack_limit: PASS unit=recovered main=exit70 main_headroom=rlimit spurious=returns timeout=unit-only'
