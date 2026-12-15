#!/usr/bin/env sh
# Regression test: passing a wrong-typed value (e.g. a Result map from Files.size)
# to an extern function expecting i64 (Files.read_bytes_at) must report an
# argument type mismatch in both `heyon run` and `heyon build`, never a
# misleading "return type mismatch".
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
WORK="${EXTERN_ARG_WORK:-$ROOT/build/regression-extern-arg-type-mismatch}"
rm -rf "$WORK"
mkdir -p "$WORK"
fail() { echo "regression_extern_arg_type_mismatch: RED: $*" >&2; exit 1; }

cat >"$WORK/repro.hey" <<'HEY'
import 'stdlib:Files'

program
  let s = Files.size('/etc/hosts')
  let b = Files.read_bytes_at('/etc/hosts', 0, s)
end
HEY

check_diag() {
  label="$1"
  rc="$2"
  err_file="$3"
  [ "$rc" -eq 1 ] || fail "$label: expected exit 1, got $rc ($(cat "$err_file"))"
  grep -q 'argument type mismatch: expected Int' "$err_file" \
    || fail "$label: missing 'argument type mismatch: expected Int', got: $(cat "$err_file")"
  if grep -q 'return type mismatch' "$err_file"; then
    fail "$label: misleading 'return type mismatch' still present: $(cat "$err_file")"
  fi
}

run_rc=0
"$ROOT/bin/heyon" run "$WORK/repro.hey" >"$WORK/run.out" 2>"$WORK/run.err" || run_rc=$?
check_diag "heyon run" "$run_rc" "$WORK/run.err"

"$ROOT/bin/heyon" build "$WORK/repro.hey" -o "$WORK/repro" >"$WORK/build.log" 2>&1 \
  || { cat "$WORK/build.log" >&2; fail "heyon build failed"; }
bin_rc=0
"$WORK/repro" >"$WORK/bin.out" 2>"$WORK/bin.err" || bin_rc=$?
check_diag "heyon build" "$bin_rc" "$WORK/bin.err"

echo "regression_extern_arg_type_mismatch: PASS ($(cat "$WORK/bin.err"))"
