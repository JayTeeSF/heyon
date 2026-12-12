#!/usr/bin/env sh
# Dropped-statement guards, on the product compiler (`hey build`): a statement the source contains must reach the
# built program -- never contribute zero bytes in silence. Each shape is built with the product and RUN; its output
# is pinned (and compared byte for byte with the interpreter where the interpreter is the oracle).
# stage0 lane retired: stage 0 deleted. The stage-0 emitter's own guard (heyc_llvm_main_body_has_call and
# heyc_llvm_block_dropped_count in runtime/heyc.c, its "internal error: ..." diagnostics, the --emit-ll IR greps and
# the build-mir sibling path) went with it; what stays is what a user can observe of the built program.
# RED: an empty or truncated stdout, a wrong line count, an interpreter/product disagreement, a _main that calls
# nothing but the runtime prologue/epilogue.
set -eu
HEY_RUN="${HEY_RUN:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)/build/jayotee}"
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

OUT=build/regression-entry-call-elision-guard
rm -rf "$OUT"
mkdir -p "$OUT"

HEY=./bin/jayotee
CLI_FIXTURE=test/fixtures/compiler/entry_guard_cli_shape.jyt
INLINE_FIXTURE=test/fixtures/compiler/entry_guard_inline_shape.jyt
EMPTY_FIXTURE=test/fixtures/compiler/entry_guard_empty_program.jyt
DEAD_FIXTURE=test/fixtures/compiler/entry_guard_no_effect_program.jyt
TRUNC_FIXTURE=test/fixtures/compiler/entry_guard_block_truncation.jyt
BOUND_FIXTURE=test/fixtures/compiler/entry_guard_block_truncation_bound.jyt

fail_step() {
  echo "regression_entry_call_elision_guard: FAILED at $1" >&2
  exit 1
}

# A missing product tool is a failure, never a skip.
for tool in build/jyt-selfc build/jayotee; do
  [ -x "$ROOT/$tool" ] || fail_step "setup ($tool is missing; run make $tool)"
done

# main_calls <binary> -> the `bl` targets inside _main, one per line.
main_calls() {
  otool -tV "$1" 2>/dev/null \
    | awk '/^_main:/ {inmain=1; next} inmain && /^_[A-Za-z]/ {exit} inmain' \
    | sed -n 's/.*bl[[:space:]]*//p'
}

echo "== step 2: POSITIVE -- canonical CLI shape (program / Module.run(Cli.args()) / end) =="
$HEY build "$CLI_FIXTURE" -o "$OUT/cli" > "$OUT/cli_build.log" 2>&1 \
  || { cat "$OUT/cli_build.log" >&2; fail_step "step 2 (building the CLI-shape app)"; }
[ -x "$OUT/cli" ] || fail_step "step 2 (no executable produced)"

# (b) the artifact RUNS, with non-empty output and the expected exit code.
set +e
"$OUT/cli" > "$OUT/cli.out" 2> "$OUT/cli.err"
cli_status=$?
set -e
[ "$cli_status" = "0" ] || { cat "$OUT/cli.err" >&2; fail_step "step 2 (CLI app exited $cli_status, expected 0)"; }
[ -s "$OUT/cli.out" ] \
  || fail_step "step 2 (CLI app exited 0 with EMPTY stdout -- this is the silently-dead-binary outcome the gate exists to prevent)"
grep -q 'entry-guard-cli: reached user code' "$OUT/cli.out" \
  || fail_step "step 2 (CLI app ran but never printed from inside user code)"
echo "CLI shape: built, ran, printed from user code, exit 0"

# (c) binary level: do NOT assert the jyt_fn_ call here -- -O2 inlines it into main, so a healthy artifact defines the symbol without `bl`-ing it.
main_calls "$OUT/cli" > "$OUT/cli_main.asm"
echo "---- _main call targets (CLI binary) ----"
cat "$OUT/cli_main.asm"
echo "---- end ----"
[ -s "$OUT/cli_main.asm" ] || fail_step "step 2 (could not disassemble _main)"
grep -q '_hey_llvm_argv_value' "$OUT/cli_main.asm" \
  || fail_step "step 2 (linked _main does not call _hey_llvm_argv_value -- the disassembly signature of the dead artifact)"
# Everything main calls beyond the fixed runtime prologue/epilogue.
user_calls=$(grep -vc '_hey_runtime_set_argv\|_hey_runtime_init\|_hey_runtime_shutdown' "$OUT/cli_main.asm" || true)
[ "$user_calls" -ge 1 ] \
  || fail_step "step 2 (linked _main calls NOTHING but the runtime prologue/epilogue -- silently-dead binary)"
echo "CLI binary: _main calls _hey_llvm_argv_value plus $user_calls user-code call(s)"

echo "== step 3: POSITIVE -- INLINE shape (no module entry function) =="
# The fleet-audit shape: a program whose body lowers inline, with no module entry function.
$HEY build "$INLINE_FIXTURE" -o "$OUT/inline" > "$OUT/inline_build.log" 2>&1 \
  || { cat "$OUT/inline_build.log" >&2; fail_step "step 3 (building the inline-shape app)"; }
set +e
"$OUT/inline" > "$OUT/inline.out" 2>&1
inline_status=$?
set -e
[ "$inline_status" = "0" ] || fail_step "step 3 (inline app exited $inline_status, expected 0)"
[ -s "$OUT/inline.out" ] || fail_step "step 3 (inline app exited 0 with EMPTY stdout)"
grep -q 'entry-guard-inline: reached user code' "$OUT/inline.out" \
  || fail_step "step 3 (inline app ran but never printed from inside user code)"
echo "inline shape: built, ran, printed from user code, exit 0"

echo "== step 4: a non-empty block with no observable effect builds, runs and agrees with the interpreter =="
# Run the compile-and-run lane FIRST to establish the fixture is a legal program rather than a syntax error.
set +e
$HEY_RUN "$DEAD_FIXTURE" > "$OUT/dead_run.out" 2> "$OUT/dead_run.err"
dead_run_status=$?
set -e
[ "$dead_run_status" = "0" ] \
  || { cat "$OUT/dead_run.err" >&2; fail_step "step 4 (the fixture is not a legal program -- the interpreter rejected it)"; }
echo "no-effect fixture is a LEGAL program (compile-and-run lane accepts it, exit 0)"
$HEY build "$DEAD_FIXTURE" -o "$OUT/dead_art" > "$OUT/dead_build.log" 2>&1 \
  || { cat "$OUT/dead_build.log" >&2; fail_step "step 4 (the product compiler refused a legal program)"; }
set +e
"$OUT/dead_art" > "$OUT/dead_art.out" 2> "$OUT/dead_art.err"
dead_art_status=$?
set -e
[ "$dead_art_status" = "$dead_run_status" ] || fail_step "step 4 (product binary exited $dead_art_status, interpreter $dead_run_status)"
cmp -s "$OUT/dead_run.out" "$OUT/dead_art.out" \
  || { diff "$OUT/dead_run.out" "$OUT/dead_art.out" >&2 || true; fail_step "step 4 (interpreter and product disagree on the no-effect program)"; }
echo "no-effect program: product build runs, exit and stdout byte-identical to the interpreter"

echo "== step 7: an EMPTY program block stays legal =="
# Shipped corpus files emit an empty program block by design; they keep building and running.
$HEY build "$EMPTY_FIXTURE" -o "$OUT/empty" > "$OUT/empty.log" 2>&1 \
  || { cat "$OUT/empty.log" >&2; fail_step "step 7 (an empty program block no longer builds)"; }
set +e
"$OUT/empty" > "$OUT/empty.out" 2>&1
empty_status=$?
set -e
[ "$empty_status" = "0" ] || fail_step "step 7 (empty-program app exited $empty_status, expected 0)"
echo "empty program block: still builds and runs, exit 0"

echo "== step 9: BLOCK TRUNCATION -- positive control, the LET-BOUND twin builds COMPLETE =="
# The two fixtures differ only in statement position vs let-binding, so step 10 carries no information unless this twin prints all three lines.
$HEY build "$BOUND_FIXTURE" -o "$OUT/bound" > "$OUT/bound_build.log" 2>&1 \
  || { cat "$OUT/bound_build.log" >&2; fail_step "step 9 (the let-bound twin failed to build)"; }
set +e
"$OUT/bound" > "$OUT/bound.out" 2>&1
bound_status=$?
set -e
[ "$bound_status" = "0" ] || fail_step "step 9 (bound twin exited $bound_status, expected 0)"
echo "---- bound twin output ----"
cat "$OUT/bound.out"
echo "---- end ----"
# All three lines, in order; the MIDDLE one is the tell, since it is the statement truncation drops.
grep -q 'entry-guard-bound: helper ran' "$OUT/bound.out" \
  || fail_step "step 9 (bound twin lost the helper line)"
grep -q 'entry-guard-bound: after the call' "$OUT/bound.out" \
  || fail_step "step 9 (bound twin lost the post-call line -- the let-bound form is truncating too)"
grep -q 'entry-guard-bound: program tail' "$OUT/bound.out" \
  || fail_step "step 9 (bound twin lost the program-tail line)"
bound_lines=$(wc -l < "$OUT/bound.out" | tr -d ' ')
[ "$bound_lines" = "3" ] || fail_step "step 9 (bound twin printed $bound_lines line(s), expected exactly 3)"
echo "bound twin: built, ran, printed all 3 lines in full, exit 0"

echo "== step 10: BLOCK TRUNCATION -- the shape is FIXED and must lower COMPLETE =="
# Since v0.99.407a the statement-position shape lowers complete; test/regression_statement_position_calls.sh owns the fixed semantics.
set +e
$HEY_RUN "$TRUNC_FIXTURE" > "$OUT/trunc_run.out" 2> "$OUT/trunc_run.err"
trunc_run_status=$?
set -e
[ "$trunc_run_status" = "0" ] \
  || { cat "$OUT/trunc_run.err" >&2; fail_step "step 10 (the truncation fixture is not a legal program)"; }
echo "---- compile-and-run lane output ----"; cat "$OUT/trunc_run.out"; echo "---- end ----"
grep -q 'entry-guard-trunc: after the call' "$OUT/trunc_run.out" \
  || fail_step "step 10 (compile-and-run lane dropped the post-call statement)"
run_lines=$(wc -l < "$OUT/trunc_run.out" | tr -d ' ')
[ "$run_lines" = "3" ] \
  || fail_step "step 10 (compile-and-run lane printed $run_lines line(s), expected exactly 3)"
echo "compile-and-run lane: all 3 lines, exit 0"

rm -f "$OUT/trunc_art"
set +e
$HEY build "$TRUNC_FIXTURE" -o "$OUT/trunc_art" > "$OUT/trunc.log" 2>&1
trunc_status=$?
set -e
[ "$trunc_status" = "0" ] \
  || { cat "$OUT/trunc.log" >&2; fail_step "step 10 (the statement-position shape no longer builds -- v0.99.407a regressed)"; }
[ -x "$OUT/trunc_art" ] || fail_step "step 10 (build reported success but wrote no artifact)"
"$OUT/trunc_art" > "$OUT/trunc_art.out" 2>&1
trunc_art_status=$?
[ "$trunc_art_status" = "0" ] || fail_step "step 10 (artifact exited $trunc_art_status, expected 0)"
echo "---- artifact output ----"; cat "$OUT/trunc_art.out"; echo "---- end ----"
grep -q 'entry-guard-trunc: helper ran' "$OUT/trunc_art.out" \
  || fail_step "step 10 (artifact lost the helper line)"
grep -q 'entry-guard-trunc: after the call' "$OUT/trunc_art.out" \
  || fail_step "step 10 (artifact lost the post-call line -- the block is truncated again)"
grep -q 'entry-guard-trunc: program tail' "$OUT/trunc_art.out" \
  || fail_step "step 10 (artifact lost the program-tail line)"
art_lines=$(wc -l < "$OUT/trunc_art.out" | tr -d ' ')
[ "$art_lines" = "3" ] || fail_step "step 10 (artifact printed $art_lines line(s), expected exactly 3)"
# Both lanes must agree byte for byte, or a fix that repaired only one consumer passes.
cmp -s "$OUT/trunc_run.out" "$OUT/trunc_art.out" \
  || { diff "$OUT/trunc_run.out" "$OUT/trunc_art.out" >&2 || true; fail_step "step 10 (interpreter and native lanes disagree on the statement-position shape)"; }
echo "statement position: builds clean, all 3 lines, exit 0, both lanes byte-identical"

echo "== step 11: user-written dead code after an EXPLICIT return still builds =="
# An explicit `return x` followed by more statements is user-written dead code, not an emitter decision.
cat > "$OUT/explicit_return.jyt" <<'EXPLICIT_EOF'
module EntryGuardExplicit
  fn caller(n)
    return n
    says 'entry-guard-explicit: dead code after an explicit return'
  end
end

program
  EntryGuardExplicit.caller(1)
  says 'entry-guard-explicit: program tail'
end
EXPLICIT_EOF
$HEY build "$OUT/explicit_return.jyt" -o "$OUT/explicit_return" > "$OUT/explicit_return.log" 2>&1 \
  || { cat "$OUT/explicit_return.log" >&2; fail_step "step 11 (an explicit return followed by dead code no longer builds)"; }
set +e
"$OUT/explicit_return" > "$OUT/explicit_return.out" 2>&1
explicit_status=$?
set -e
[ "$explicit_status" = "0" ] || fail_step "step 11 (explicit-return app exited $explicit_status, expected 0)"
grep -qx 'entry-guard-explicit: program tail' "$OUT/explicit_return.out" || fail_step "step 11 (explicit-return app lost the program tail)"
if grep -q 'dead code after an explicit return' "$OUT/explicit_return.out"; then
  fail_step "step 11 (code after an explicit return ran)"
fi
echo "explicit return + dead code: builds, runs, the tail prints and the dead code does not"

echo
printf 'entry call elision guard ok compiler=hey-build shapes=cli-entry,inline,empty-program,no-effect-program stage0=retired\n'
printf 'block truncation guard ok classifier=statement-position-fixed-v0.99.407a shape=statement-position-call-lowers-complete-3-lines lanes=interpreter+product-byte-identical positive=let-bound-twin-complete-3-lines explicit-return-dead-code=allowed\n'
