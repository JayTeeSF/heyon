#!/usr/bin/env sh
# WATCHED RED [--verbose]: measure `emit-llvm` and never a build, because `heyc build` falls back to the native consumer and still writes a complete .ll; exit 1 with every row REDASEXPECTED is the STEADY STATE, a FAMILY-CLOSED row means promote it deliberately, and a different diagnostic is a failure, not a pass.

set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
. ./libexec/htgz-env.sh

VERBOSE=0
if [ "${1:-}" = '--verbose' ]; then VERBOSE=1; fi

FIXROOT='test/fixtures/restructure/llvm_carried_body'
WORK="${JYT_COMPILER_BUILD_DIR:-build}/l6-carried-body-families"
rm -rf "$WORK"
mkdir -p "$WORK"

# ROW TABLE `family|fixture|grep -F diagnostic substring|interpreter stdout`, where stdout spells newline `@` and empty `@EMPTY@`, and a diagnostic of exactly `CONTROL` INVERTS the row (that fixture lowers today and must keep lowering).
ROWS_FILE="$WORK/rows.psv"
cat > "$ROWS_FILE" <<'PSV'
f1_imported_module_facade|facade_call_str.jyt|unsupported string expression for the Hey LLVM emitter slice: local b1 r:str = Text.trim("  a  ")|a
f1_imported_module_facade|control_inline_module.jyt|CONTROL|2
f2_builtin_rung_table|to_json_binding.jyt|unsupported string expression for the Hey LLVM emitter slice: local b2 r:str = to_json(d)|{"a":1}
f3_non_atomic_operand|concat_call_term.jyt|unsupported string expression for the Hey LLVM emitter slice: local b1 r:str = to_s(1) + "x"|1x
f4_statement_payload_walker|say_bool_local.jyt|unsupported boolean payload for the Hey LLVM emitter slice: say bool r|true
f5_return_expression|ret_bool_compare.jyt|unsupported return expression for the Hey LLVM emitter slice: ret bool v % 2 == 0|true
f6_loop_element_binding|bfor_spread_store.jyt|unsupported boxed expression for the Hey LLVM emitter slice: store a:boxed = [...a, v]|2
f6_loop_element_binding|bfor_boxed_slice.jyt|unsupported boxed payload for the Hey LLVM emitter slice: say boxed slice(v, 0, 1)|a@c
f7_for_target_vocabulary|for_literal_with_comma.jyt|unsupported for record for the Hey LLVM emitter slice: control boxed for b1 m in ["a,b", "c"]|a,b@c
f8_actor_receive_body|actor_say_builtin.jyt|unsupported actor operation for the Hey LLVM emitter slice: say boxed get(event, 0)|visit
f9_missing_mir_verb|range_for.jyt|unsupported MIR operation for the Hey LLVM emitter slice: control range i64 for b1 value in 0..<10|0@1@2@3@4@5@6@7@8@9
u1_unclassified|library_unit.jyt|unsupported MIR unit for the Hey LLVM emitter: unit library|@EMPTY@
PSV

fail_count=0
closed_count=0
red_count=0
row_count=0

report() { printf '%s\n' "$*"; }

# FD 3 keeps the row table out of the compiler subprocesses' stdin.
while IFS= read -r row <&3; do
  if [ -z "$row" ]; then
    continue
  fi
  family=$(printf '%s' "$row" | cut -d'|' -f1)
  fixture=$(printf '%s' "$row" | cut -d'|' -f2)
  needle=$(printf '%s' "$row" | cut -d'|' -f3)
  oracle_raw=$(printf '%s' "$row" | cut -d'|' -f4)
  if [ "$oracle_raw" = '@EMPTY@' ]; then
    oracle='@EMPTY@'
  else
    oracle=$(printf '%s' "$oracle_raw" | tr '@' '\n')
  fi
  src="$FIXROOT/$family/$fixture"
  row_count=$((row_count + 1))

  if [ ! -f "$src" ]; then
    report "MISSINGFIXTURE $family/$fixture"
    fail_count=$((fail_count + 1))
    continue
  fi

  w="$WORK/$family/$(printf '%s' "$fixture" | tr -c 'A-Za-z0-9_' '_')"
  mkdir -p "$w"

  # 1. ORACLE -- the fixture must be real, runnable Hey.
  if ! ./build/jayotee "$src" > "$w/oracle.out" 2> "$w/oracle.err"; then
    report "ORACLEFAILED    $family/$fixture -- the interpreter cannot run this fixture"
    if [ "$VERBOSE" -eq 1 ]; then sed -n '1,3p' "$w/oracle.err"; fi
    fail_count=$((fail_count + 1))
    continue
  fi
  if [ "$oracle" = '@EMPTY@' ]; then
    : > "$w/oracle.expected"
  else
    printf '%s\n' "$oracle" > "$w/oracle.expected"
  fi
  if ! diff -q "$w/oracle.expected" "$w/oracle.out" >/dev/null 2>&1; then
    report "ORACLEDRIFT     $family/$fixture -- interpreter output changed"
    if [ "$VERBOSE" -eq 1 ]; then diff -u "$w/oracle.expected" "$w/oracle.out" || true; fi
    fail_count=$((fail_count + 1))
    continue
  fi

  # 2/3. The Hey-owned emitter, fail-closed, no self-host build involved.
  if ! ./build/jayotee tools/jyt_selfc_pipeline.jyt \
       emit-hir "$src" "$w/a.hir" >"$w/hir.out" 2>"$w/hir.err"; then
    report "HIRBLOCKED      $family/$fixture -- $(head -1 "$w/hir.err")"
    fail_count=$((fail_count + 1))
    continue
  fi
  if ! ./build/jayotee tools/jyt_selfc_pipeline.jyt \
       lower-mir "$w/a.hir" "$w/a.mir" >"$w/mir.out" 2>"$w/mir.err"; then
    report "MIRBLOCKED      $family/$fixture -- $(head -1 "$w/mir.err")"
    fail_count=$((fail_count + 1))
    continue
  fi

  set +e
  ./build/jayotee tools/jyt_selfc_pipeline.jyt \
    emit-llvm "$w/a.mir" "$w/a.ll" >"$w/ll.out" 2>"$w/ll.err"
  status=$?
  set -e

  if [ "$needle" = 'CONTROL' ]; then
    if [ "$status" -eq 0 ]; then
      report "CONTROLHELD     $family/$fixture"
      red_count=$((red_count + 1))
    else
      report "CONTROLBROKEN   $family/$fixture -- this fixture used to lower and no longer does"
      report "  $(head -1 "$w/ll.err")"
      fail_count=$((fail_count + 1))
    fi
    continue
  fi

  if [ "$status" -eq 0 ]; then
    report "FAMILYCLOSED    $family/$fixture -- emit-llvm now succeeds. Link the .ll, diff its stdout against $w/oracle.expected, then promote this row."
    closed_count=$((closed_count + 1))
    continue
  fi

  if [ "$status" -ne 70 ]; then
    report "STATUSDRIFT     $family/$fixture -- expected exit 70, got $status"
    fail_count=$((fail_count + 1))
    continue
  fi

  if grep -Fq "$needle" "$w/ll.err"; then
    report "REDASEXPECTED   $family/$fixture"
    red_count=$((red_count + 1))
  else
    report "DIAGNOSTICDRIFT $family/$fixture"
    report "  expected substring: $needle"
    report "  actual:             $(head -1 "$w/ll.err")"
    fail_count=$((fail_count + 1))
  fi
done 3< "$ROWS_FILE"

report ""
report "rows=$row_count red_as_expected_or_control_held=$red_count family_closed=$closed_count unexpected=$fail_count"

if [ "$fail_count" -ne 0 ]; then
  report "L6 CARRIED-BODY FAMILIES: UNEXPECTED RESULTS -- investigate before doing anything else."
  exit 2
fi
if [ "$closed_count" -ne 0 ]; then
  report "L6 CARRIED-BODY FAMILIES: $closed_count family(ies) now lower. Promote them."
  exit 1
fi
report "L6 CARRIED-BODY FAMILIES: all $red_count rows held -- every red row red for exactly its pinned reason, every control still lowering. This is the expected steady state."
exit 1
