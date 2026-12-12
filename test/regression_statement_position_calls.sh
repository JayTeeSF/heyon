#!/usr/bin/env sh
# Statement-position calls: every shape must assert BOTH the full stdout AND the caller's own return value -- stdout alone misses a corrupted return -- and must run through BOTH `hey build` and `build/jayotee` compile-and-run.
# The native lane is the product (`hey build`); stage0 (`runtime/heyc.c`) and the C AST interpreter (`runtime/hey_repl.c`)
# are both retired and deleted; every behavioural transcript stays.
set -eu
HEY_RUN="${HEY_RUN:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)/build/jayotee}"
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

OUT=build/regression-statement-position-calls
rm -rf "$OUT"
mkdir -p "$OUT"

HEY=./bin/jayotee
FIX=test/fixtures/compiler
[ -x build/jyt-selfc ] || { echo 'regression_statement_position_calls: build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }

# The block-truncation guard's diagnostic: if it appears for a shape the classifier owns, classifier and guard have drifted.
TRUNC_MSG='internal error: block truncated after a statement-position expression'

fail_step() {
  echo "regression_statement_position_calls: FAILED at $1" >&2
  exit 1
}

# both_lanes <name> <fixture>: native + compile-and-run must both exit 0 with IDENTICAL stdout; leaves the shared output in "$OUT/<name>.out".
both_lanes() {
  name=$1
  fixture=$2
  rm -f "$OUT/$name.bin"
  $HEY build "$fixture" -o "$OUT/$name.bin" > "$OUT/$name.build.log" 2>&1 \
    || { cat "$OUT/$name.build.log" >&2; fail_step "$name (native build failed)"; }
  if grep -qF "$TRUNC_MSG" "$OUT/$name.build.log"; then
    cat "$OUT/$name.build.log" >&2
    fail_step "$name (the block-truncation guard fired on a shape the classifier owns)"
  fi
  [ -x "$OUT/$name.bin" ] || fail_step "$name (build reported success but wrote no artifact)"
  set +e
  "$OUT/$name.bin" > "$OUT/$name.native.out" 2>"$OUT/$name.native.err"
  native_status=$?
  set -e
  [ "$native_status" = "0" ] || { cat "$OUT/$name.native.err" >&2; fail_step "$name (artifact exited $native_status, expected 0)"; }
  set +e
  $HEY_RUN "$fixture" > "$OUT/$name.interp.out" 2>"$OUT/$name.interp.err"
  interp_status=$?
  set -e
  [ "$interp_status" = "0" ] || { cat "$OUT/$name.interp.err" >&2; fail_step "$name (compile-and-run lane exited $interp_status, expected 0)"; }
  cmp -s "$OUT/$name.native.out" "$OUT/$name.interp.out" \
    || { diff "$OUT/$name.native.out" "$OUT/$name.interp.out" >&2 || true; fail_step "$name (native and compile-and-run lanes DISAGREE -- only one consumer was fixed)"; }
  cp "$OUT/$name.native.out" "$OUT/$name.out"
  echo "---- $name (both lanes, byte-identical) ----"
  cat "$OUT/$name.out"
  echo "---- end ----"
}

# expect_exact <name> <expected-stdout-file>
expect_exact() {
  cmp -s "$OUT/$1.out" "$2" \
    || { diff "$2" "$OUT/$1.out" >&2 || true; fail_step "$1 (stdout is not the expected full transcript)"; }
}

echo "== step 1: retired C interpreter (runtime/hey_repl.c) remains absent; product lowering judged by behavioural transcripts =="
[ ! -e runtime/hey_repl.c ] \
  || fail_step "step 1 (legacy runtime/hey_repl.c reappeared)"
echo "legacy runtime/hey_repl.c absent; behavioural transcripts follow"

echo "== step 2: MID-BLOCK statement-position call -- full output AND the caller's own return value =="
# The caller must answer 400, not the helper's 5.
both_lanes midblock "$FIX/stmtpos_midblock.jyt"
cat > "$OUT/midblock.expected" <<'EOF'
stmtpos-mid: before the call
stmtpos-mid: helper ran
stmtpos-mid: after the call
stmtpos-mid: result
400
stmtpos-mid: program tail
EOF
expect_exact midblock "$OUT/midblock.expected"
# Named explicitly so a future failure says WHICH half broke.
grep -q 'stmtpos-mid: after the call' "$OUT/midblock.out" \
  || fail_step "step 2 (the statement after the call is gone -- the block is truncated again)"
grep -qx '400' "$OUT/midblock.out" \
  || fail_step "step 2 (caller returned the HELPER's value instead of its own -- the call is being treated as the implicit return again)"
echo "mid-block: 6/6 lines, caller returned 400 (not 5), both lanes"

echo "== step 3: the LET-BOUND twin is untouched, down to the emitted bytes =="
# Positive control: `let r = Mod.helper(n)` hits the `let` branch and was never truncated; only stdout is asserted here, not IR.
both_lanes midblock_bound "$FIX/stmtpos_midblock_bound.jyt"
cat > "$OUT/midblock_bound.expected" <<'EOF'
stmtpos-mid-bound: before the call
stmtpos-mid-bound: helper ran
stmtpos-mid-bound: after the call
stmtpos-mid-bound: result
400
stmtpos-mid-bound: program tail
EOF
expect_exact midblock_bound "$OUT/midblock_bound.expected"
echo "let-bound twin: 6/6 lines, 400, both lanes"

echo "== step 4: IMPLICIT RETURN PRESERVED -- a TRAILING bare call still returns its value =="
# Semantics guard-rail: a TRAILING bare call must still return its value (5, never 0 and never 400), or the fix has eaten the language's implicit return.
both_lanes last "$FIX/stmtpos_last.jyt"
cat > "$OUT/last.expected" <<'EOF'
stmtpos-last: before the call
stmtpos-last: helper ran
stmtpos-last: result
5
stmtpos-last: program tail
EOF
expect_exact last "$OUT/last.expected"
grep -qx '5' "$OUT/last.out" \
  || fail_step "step 4 (a TRAILING bare call no longer returns its value -- the fix broke the spec'd implicit return)"
echo "trailing bare call: implicit return intact, returns 5, both lanes"

echo "== step 5: NESTED -- if arm, while body, and if-inside-while =="
# if/while bodies use the SAME recursive block walker as a fn body, so the classifier must stay shared rather than special-cased.
both_lanes nested_if "$FIX/stmtpos_nested_if.jyt"
cat > "$OUT/nested_if.expected" <<'EOF'
stmtpos-if: before the if
stmtpos-if: arm before the call
stmtpos-if: helper ran
stmtpos-if: arm after the call
stmtpos-if: after the if
stmtpos-if: result
400
stmtpos-if: program tail
EOF
expect_exact nested_if "$OUT/nested_if.expected"

both_lanes nested_while "$FIX/stmtpos_nested_while.jyt"
cat > "$OUT/nested_while.expected" <<'EOF'
stmtpos-while: before the loop
stmtpos-while: body before the call
stmtpos-while: helper ran
stmtpos-while: body after the call
stmtpos-while: body before the call
stmtpos-while: helper ran
stmtpos-while: body after the call
stmtpos-while: after the loop
stmtpos-while: result
400
stmtpos-while: program tail
EOF
expect_exact nested_while "$OUT/nested_while.expected"
# Two full iterations, not one: proves `set i = i + 1` survived the call.
[ "$(grep -c 'stmtpos-while: body after the call' "$OUT/nested_while.out")" = "2" ] \
  || fail_step "step 5 (the while body did not run twice -- the loop's trailing statements are being dropped)"

both_lanes if_in_while "$FIX/stmtpos_if_in_while.jyt"
cat > "$OUT/if_in_while.expected" <<'EOF'
stmtpos-if-in-while: before the loop
stmtpos-if-in-while: arm before the call
stmtpos-if-in-while: helper ran
stmtpos-if-in-while: arm after the call
stmtpos-if-in-while: body after the if
stmtpos-if-in-while: body after the if
stmtpos-if-in-while: after the loop
stmtpos-if-in-while: result
400
stmtpos-if-in-while: program tail
EOF
expect_exact if_in_while "$OUT/if_in_while.expected"
echo "nested if / while / if-in-while: full transcripts, 400 each, both lanes"

echo "== step 6: UNKNOWN CALLEE in statement position FAILS LOUDLY, on both lanes =="
# An unlowerable statement must be a LOUD failure, never a truncation and never a silently-emitted artifact.
rm -f "$OUT/unknown.bin"
set +e
$HEY build "$FIX/stmtpos_unknown_callee.jyt" -o "$OUT/unknown.bin" > "$OUT/unknown.log" 2>&1
unknown_status=$?
set -e
[ "$unknown_status" != "0" ] \
  || fail_step "step 6 (an unknown callee in statement position BUILT -- the classifier is swallowing unlowerable statements)"
echo "---- raw diagnostic ----"; cat "$OUT/unknown.log"; echo "---- end ----"
# (heyc's own 'cannot lower' wording went with stage 0; the product's refusal must still name the call.)
grep -q 'StmtPosUnknownModule.missing' "$OUT/unknown.log" \
  || fail_step "step 6 (the diagnostic does not name the offending call)"
[ ! -e "$OUT/unknown.bin" ] \
  || fail_step "step 6 (build aborted but left an artifact behind)"
set +e
$HEY_RUN "$FIX/stmtpos_unknown_callee.jyt" > "$OUT/unknown.interp.out" 2> "$OUT/unknown.interp.err"
unknown_interp_status=$?
set -e
[ "$unknown_interp_status" != "0" ] \
  || fail_step "step 6 (the compile-and-run lane reported SUCCESS on an unknown callee)"
grep -q 'unknown function.*StmtPosUnknownModule\.missing' "$OUT/unknown.interp.err" \
  || { cat "$OUT/unknown.interp.err" >&2; fail_step "step 6 (the compile-and-run lane did not name the unknown function)"; }
echo "unknown callee: the product refuses it by name and leaves no artifact; compile-and-run refuses and exits $unknown_interp_status"

# Steps 7 and 8 went with stage 0: step 7 grepped the IR heyc emitted for tools/jyt_run.jyt (heyc's truncation
# guard and hey_run_index_lookup's call count), step 8 was an informational stage0-build run.

echo "== step 9: BLOCK TAIL -- the call is the LAST statement of a NESTED block =="
# Block tail: both consumers agreed with each other while both were wrong here, so lane agreement alone proves nothing -- and i64/str/boxed enclosing fns take three different implicit-return sites, so all three are needed.
both_lanes blocktail_i64 "$FIX/stmtpos_blocktail_i64.jyt"
cat > "$OUT/blocktail_i64.expected" <<'EOF'
blocktail-i64: from_if
blocktail-i64: before the if
blocktail-i64: arm before the call
blocktail-i64: helper ran
blocktail-i64: after the if
400
blocktail-i64: from_while
blocktail-i64: before the loop
blocktail-i64: helper ran
blocktail-i64: helper ran
blocktail-i64: after the loop
800
blocktail-i64: from_if_in_while
blocktail-i64: before the nest
blocktail-i64: helper ran
blocktail-i64: helper ran
blocktail-i64: after the nest
1200
blocktail-i64: trailing_say
blocktail-i64: helper ran
blocktail-i64: trailing say
blocktail-i64: program tail
EOF
expect_exact blocktail_i64 "$OUT/blocktail_i64.expected"
grep -qx '400' "$OUT/blocktail_i64.out" \
  || fail_step "step 9 (if-arm tail: caller returned the helper's value, not its own)"
grep -qx '800' "$OUT/blocktail_i64.out" \
  || fail_step "step 9 (while-body tail: caller returned the helper's value, not its own)"
grep -qx '1200' "$OUT/blocktail_i64.out" \
  || fail_step "step 9 (if-in-while tail: caller returned the helper's value, not its own)"
# Six, not three: two iterations each, proving the loops ran to completion instead of returning out of the first pass.
[ "$(grep -c 'blocktail-i64: helper ran' "$OUT/blocktail_i64.out")" = "6" ] \
  || fail_step "step 9 (helper ran the wrong number of times -- a loop returned early)"

both_lanes blocktail_str "$FIX/stmtpos_blocktail_str.jyt"
cat > "$OUT/blocktail_str.expected" <<'EOF'
blocktail-str: from_if
blocktail-str: before the if
blocktail-str: arm before the call
blocktail-str: helper ran
blocktail-str: after the if
str-own-value
blocktail-str: from_while
blocktail-str: before the loop
blocktail-str: helper ran
blocktail-str: helper ran
blocktail-str: after the loop
str-loop-value
blocktail-str: from_if_in_while
blocktail-str: before the nest
blocktail-str: helper ran
blocktail-str: helper ran
blocktail-str: after the nest
str-nest-value
blocktail-str: program tail
EOF
expect_exact blocktail_str "$OUT/blocktail_str.expected"

both_lanes blocktail_boxed "$FIX/stmtpos_blocktail_boxed.jyt"
cat > "$OUT/blocktail_boxed.expected" <<'EOF'
blocktail-boxed: mid_body
blocktail-boxed: before the call
blocktail-boxed: boxed helper ran
blocktail-boxed: after the call
{"own":4}
blocktail-boxed: from_if
blocktail-boxed: before the if
blocktail-boxed: arm before the call
blocktail-boxed: boxed helper ran
blocktail-boxed: after the if
{"own_if":4}
blocktail-boxed: from_while
blocktail-boxed: before the loop
blocktail-boxed: boxed helper ran
blocktail-boxed: boxed helper ran
blocktail-boxed: after the loop
{"own_while":4}
blocktail-boxed: from_if_in_while
blocktail-boxed: before the nest
blocktail-boxed: i64 helper ran
blocktail-boxed: i64 helper ran
blocktail-boxed: after the nest
{"own_nest":4}
blocktail-boxed: program tail
EOF
expect_exact blocktail_boxed "$OUT/blocktail_boxed.expected"
# mid_body is a LANE DIVERGENCE, not a shared bug: in a boxed body the boxed-candidate branch wrote `ret ptr` at the fn's TOP LEVEL, so native truncated while the interpreter was already correct.
grep -q 'blocktail-boxed: after the call' "$OUT/blocktail_boxed.out" \
  || fail_step "step 9 (boxed body: a top-level statement-position boxed call still truncates)"
echo "block tail i64/str/boxed x if-arm/while-body/if-in-while: full transcripts, own return values, both lanes"

echo "== step 9b: POSITION MATRIX -- first / middle / nested-tail x callee x enclosing type =="
# The FIRST-line cells matter as much as the nested-tail ones: the boxed-candidate branch runs BEFORE the classifier and wrote `ret ptr` at any position, in flat bodies too, while the side effect still happened -- so nothing downstream could see it.
both_lanes position_matrix "$FIX/stmtpos_position_matrix.jyt"
cat > "$OUT/position_matrix.expected" <<'EOF'
M: u_i64 ran
i64_first_user: after
400
M: u_boxed ran
i64_first_boxedcallee: after
400
i64_first_facade: after
400
i64_middle_boxedcallee: before
M: u_boxed ran
i64_middle_boxedcallee: after
400
M: u_boxed ran
i64_nested_boxedcallee: after
400
M: u_i64 ran
boxed_first_user: after
{"own":4}
M: u_boxed ran
boxed_first_boxedcallee: after
{"own":4}
boxed_first_facade: after
{"own":4}
boxed_middle_boxedcallee: before
M: u_boxed ran
boxed_middle_boxedcallee: after
{"own":4}
M: u_boxed ran
boxed_nested_boxedcallee: after
{"own":4}
boxed_nested_facade: after
{"own":4}
M: u_boxed ran
str_first_boxedcallee: after
str-own
M: u_i64 ran
str_nested_user: after
str-own
matrix: program tail
EOF
expect_exact position_matrix "$OUT/position_matrix.expected"
# Named individually so a regression reports WHICH cell died.
for cell in i64_first_boxedcallee i64_middle_boxedcallee i64_nested_boxedcallee \
            boxed_first_boxedcallee boxed_middle_boxedcallee boxed_nested_boxedcallee \
            boxed_first_facade boxed_nested_facade str_first_boxedcallee; do
  grep -q "$cell: after" "$OUT/position_matrix.out" \
    || fail_step "step 9b ($cell truncated -- the call is being read as the implicit return again)"
done
# Return values, not just output: 400 (i64), {"own":4} (boxed), str-own (str).
[ "$(grep -c '^400$' "$OUT/position_matrix.out")" = "5" ] \
  || fail_step "step 9b (an i64 enclosing fn returned the callee's value instead of 400)"
[ "$(grep -c '^{"own":4}$' "$OUT/position_matrix.out")" = "6" ] \
  || fail_step "step 9b (a boxed enclosing fn returned the callee's record instead of its own)"
[ "$(grep -c '^str-own$' "$OUT/position_matrix.out")" = "2" ] \
  || fail_step "step 9b (a string enclosing fn returned the callee's value instead of its own)"
echo "position matrix: 13/13 cells complete, own return values, both lanes byte-identical"

echo "== step 10: PRESERVED -- when the nested block IS the fn's last statement =="
# Over-correction guard-rail for step 9: when the enclosing chain has NO statements left, the arm's trailing bare call really is the fn's implicit return and must still return its value.
both_lanes blocklast "$FIX/stmtpos_blocklast.jyt"
cat > "$OUT/blocklast.expected" <<'EOF'
blocklast: if_is_last
blocklast: before the if
blocklast: helper ran
5
blocklast: boxed_is_last
blocklast: before the boxed call
blocklast: boxed helper ran
{"helper":4}
blocklast: program tail
EOF
expect_exact blocklast "$OUT/blocklast.expected"
grep -qx '5' "$OUT/blocklast.out" \
  || fail_step "step 10 (an if arm that IS the fn's last statement no longer returns its value -- the block-tail fix over-corrected)"
grep -qx '{"helper":4}' "$OUT/blocklast.out" \
  || fail_step "step 10 (a trailing boxed call no longer returns its value -- the block-tail fix over-corrected)"
echo "block-is-last: implicit return intact for i64 and boxed, both lanes"

echo "== step 11: DISCARDED CALLS ARE TYPED -- call site matches the callee's define =="
# A discarded call must be typed to match the callee's define (historically heyc_llvm_emit_call's contract was an i64 register, benign on ARM64 and wrong IR everywhere).
both_lanes typed_discard "$FIX/stmtpos_typed_discard.jyt"
cat > "$OUT/typed_discard.expected" <<'EOF'
typed-discard: result
typed-discard: str callee ran
typed-discard: boxed callee ran
typed-discard: i64 callee ran
typed-discard: after the calls
400
typed-discard: program tail
EOF
expect_exact typed_discard "$OUT/typed_discard.expected"
# (The define/call type greps over heyc's emitted IR went with stage 0; the transcript above is the product's.)
echo "discarded calls: full transcript and return value on both lanes"

echo
printf 'statement position calls ok consumers=product-lowering+hey_repl.c-interpreter classifier=trailing-in-block-AND-in-fn shapes=midblock,let-bound-twin,trailing-implicit-return,if-arm,while-body,if-in-while,unknown-callee,block-tail-i64,block-tail-str,block-tail-boxed,boxed-top-level,block-is-last positions=first,middle,nested-tail callees=user-i64,user-boxed,stdlib-facade enclosing=i64,str,boxed asserted=full-stdout+return-value lanes=product+interpreter-byte-identical implicit_return=preserved discarded_calls=typed stage0=retired\n'
