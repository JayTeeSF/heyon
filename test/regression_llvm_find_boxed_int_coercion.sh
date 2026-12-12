#!/usr/bin/env sh
# KNOWN RED until a runtime op checks Hey value kinds before converting; do NOT green it by widening the Hey emitter guard to accept bare boxed operands, which only moves the coercion into the lane that is already wrong.
set -eu

REPO_ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$REPO_ROOT"
HEY="$REPO_ROOT/bin/jayotee"
HEY_RUN="$REPO_ROOT/bin/jayotee"
BUILD_DIR="${BUILD_DIR:-$REPO_ROOT/build/regression-llvm-find-boxed-int-coercion}"

rm -rf "$BUILD_DIR"
mkdir -p "$BUILD_DIR"

cat > "$BUILD_DIR/find_int.jyt" <<'EOF'
fn contains?(haystack, needle)
  return find(haystack, needle) >= 0
end
program
  let n = 12345
  if contains?(n, '234')
    says 'MATCHED'
  else
    says 'no-match'
  end
end
EOF

RAISE='find expects string/string or bytes/bytes'
FAILED=0

# A lane that did not run is not a lane that agreed: both NOT-MEASURED arms below must set FAILED.

# The interpreter is the oracle and must RAISE; if it stops, this row is obsolete and that is a hard failure here, never a silent pass.
"$HEY_RUN" "$BUILD_DIR/find_int.jyt" >"$BUILD_DIR/interp.out" 2>&1 || true
if grep -F "$RAISE" "$BUILD_DIR/interp.out" >/dev/null; then
  printf 'interpreter=RAISES\n'
else
  printf 'interpreter=DOES-NOT-RAISE [%s] -- the oracle changed; this row is obsolete\n' \
    "$(tr '\n' '|' <"$BUILD_DIR/interp.out")"
  exit 1
fi

# The native-C lane is gone: stage0 lane retired: stage 0 deleted.
if "$HEY" build "$BUILD_DIR/find_int.jyt" -o "$BUILD_DIR/ld" >"$BUILD_DIR/ld.log" 2>&1; then
  "$BUILD_DIR/ld" >"$BUILD_DIR/ld.out" 2>&1 || true
  if grep -F "$RAISE" "$BUILD_DIR/ld.out" >/dev/null; then
    printf 'llvm_direct=RAISES\n'
  else
    printf 'llvm_direct=COERCES [%s]\n' "$(tr '\n' '|' <"$BUILD_DIR/ld.out")"
    FAILED=1
  fi
else
  printf 'llvm_direct=NOT-MEASURED build refused\n'
  FAILED=1
fi

if [ "$FAILED" -ne 0 ]; then
  printf '%s\n' 'RED (EXPECTED): a compiled lane stringified an integer find operand instead of raising' >&2
  exit 1
fi
printf '%s\n' 'GREEN: every lane raises on a non-string find operand -- retire the red ledger row'
