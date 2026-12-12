#!/usr/bin/env sh
# Guards `has?(map, <boxed key>)` rendering a Bool through a function return: do NOT "fix" a failure here by switching the probe to a literal key, which is the arm that already worked and would retire the guard while leaving the defect standing.
set -eu
# One level up, not two: this contract moved from test/known_red/ to test/.
REPO_ROOT="${HEY_REPO_ROOT:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
cd "$REPO_ROOT"
. ./libexec/htgz-env.sh

# the product compiler (`hey build`) remain. A missing product tool is a failure, never a skip.
for tool in build/jyt-selfc; do
  [ -x "$REPO_ROOT/$tool" ] || { printf '%s\n' "missing $tool; run make $tool" >&2; exit 1; }
done

WORK="${BUILD_DIR:-$REPO_ROOT/build/known-red-boxed-key-has}"
rm -rf "$WORK"; mkdir -p "$WORK"
SRC="$WORK/probe.jyt"

# Ordinary values only -- no borrow, scoped reader or compiler node -- so a divergence cannot be blamed on borrow marshalling.
cat >"$SRC" <<'HEY'
fn ask_boxed(table, key)
  return has?(table, key)
end
program
  let table = {alpha: 1}
  says ask_boxed(table, 'alpha')
  says ask_boxed(table, 'zeta')
  says has?(table, 'alpha')
end
HEY

./build/jayotee "$SRC" >"$WORK/interp.out" 2>"$WORK/interp.err" \
  || { printf '%s\n' 'interpreter refused the probe' >&2; cat "$WORK/interp.err" >&2; exit 1; }
./bin/jayotee build "$SRC" -o "$WORK/ld" >"$WORK/ld.log" 2>&1 \
  || { printf '%s\n' 'the product compiler (hey build) refused the probe' >&2; tail -5 "$WORK/ld.log" >&2; exit 1; }
"$WORK/ld" >"$WORK/llvm.out" 2>&1

for lane in interp llvm; do
  printf '%s=%s\n' "$lane" "$(tr '\n' ' ' <"$WORK/$lane.out" | sed 's/ *$//')"
done

# The interpreter is the oracle, and the oracle itself is pinned: an interpreter that also lost the Bool would let a
# wrong product answer agree with it.
printf 'true\nfalse\ntrue\n' >"$WORK/expected.out"
if ! cmp -s "$WORK/expected.out" "$WORK/interp.out"; then
  printf '%s\n' 'the interpreter oracle no longer answers true/false/true' >&2
  diff -u "$WORK/expected.out" "$WORK/interp.out" >&2 || true
  exit 1
fi
printf 'interpreter_matches_expected=true\n'

if cmp -s "$WORK/interp.out" "$WORK/llvm.out"; then
  printf '%s\n' 'PASS: boxed-key has? renders a Bool in every lane.'
  exit 0
fi

printf '\nRED for the expected reason: the product compiler renders the boxed-key has? result\n' >&2
printf '%s\n' 'as its integer payload instead of as a Bool.' >&2
diff -u "$WORK/interp.out" "$WORK/llvm.out" >&2 || true
printf '%s\n' 'The literal-key arm in the same program is correct, so this is the boxed' >&2
printf '%s\n' 'arm specifically -- the same path a peeked borrow view lands in.' >&2
exit 1
