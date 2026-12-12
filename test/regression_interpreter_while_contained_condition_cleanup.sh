#!/usr/bin/env bash
# Repeated interpreted Web failures in a while condition must unwind the condition's owned copy
# and leave the process available for a later request.
set -euo pipefail
HEY_RUN="${HEY_RUN:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)/build/jayotee}"
ROOT="${HEY_REPO_ROOT:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
cd "$ROOT"
FIXTURE=test/fixtures/interpreter/while_contained_condition_error.jyt
WORK="$(mktemp -d "${TMPDIR:-/tmp}/hey-while-condition-cleanup.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT INT TERM

fail() { printf 'interpreter-condition-cleanup: FAIL %s\n' "$1" >&2; exit 1; }
[ -x "$ROOT/build/jayotee" ] || fail "missing interpreter build/jayotee (run make build/jayotee)"

status=0
JYT_ROOT="$ROOT" JYT_STDLIB_PATH="$ROOT/stdlib" timeout 10 "$HEY_RUN" "$FIXTURE" \
  >"$WORK/stdout" 2>"$WORK/stderr" || status=$?
[ "$status" = 0 ] || fail "interpreter exited $status"
printf '200\nhealthy\n' >"$WORK/expected"
diff -u "$WORK/expected" "$WORK/stdout" >&2 || fail 'contained failures prevented the sibling request'
[ "$(grep -c '^hey error: contained while condition failure$' "$WORK/stderr")" = 256 ] \
  || fail 'expected 256 contained condition failures'
! grep -q 'after.*condition' "$WORK/stdout" || fail 'code after a failed condition ran'
printf '%s\n' 'PASS: 256 failed while conditions returned 500 and a later request returned 200/healthy'
