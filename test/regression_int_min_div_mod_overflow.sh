#!/usr/bin/env sh
# INT_MIN / -1 must answer INT_MIN and INT_MIN %% -1 must answer 0 in the interpreter and the product compiler (`bin/jayotee build`), for BOTH payload shapes, -- sdiv/srem overflow is poison in LLVM and the LLVM arm leaked a per-run address; the guard must be a real branch and phi, never a `select` (which evaluates both arms).
# The Stage-0 (native C) lane is gone: stage0 lane retired: stage 0 deleted. The old llvm-direct and self-hosted
# lanes were two spellings of one product route; both now are `bin/jayotee build`, held to the stricter of their two
# rules (the concatenated payload must PASS -- the self-hosted OUT-OF-SLICE allowance is not carried over).
set -eu
REPO_ROOT="${HEY_REPO_ROOT:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
cd "$REPO_ROOT"
. ./libexec/htgz-env.sh

HEY="$REPO_ROOT/bin/jayotee"
HEY_RUN="$REPO_ROOT/bin/jayotee"
# A missing product tool is a failure, never a skip.
for _tool in build/jyt-selfc build/jayotee; do
  [ -x "$REPO_ROOT/$_tool" ] || { printf '%s\n' "RED: $_tool is missing (run make $_tool)" >&2; exit 1; }
done

WORK="${BUILD_DIR:-$REPO_ROOT/build/known-red-int-min-div-mod}"
rm -rf "$WORK"; mkdir -p "$WORK"
SRC="$WORK/probe.jyt"

# INT_MIN is reached by multiplication, not a literal: a large integer literal is refused at the `local` binding by a separate unrelated gap.
cat >"$SRC" <<'HEY'
program
  let x = 2147483648
  let y = x * x
  let m = 0 - (y * 2)
  let neg = 0 - 1
  says 'int_min=' + m
  says 'div=' + (m / neg)
  says 'mod=' + (m % neg)
end
HEY

"$HEY_RUN" "$SRC" >"$WORK/interp.out" 2>&1 \
  || { printf '%s\n' 'interpreter refused the probe' >&2; cat "$WORK/interp.out" >&2; exit 1; }
# Exact arbitrary-precision Int: INT64_MIN is -9223372036854775808, INT64_MIN / -1 is +9223372036854775808, mod is 0.
int_min_value="$(sed -n 's/^int_min=//p' "$WORK/interp.out")"
int_min_abs="${int_min_value#-}"
printf 'int_min=%s\ndiv=%s\nmod=0\n' "$int_min_value" "$int_min_abs" >"$WORK/expected.out"
if [ "$int_min_value" != "-9223372036854775808" ] || ! cmp -s "$WORK/expected.out" "$WORK/interp.out"; then
  printf '%s\n' 'RED: the interpreter does not answer exact -INT_MIN / 0 for the overflow probe' >&2
  diff -u "$WORK/expected.out" "$WORK/interp.out" >&2 || true
  exit 1
fi
"$HEY" build --receipt "$SRC" -o "$WORK/ld" >"$WORK/ld.log" 2>&1 \
  || { printf '%s\n' 'bin/jayotee build refused the probe' >&2; tail -5 "$WORK/ld.log" >&2; exit 1; }
"$WORK/ld" >"$WORK/llvm.out" 2>&1 || true

for lane in interp llvm; do
  printf '%s: %s\n' "$lane" "$(tr '\n' ' ' <"$WORK/$lane.out" | sed 's/ *$//')"
done

# Instability is the security claim, so it is MEASURED rather than asserted: run the same binary repeatedly and report whether the answers move.
runs=$(for i in 1 2 3 4; do "$WORK/ld" 2>&1 | grep -c . >/dev/null; "$WORK/ld" 2>&1 | tr '\n' ' '; echo; done | sort -u | grep -c .)
printf 'llvm_distinct_outputs_over_4_runs=%s\n' "$runs"
if [ "$runs" -gt 1 ]; then
  printf 'llvm_output_is_nondeterministic=true (address disclosure, not just a wrong constant)\n'
fi

# A guard proven on ONE payload shape says nothing about the others: `says 'div=' + (m / neg)` routes through a different lowering than a bound or bare result (the concatenated fixture once read green for a whole day while another lane was still wrong), so the bound shape is its own cell.
SRC2="$WORK/probe_bound.jyt"
cat >"$SRC2" <<'HEY'
program
  let x = 2147483648
  let y = x * x
  let m = 0 - (y * 2)
  let neg = 0 - 1
  let d = m / neg
  let r = m % neg
  says d
  says r
end
HEY

"$HEY_RUN" "$SRC2" >"$WORK/interp2.out" 2>&1 \
  || { printf '%s\n' 'interpreter refused the bound probe' >&2; cat "$WORK/interp2.out" >&2; exit 1; }
printf '%s\n0\n' "$int_min_abs" >"$WORK/expected2.out"
if ! cmp -s "$WORK/expected2.out" "$WORK/interp2.out"; then
  printf '%s\n' 'RED: the interpreter does not answer INT_MIN / 0 for the bound probe' >&2
  diff -u "$WORK/expected2.out" "$WORK/interp2.out" >&2 || true
  exit 1
fi

printf 'bound_interp=%s\n' "$(tr '\n' ' ' <"$WORK/interp2.out" | sed 's/ *$//')"

# NAMED CELLS, one per (lane, payload shape): a single rolled-up verdict is exactly how the passing half hid the failing half twice, so every cell is printed and ANY non-PASS cell keeps the row red.
cell() { printf 'cell %-34s %s\n' "$1" "$2"; }

# The product bound cell needs a successful build AND an interpreter match.
product_bound=FAIL
if "$HEY" build --receipt "$SRC2" -o "$WORK/sh_bound" >"$WORK/sh_bound.log" 2>&1; then
  "$WORK/sh_bound" >"$WORK/product_bound.out" 2>&1 || true
  cmp -s "$WORK/interp2.out" "$WORK/product_bound.out" && product_bound=PASS
fi

product_concat=FAIL
cmp -s "$WORK/interp.out" "$WORK/llvm.out" && product_concat=PASS
product_determinism=FAIL
[ "$runs" = 1 ] && product_determinism=PASS

printf '\n'
cell product.concat_payload "$product_concat"
cell product.determinism "$product_determinism"
cell product.bound_payload "$product_bound"
printf 'built_by=bin/jayotee build\n\n'

if [ "$product_concat" = PASS ] && [ "$product_determinism" = PASS ] && [ "$product_bound" = PASS ]; then
  printf '%s\n' 'PASS: INT_MIN / -1 and INT_MIN %% -1 agree with the interpreter in EVERY'
  exit 0
fi

if [ "$product_bound" = FAIL ]; then
  printf '\nRED: the product bound payload disagrees with the interpreter.\n' >&2
  diff -u "$WORK/interp2.out" "$WORK/product_bound.out" >&2 || true
  exit 1
fi

printf '\nRED for the expected reason: bin/jayotee build disagrees with the interpreter on\n' >&2
printf '%s\n' 'signed division overflow, and its answer is not even stable across runs.' >&2
diff -u "$WORK/interp.out" "$WORK/llvm.out" >&2 || true
printf '%s\n' 'sdiv/srem overflow is poison in LLVM. specs/language/1318 closed the ZERO' >&2
printf '%s\n' 'divisor door and documented an ASLR leak there; this is the same primitive' >&2
printf '%s\n' 'still open through the OVERFLOW door. Fix must match the interpreter:' >&2
printf '%s\n' 'div answers INT_MIN, mod answers 0, both emitters, free path unburdened.' >&2
exit 1
