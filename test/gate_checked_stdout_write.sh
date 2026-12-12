#!/bin/sh
# A checked write to stdout tells a failed write from a written one, on the compiled route. The program writes one
# line with Io.write_all(stdout(), ...) and exits 0 when the Result is ok, and fails (exit 70) with the Result's message on stderr
# when it is not.
#   - stdout open: exit 0, the line on stdout, nothing on stderr;
#   - stdout closed (>&-): exit 70 and a message on stderr. RED control: the same program writing with `says`
#     (which answers nothing) cannot tell, and exits 0.
# Usage: sh test/gate_checked_stdout_write.sh   (needs make all)
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
for v in $(env | sed -n 's/^\(HEY_[A-Za-z0-9_]*\)=.*/\1/p'); do unset "$v"; done
WORK=$(mktemp -d "${TMPDIR:-/tmp}/gate-checked-stdout.XXXXXX")
trap 'rm -rf "$WORK"' EXIT
fail() { echo "gate_checked_stdout_write: FAIL: $*" >&2; exit 1; }
build() { # build SOURCE OUTPUT LOG
  (cd "$WORK" && env JYT_ROOT="$ROOT" JYT_STDLIB_PATH="$ROOT/stdlib" JYT_COMPILER_BUILD_DIR="$ROOT/build" \
    HEY_SELFC_SEED_COMPILER="$ROOT/build/jyt-toolchain" HEY_SELFC_RESOLVER="$ROOT/build/jyt-resolve" JYT_CACHE_HOME="$WORK/cache" \
    "$ROOT/build/jyt-selfc" "$1" -o "$2") > "$3" 2>&1
}
cat > "$WORK/checked.jyt" <<'HEY'
import 'stdlib:Io'
import 'stdlib:Result'

program
  let written = Io.write_all(stdout(), "checked line\n")
  if !Result.ok?(written)
    fail 'stdout write failed: ' + Result.message(written)
  end
end
HEY
cat > "$WORK/unchecked.jyt" <<'HEY'
program
  says 'unchecked line'
end
HEY
build checked.jyt "$WORK/checked" "$WORK/checked.log" || { cat "$WORK/checked.log" >&2; fail 'checked.jyt did not build'; }
build unchecked.jyt "$WORK/unchecked" "$WORK/unchecked.log" || { cat "$WORK/unchecked.log" >&2; fail 'unchecked.jyt did not build'; }

set +e
"$WORK/checked" > "$WORK/open.out" 2> "$WORK/open.err"; open_status=$?
"$WORK/checked" >&- 2> "$WORK/closed.err"; closed_status=$?
"$WORK/unchecked" >&- 2> "$WORK/unchecked.err"; unchecked_status=$?
set -e

[ "$open_status" = 0 ] || { cat "$WORK/open.err" >&2; fail "stdout open: exit $open_status"; }
[ "$(cat "$WORK/open.out")" = 'checked line' ] || fail "stdout open: wrote $(cat "$WORK/open.out")"
[ ! -s "$WORK/open.err" ] || { cat "$WORK/open.err" >&2; fail 'stdout open: wrote to stderr'; }
echo "ok   stdout open: the checked write answers ok and the line is written"

[ "$closed_status" = 1 ] || { cat "$WORK/closed.err" >&2; fail "stdout closed: exit $closed_status, want 1 (the failed write was not reported)"; }
grep -Fq 'stdout write failed: ' "$WORK/closed.err" || { cat "$WORK/closed.err" >&2; fail 'stdout closed: no failure message'; }
echo "ok   stdout closed: the checked write answers an error ($(sed 's/^stdout write failed: //' "$WORK/closed.err" | head -1))"

[ "$unchecked_status" = 0 ] || fail "RED control: says on a closed stdout exited $unchecked_status; the control no longer shows the unchecked case"
echo "ok   RED control: says on a closed stdout still exits 0, so only the checked write can tell"
echo "gate_checked_stdout_write: PASS"
