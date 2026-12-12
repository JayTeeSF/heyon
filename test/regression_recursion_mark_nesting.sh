#!/usr/bin/env sh
# Recursion control for initialized-local cleanup (companion to test/regression_function_return_cleanup.sh,
# which covers nested CALLS but not RECURSION).
#
# WHY A SEPARATE FIXTURE. Cleanup is only safe if each invocation releases ITS OWN locals. Nested calls exercise "a
# callee runs while a caller has live locals"; only recursion exercises "MANY frames of the SAME function are live
# at once". The fixture is built by the product compiler (bin/jayotee build) and decided by its stdout.
# stage0 lane retired: stage 0 deleted. Cells 0-2 read the generated C of `heyc stage0-build` (per-function
# hey_s0_mark, guarded `goto hey_fn_done`, the jyt_value_clone in return position, no hey_s0_push of a parameter);
# the product emits no C, so those cells went with stage 0. Cells 3 and 4 (deep-recursion values, 20 re-entries)
# are the product lane below.
# RED control: a wrong expected transcript must be refused by the same comparison.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
HEY="$ROOT/bin/jayotee"
FIXTURE="$ROOT/test/fixtures/compiler/stage0_recursion_mark_nesting.jyt"
fail() { printf 'stage0_recursion_mark_nesting=FAIL %s\n' "$1" >&2; exit 1; }
[ -x "$HEY" ] || fail "missing product front $HEY"
OUT="$(mktemp -d "${TMPDIR:-/tmp}/stage0-recursion-mark.XXXXXX")"
trap 'rm -rf "$OUT"' EXIT INT HUP TERM

"$HEY" build "$FIXTURE" -o "$OUT/app" >"$OUT/build.log" 2>&1 \
  || { cat "$OUT/build.log" >&2; fail 'product build failed'; }

# 3. Semantics, including a value allocated at the DEEPEST frame surviving every frame above it.
expected='1275
0
depth
25500
181'
actual="$("$OUT/app")" || fail 'fixture exited non-zero'
[ "$actual" = "$expected" ] || fail "output mismatch; got: $(printf '%s' "$actual" | tr '\n' '/')"
echo 'cell3=PASS deep recursion returns correct values; deepest-frame local survives unwinding'

# 4. Re-entry: repeated invocation must not drift.
i=1
while [ "$i" -le 20 ]; do
  again="$("$OUT/app")" || fail "run $i exited non-zero"
  [ "$again" = "$expected" ] || fail "run $i drifted from run 1"
  i=$((i + 1))
done
echo 'cell4=PASS 20 repeated runs byte-identical'

# RED control: the comparison refuses a wrong transcript (deep sum planted as 1274).
wrong='1274
0
depth
25500
181'
[ "$actual" != "$wrong" ] || fail 'RED control: a wrong expected transcript was accepted'
echo 'red_control=PASS a wrong expected transcript is refused'

printf 'stage0_recursion_mark_nesting=PASS lane=product recursion=deep reentry=20x stage0_lane=retired(stage 0 deleted)\n'
