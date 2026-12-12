#!/usr/bin/env sh
# Dynamic function capacity contract (rewritten per the retired HEY_REPL_MAX_FUNCTIONS=4096 contract):
# a program declaring 4,100 functions (exceeding the retired 4,096 fixed-table ceiling) compiles and executes
# cleanly with zero dropped declarations and exact return values across the table.
set -eu
HEY_RUN="${HEY_RUN:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)/build/jayotee}"
REPO_ROOT="${HEY_REPO_ROOT:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
cd "$REPO_ROOT"
. ./libexec/htgz-env.sh

[ -x "$HEY_RUN" ] || { printf '%s\n' "missing $HEY_RUN; run make build/jayotee" >&2; exit 1; }

COUNT=4100
WORK="${BUILD_DIR:-$REPO_ROOT/build/regression-function-table-overflow}"
rm -rf "$WORK"
mkdir -p "$WORK"
SRC="$WORK/overflow.jyt"

awk -v n="$COUNT" 'BEGIN {
  for (i = 0; i < n; i++) {
    printf "fn gen_fn_%d()\n  return %d\nend\n\n", i, i
  }
  printf "program\n  says gen_fn_0()\n  says gen_fn_2048()\n  says gen_fn_%d()\nend\n", n - 1
}' > "$SRC"

set +e
"$HEY_RUN" "$SRC" >"$WORK/out" 2>"$WORK/err"
status=$?
set -e

printf 'functions=%s exit_status=%s\n' "$COUNT" "$status"

if [ "$status" -ne 0 ]; then
  printf 'FAIL: 4100-function program exited %s:\n' "$status" >&2
  cat "$WORK/err" >&2
  exit 1
fi

expected="$(printf '0\n2048\n4099')"
actual="$(cat "$WORK/out")"
if [ "$actual" != "$expected" ]; then
  printf 'FAIL: unexpected stdout (got %s, expected %s)\n' "$actual" "$expected" >&2
  exit 1
fi

printf 'PASS: dynamic function table compiled and executed %s functions cleanly.\n' "$COUNT"
exit 0
