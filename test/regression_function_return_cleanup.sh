#!/usr/bin/env sh
# Initialized-local cleanup at every function return: nested scopes, shadowed names, nested calls, for-loop
# temporaries and ordinary fallthrough. Returned aliases must survive the release of the locals they came from, and
# fallthrough must leave the next call's state balanced. The fixture is built by the product compiler (bin/jayotee build)
# and decided by the program's own stdout against a pinned transcript.
# stage0 lane retired: stage 0 deleted. Cells 0-3 read the generated C of `heyc stage0-build` (hey_s0_slots,
# hey_s0_mark, hey_s0_release_to before every `goto hey_fn_done`, hey_s0_push after initialization); the product
# emits no C, so those cells went with stage 0. Cell 4, the semantic cell, is the product lane below.
# RED control: a wrong expected transcript must be refused by the same comparison.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

OUT="${BUILD_DIR:-$ROOT/build/regression-stage0-function-return-cleanup}"
FIXTURE="$ROOT/test/fixtures/compiler/stage0_function_return_cleanup.jyt"
HEY="$ROOT/bin/jayotee"

fail() { printf 'regression_function_return_cleanup: RED: %s\n' "$*" >&2; exit 1; }
[ -x "$HEY" ] || fail "missing product front $HEY"
rm -rf "$OUT"
mkdir -p "$OUT"

"$HEY" build "$FIXTURE" -o "$OUT/app" >"$OUT/build.log" 2>&1 \
  || fail "product build failed: $(tail -n 4 "$OUT/build.log")"

# Cell 4: semantic control. Borrow-escape must preserve returned values after locals release;
# normal fallthrough must pop without poisoning the next function's state.
printf 'inner\nouter\nkeep:inner\ninner-shadow\nouter-shadow\n9\nnormal\n' >"$OUT/expected.txt"
"$OUT/app" >"$OUT/actual.txt" 2>"$OUT/runtime.err" \
  || fail "built app failed: $(tail -n 4 "$OUT/runtime.err")"
cmp "$OUT/expected.txt" "$OUT/actual.txt" \
  || { diff -u "$OUT/expected.txt" "$OUT/actual.txt" >&2 || true; fail 'runtime output changed'; }
printf '%s\n' 'cell4=PASS returned aliases survive cleanup; fallthrough stack balances'

# RED control: the comparison refuses a wrong transcript (the last line planted as `fallthrough`).
printf 'inner\nouter\nkeep:inner\ninner-shadow\nouter-shadow\n9\nfallthrough\n' >"$OUT/wrong.txt"
if cmp -s "$OUT/wrong.txt" "$OUT/actual.txt"; then
  fail 'RED control: a wrong expected transcript was accepted'
fi
printf '%s\n' 'red_control=PASS a wrong expected transcript is refused'

printf '%s\n' 'stage0_function_return_cleanup=PASS lane=product returned_aliases=survive fallthrough=balanced stage0_lane=retired(stage 0 deleted)'
