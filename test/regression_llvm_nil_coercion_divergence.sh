#!/usr/bin/env sh
# KNOWN RED, expected to FAIL until the product compiler is fixed (the row was first filed against runtime/heyc.c): `--case int` wants the TAGGED comparator rather than a wider guard, and `--case param` must be fixed AT THE CALL SITE -- folding `<str> == nil` to false would hide the divergence instead of removing it.
set -eu

REPO_ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$REPO_ROOT"
HEY="$REPO_ROOT/bin/jayotee"
HEY_RUN="$REPO_ROOT/bin/jayotee"
# The Stage-0 lane is gone: stage0 lane retired: stage 0 deleted. The interpreter is the oracle; bin/jayotee build is the compiled lane.
BUILD_DIR="${BUILD_DIR:-$REPO_ROOT/build/regression-llvm-nil-coercion-divergence}"

CASE='all'
while [ $# -gt 0 ]; do
  case "$1" in
    --case) CASE="$2"; shift 2 ;;
    *) printf 'usage: %s [--case int|param|all]\n' "$0" >&2; exit 2 ;;
  esac
done

rm -rf "$BUILD_DIR"
mkdir -p "$BUILD_DIR"
FAILED=0

cat > "$BUILD_DIR/int.jyt" <<'EOF'
program
  let n = 0
  if n == nil
    says 'zero-equals-nil'
  end
  says 'done'
end
EOF

cat > "$BUILD_DIR/param.jyt" <<'EOF'
fn blank?(x)
  if x == nil or x == ''
    return true
  end
  return false
end
program
  if blank?(nil)
    says 'nil-is-blank'
  else
    says 'nil-is-not-blank'
  end
end
EOF

# run_case <name>: the interpreter is the oracle; read statuses off the commands themselves, never off a pipeline whose status is its LAST stage.
run_case() {
  _c="$1"
  "$HEY_RUN" "$BUILD_DIR/$_c.jyt" >"$BUILD_DIR/$_c.interp" 2>&1

  # A lane that did not BUILD must set FAILED before returning: absence of a measurement is not agreement.
  if "$HEY" build "$BUILD_DIR/$_c.jyt" -o "$BUILD_DIR/$_c-ld" >"$BUILD_DIR/$_c.ld.log" 2>&1; then
    "$BUILD_DIR/$_c-ld" >"$BUILD_DIR/$_c.ld" 2>&1 || true
  else
    printf 'NOT-MEASURED %s bin/jayotee build refused: %s\n' "$_c" "$(tail -1 "$BUILD_DIR/$_c.ld.log")"
    FAILED=1
    return
  fi

  if cmp -s "$BUILD_DIR/$_c.interp" "$BUILD_DIR/$_c.ld"; then
    printf '%s llvm_direct=AGREES\n' "$_c"
  else
    printf '%s llvm_direct=DISAGREES  interpreter=[%s] compiled=[%s]\n' \
      "$_c" \
      "$(tr '\n' '|' <"$BUILD_DIR/$_c.interp")" \
      "$(tr '\n' '|' <"$BUILD_DIR/$_c.ld")"
    FAILED=1
  fi
}

case "$CASE" in
  int)   run_case int ;;
  param) run_case param ;;
  all)   run_case int; run_case param ;;
  *)     printf 'unknown case %s\n' "$CASE" >&2; exit 2 ;;
esac

if [ "$FAILED" -ne 0 ]; then
  printf '%s\n' 'RED: a compiled lane disagrees with the interpreter about nil, or did not build' >&2
  exit 1
fi
printf '%s\n' 'GREEN: every lane agrees with the interpreter about nil -- retire the red ledger rows'
