#!/usr/bin/env sh
# Value-semantics battery: every case asserts only that the source value read back THROUGH ITS ORIGINAL BINDING is byte-identical, never mechanism (no clone counts, no pointer identity, no refs==1), because I5 changes the mechanism on purpose; layer 1 is language fixtures on both lanes, layer 2 a C ownership driver that can construct a genuine alias, and step 0 must run first showing each detector reject a deliberately wrong expectation.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

OUT=build/regression-value-semantics-guard
rm -rf "$OUT"
mkdir -p "$OUT"

DRIVER_SRC=test/fixtures/native/value_semantics_ownership_driver.c
CC="${JYT_LLVM_CC:-${CLANG:-cc}}"
TLS_LIBS="$(./bin/subcmds/jayotee-openssl-flags libs 2>/dev/null || true)"
case "$(uname -s)" in
  Linux) LOADER_LIBS="-ldl -lm" ;;
  *)     LOADER_LIBS="" ;;
esac

# Families whose guard is a live violation, keyed on the case label the fixtures print; the list is deliberately EMPTY since byte_buffer was removed (maintainer ruling 2026-07-27) and the plumbing stays so the next live violation has somewhere to be named.
EXPECTED_RED_CASES=""

fail_step() {
  echo "regression_value_semantics_guard: FAILED at $1" >&2
  exit 1
}

# Reads a `case <label>` / <guard> / <vacuity> transcript and prints one `<label> <guard> <vacuity>` row per case.
transcript_rows() {
  awk '
    /^case / { label = substr($0, 6); getline guard; getline vacuity;
               print label " " guard " " vacuity }
  ' "$1"
}

echo "== step 0a: the C driver's detector REJECTS a deliberately wrong expectation =="
$CC -O2 -g -Wall -Wextra -Werror -std=c11 -pthread -Iruntime \
  "$DRIVER_SRC" build/jyt_runtime.o $TLS_LIBS $LOADER_LIBS -o "$OUT/driver" \
  > "$OUT/driver-build.log" 2>&1 || { cat "$OUT/driver-build.log" >&2; fail_step "step 0a (driver build)"; }
if "$OUT/driver" --self-test-must-fail > "$OUT/driver-selftest.log" 2>&1; then
  cat "$OUT/driver-selftest.log" >&2
  fail_step "step 0a (the driver's self-test EXITED ZERO on a deliberately wrong expectation: it does not assert)"
fi
grep -q 'self-test ok' "$OUT/driver-selftest.log" \
  || { cat "$OUT/driver-selftest.log" >&2; fail_step "step 0a (self-test failed for the wrong reason)"; }
echo "driver detector: rejects a wrong expectation, exits nonzero"

echo "== step 0b: THIS SCRIPT's transcript checker rejects a doctored transcript =="
# A parser that cannot see a `false` would pass every fixture forever.
printf 'case probe|route\nfalse\ntrue\n' > "$OUT/doctored.txt"
doctored_rows="$(transcript_rows "$OUT/doctored.txt")"
[ "$doctored_rows" = "probe|route false true" ] \
  || fail_step "step 0b (the transcript parser did not read the doctored case: got '$doctored_rows')"
printf 'case probe|route\ntrue\ntrue\n' > "$OUT/clean.txt"
[ "$(transcript_rows "$OUT/clean.txt")" = "probe|route true true" ] \
  || fail_step "step 0b (the transcript parser mis-read a clean case: positive control)"
echo "transcript checker: reads guard and vacuity, distinguishes false from true"

echo "== step 1: LAYER 2 -- the C ownership driver, plain build =="
# The PLAIN build is the primary detector: a successful write-through touches no freed memory so ASAN cannot see it; ASAN is corroboration for ownership bookkeeping only.
if ! "$OUT/driver" > "$OUT/driver-plain.log" 2>&1; then
  cat "$OUT/driver-plain.log" >&2
  fail_step "step 1 (the ownership driver reported an unexpected failure)"
fi
cat "$OUT/driver-plain.log"
grep -q 'unexpected_failures=0' "$OUT/driver-plain.log" \
  || fail_step "step 1 (driver did not report unexpected_failures=0)"
if grep -q 'EXPECTED-RED-BUT-GREEN' "$OUT/driver-plain.log"; then
  fail_step "step 1 (an expected-red family went GREEN -- promote it out of the list, or the assertion stopped testing the observable)"
fi

echo "== step 2: LAYER 2 under ASAN (corroboration: ownership bookkeeping) =="
$CC -O1 -g -fsanitize=address -fno-omit-frame-pointer -std=c11 -pthread -Iruntime \
  $(./bin/subcmds/jayotee-openssl-flags cflags 2>/dev/null || true) \
  -DHEY_VERSION='"asan"' "$DRIVER_SRC" runtime/jyt_runtime_bundle.c $TLS_LIBS $LOADER_LIBS \
  -o "$OUT/driver-asan" > "$OUT/driver-asan-build.log" 2>&1 \
  || { tail -40 "$OUT/driver-asan-build.log" >&2; fail_step "step 2 (ASAN driver build)"; }
# detect_leaks=0 is deliberate and narrow -- actor and named-job-pool scheduler state is intentionally never freed before exit -- but every memory ERROR class (use-after-free, double free, invalid free, buffer overflow) stays enabled.
if ! ASAN_OPTIONS=detect_leaks=0 "$OUT/driver-asan" > "$OUT/driver-asan.log" 2>&1; then
  cat "$OUT/driver-asan.log" >&2
  fail_step "step 2 (ASAN driver reported an unexpected failure)"
fi
if grep -q 'ERROR: AddressSanitizer' "$OUT/driver-asan.log"; then
  cat "$OUT/driver-asan.log" >&2
  fail_step "step 2 (AddressSanitizer reported a memory error)"
fi
grep -q 'unexpected_failures=0' "$OUT/driver-asan.log" \
  || fail_step "step 2 (ASAN driver did not report unexpected_failures=0)"
echo "ASAN: clean, same verdicts as the plain build"

echo "== step 3: LAYER 1 -- core families, isolation boundaries, acyclicity, both lanes =="
for fixture in core boundaries acyclicity; do
  src="test/fixtures/compiler/value_semantics_guard_$fixture.jyt"
  ./bin/subcmds/jayotee-selfc "$src" -o "$OUT/$fixture" > "$OUT/$fixture-build.log" 2>&1 \
    || { tail -20 "$OUT/$fixture-build.log" >&2; fail_step "step 3 ($fixture: compile)"; }
  "$OUT/$fixture" > "$OUT/$fixture-compiled.txt" 2>&1 \
    || fail_step "step 3 ($fixture: the COMPILED binary exited nonzero)"
  ./bin/jayotee "$src" > "$OUT/$fixture-interpreted.txt" 2>&1 \
    || fail_step "step 3 ($fixture: the INTERPRETED run exited nonzero)"
  # Dual-lane parity: the interpreter is the reference and the compiled program must agree byte for byte, so a divergence is a finding even when both lanes are internally green.
  cmp "$OUT/$fixture-compiled.txt" "$OUT/$fixture-interpreted.txt" \
    || fail_step "step 3 ($fixture: the two lanes DISAGREE -- see $OUT/$fixture-{compiled,interpreted}.txt)"
  echo "  $fixture: lanes agree byte for byte"
done

echo "== step 4: every case's verdict, against the expected-red list =="
verdict_failures=0
for fixture in core boundaries acyclicity; do
  transcript_rows "$OUT/$fixture-compiled.txt" > "$OUT/$fixture-rows.txt"
  [ -s "$OUT/$fixture-rows.txt" ] || fail_step "step 4 ($fixture: transcript has no cases -- the fixture printed nothing parseable)"
  # Every case the fixture DECLARES must appear in the transcript, or a run that compiled, exited 0 and stopped printing halfway would pass with a silently smaller battery.
  declared_cases="$(grep -c "^ *says 'case " "test/fixtures/compiler/value_semantics_guard_$fixture.jyt" || true)"
  reported_cases="$(wc -l < "$OUT/$fixture-rows.txt" | tr -d ' ')"
  [ "$declared_cases" -eq "$reported_cases" ] \
    || fail_step "step 4 ($fixture: the fixture declares $declared_cases cases but the run reported $reported_cases -- the transcript is truncated or a case stopped printing)"
  while read -r label guard vacuity; do
    expected_red=no
    if printf '%s\n' "$EXPECTED_RED_CASES" | grep -qxF "$label"; then expected_red=yes; fi
    # Vacuity is never optional in either direction: a case whose derivation did not happen proves nothing about the source.
    if [ "$vacuity" != "true" ]; then
      echo "  VACUOUS  $fixture $label (the derivation did not happen; the guard proved nothing)"
      verdict_failures=$((verdict_failures + 1))
      continue
    fi
    if [ "$expected_red" = yes ]; then
      if [ "$guard" = "false" ]; then
        echo "  EXPECTED-RED  $fixture $label  (live violation; I5 stage (a) ticket)"
      else
        echo "  EXPECTED-RED-BUT-GREEN  $fixture $label -- promote it out of EXPECTED_RED_CASES, or the assertion stopped testing the observable"
        verdict_failures=$((verdict_failures + 1))
      fi
    else
      if [ "$guard" = "true" ]; then
        echo "  ok       $fixture $label"
      else
        echo "  FAIL     $fixture $label (source value CHANGED through its own binding)"
        verdict_failures=$((verdict_failures + 1))
      fi
    fi
  done < "$OUT/$fixture-rows.txt"
done
[ "$verdict_failures" -eq 0 ] || fail_step "step 4 ($verdict_failures case verdict(s) wrong)"

# Step 5 (the set-on-parameter-slot route) is gone because trunk fdf31642 fixed it; the case moved into value_semantics_guard_core.jyt with its phrasing UNCHANGED and step 4 now walks it as an ordinary must-pass case on both lanes.

echo "== step 6: the falsification hook's site count matches the source =="
# The declared constant and the labelled sites are counted independently and compared, so a refactor that drops a hook site is a loud count mismatch rather than a silently unfalsifiable family.
declared="$(awk '/^#define JYT_VALUE_SEMANTICS_VIOLATION_SITES /{print $3}' runtime/jyt_rt_internal.h runtime/jyt_rt_alloc.c 2>/dev/null | head -n 1)"
[ -n "$declared" ] || fail_step "step 6 (JYT_VALUE_SEMANTICS_VIOLATION_SITES is no longer declared in runtime/jyt_rt_internal.h)"
counted="$(cat runtime/hey_rt_*.c runtime/pal_*.c runtime/jyt_rt_internal.h | grep -c 'falsification-site ' || true)"
echo "  declared=$declared labelled_sites=$counted"
[ "$declared" -eq "$counted" ] \
  || fail_step "step 6 (hook site count mismatch: declared $declared, found $counted -- a site was added or dropped; fix the guard, never the count)"

echo "== step 7: the hook is compiled into the shipped runtime, and is OFF by default =="
# The falsification hook is compiled in unconditionally on purpose because a build-mode or patch-script falsification rots silently: proven present in the linked binary and proven inert while the variable is unset.
grep -q 'JYT_VIOLATE_VALUE_SEMANTICS' "$OUT/driver" \
  || fail_step "step 7 (the linked driver does not contain the hook's env-var name: the binary under test predates the hook)"
grep -q 'JYT_VIOLATE_VALUE_SEMANTICS' "$OUT/core" \
  || fail_step "step 7 (the linked layer-1 binary does not contain the hook's env-var name)"
echo "  present in both linked binaries; default-off contract exercised by steps 1-4"

echo
echo "value semantics guard ok"
echo "  layer 2: $(grep -c '^ok   family=' "$OUT/driver-plain.log" || true) ABI cases green, 0 expected-red families"
echo "  layer 1: $(cat "$OUT"/core-rows.txt "$OUT"/boundaries-rows.txt "$OUT"/acyclicity-rows.txt | wc -l | tr -d ' ') cases over 3 fixtures, both lanes, byte-for-byte lane parity"
echo "  expected red: none -- the byte-buffer families went away with byte_buffer itself (maintainer ruling 2026-07-27)"
echo "  promoted:     set-on-parameter-slot, expected-red at authoring, fixed by trunk fdf31642, now an ordinary core case"
echo "  hook sites: $declared, asserted against the source"
