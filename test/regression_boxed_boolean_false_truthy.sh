#!/usr/bin/env sh
# REGRESSION GUARD: `if <boolean false read from an array>` must not take the TRUE branch.
#
# Was known-red; FIXED 2026-09-23. Kept and registered in `make test` rather than deleted, because the
# defect is invisible to every other instrument in the tree: it produced no refusal, no diagnostic and no
# fallback, and the full suite was green the entire time it was live.
#
# THE WORST CLASS OF DEFECT IN THIS TREE: a SILENT wrong answer. There is no refusal, no diagnostic and no
# legacy rescue. The program builds clean through the Hey emitter, runs, and branches the wrong
# way. Every honesty mechanism the compiler has -- fallback counters, refusal strings, the three-lane gate's
# build lane -- is blind to it, because nothing in the pipeline is unhappy.
#
# FOUND 2026-09-23 by re-measuring test/fixtures/stdlib_lanes/expectations.tsv. NumberTheory regressed to
# red-both with `llvm differs: < [2,3,5,7,11,13,17,19,23,29]` -- the LLVM lane printed every integer 2..30
# where the interpreter printed the ten primes. Instrumenting the sieve showed the marking was CORRECT in
# both lanes (scanned_4=0 / scanned_5=1 against the interpreter's false / true); the divergence was in the
# collect pass, which accepted every index because `if flags[i]` was true even where flags[i] was false.
#
# NOTE what is NOT wrong: `says a[1]` prints `false` on BOTH lanes, so the value survives and prints
# correctly. Only the CONDITION reads it as true. A repair keyed on printing or on representation alone
# will therefore look right and fix nothing.
#
# Reduced from a 92-module stdlib fixture to these eight lines. Reproduces with and without a `module`
# wrapper, and with and without a separate imported file, so neither is part of the cause.
set -eu
HEY_RUN="${HEY_RUN:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)/build/jayotee}"
REPO_ROOT="${HEY_REPO_ROOT:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
cd "$REPO_ROOT"

# The native lane is the product compiler (`bin/jayotee build`); a missing driver is a FAIL, never a skip.
HEY="$REPO_ROOT/bin/jayotee"
[ -x "$REPO_ROOT/build/jyt-selfc" ] || { printf '%s\n' "missing $REPO_ROOT/build/jyt-selfc; build it first" >&2; exit 1; }

WORK="${BUILD_DIR:-$REPO_ROOT/build/known-red-boxed-boolean-false}"
rm -rf "$WORK"; mkdir -p "$WORK"

cat > "$WORK/case.jyt" <<'HEY'
fn probe()
  let a = put([true, true], 1, false)
  if a[1]
    return 'TRUTHY-BUG'
  end
  return 'falsy-correct'
end

program
  says probe()
end
HEY

env JYT_ROOT="$REPO_ROOT" JYT_STDLIB_PATH="$REPO_ROOT/stdlib" JYT_COMPILER_BUILD_DIR="$REPO_ROOT/build" \
  "$HEY" build "$WORK/case.jyt" -o "$WORK/case" >"$WORK/build.log" 2>&1 || {
    echo "boxed_boolean_false_truthy=UNEXPECTED build failed (this defect builds CLEAN; a refusal is a different bug)" >&2
    tail -5 "$WORK/build.log" >&2; exit 1; }

native="$(env -i "$WORK/case" 2>&1 | tr -d '\r')"
interpreted="$(env JYT_ROOT="$REPO_ROOT" JYT_STDLIB_PATH="$REPO_ROOT/stdlib" "$HEY_RUN" "$WORK/case.jyt" 2>/dev/null | tr -d '\r')"

printf '  interpreted(oracle)=%s\n  native=%s\n' "$interpreted" "$native"

if [ "$interpreted" != "falsy-correct" ]; then
  echo "boxed_boolean_false_truthy=BROKEN the interpreter oracle itself is wrong; this test cannot judge" >&2
  exit 1
fi

if [ "$native" = "$interpreted" ]; then
  echo "boxed_boolean_false_truthy=PASS native agrees with the oracle"
  exit 0
fi

echo "boxed_boolean_false_truthy=FAIL native branched on a false array element as if it were true -- REGRESSION" >&2
exit 1
