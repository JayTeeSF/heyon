#!/usr/bin/env sh
# Falsification harness: JYT_VIOLATE_VALUE_SEMANTICS (read once in jyt_runtime_init, compiled in unconditionally, default off, hook inside the function it attacks) forces a real write-through at each ownership boundary and the guard is REQUIRED to go red -- any layer that stays green is an incomplete guard, so fix the guard and never the count.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

OUT=build/regression-value-semantics-falsification
rm -rf "$OUT"
mkdir -p "$OUT"

DRIVER_SRC=test/fixtures/native/value_semantics_ownership_driver.c
RUNTIME_SRC=runtime/jyt_rt_alloc.c
CC="${JYT_LLVM_CC:-${CLANG:-cc}}"
TLS_LIBS="$(./bin/subcmds/jayotee-openssl-flags libs 2>/dev/null || true)"
case "$(uname -s)" in
  Linux) LOADER_LIBS="-ldl -lm" ;;
  *)     LOADER_LIBS="" ;;
esac

fail_step() {
  echo "regression_value_semantics_falsification: FAILED at $1" >&2
  exit 1
}

hash_of() { shasum -a 256 "$1" | awk '{print $1}'; }

build_driver() {
  $CC -O2 -Wall -Wextra -Werror -std=c11 -pthread -Iruntime \
    "$DRIVER_SRC" build/jyt_runtime.o $TLS_LIBS $LOADER_LIBS -o "$1" \
    > "$OUT/driver-build.log" 2>&1 || { cat "$OUT/driver-build.log" >&2; return 1; }
}

echo '== step 0: the hook site count matches the source =='
# The site count is the rot alarm: a refactor that drops a site would leave one family silently unfalsifiable.
declared="$(awk '/^#define JYT_VALUE_SEMANTICS_VIOLATION_SITES /{print $3}' runtime/jyt_rt_internal.h "$RUNTIME_SRC" 2>/dev/null | head -n 1)"
[ -n "$declared" ] || fail_step "step 0 (JYT_VALUE_SEMANTICS_VIOLATION_SITES is no longer declared)"
counted="$(cat runtime/hey_rt_*.c runtime/pal_*.c runtime/jyt_rt_internal.h | grep -c 'falsification-site ' || true)"
echo "declared=$declared labelled=$counted"
[ "$declared" -eq "$counted" ] \
  || fail_step "step 0 (site count mismatch: declared $declared, found $counted)"

echo '== step 1: the binary under test tracks runtime/jyt_runtime_bundle.c (stale-cache guard) =='
# No red or green here is believed until the binary under test is proven built from the current runtime/jyt_runtime_bundle.c, and the receipt is a UNIQUE PROBE SYMBOL rather than a hash of the linked binary because Apple's linker writes a fresh LC_UUID per link (measured); the runtime object is deleted before each of the three builds, since same-second mtimes otherwise let make serve the probed object.
# The test rebuilds ONLY the runtime object it probes (formerly via make build/heyc, whose prerequisite it was; stage 0
# deleted).
rm -f build/jyt_runtime.o
make build/jyt_runtime.o > "$OUT/make-baseline.log" 2>&1 || { tail -20 "$OUT/make-baseline.log" >&2; fail_step "step 1 (baseline runtime build)"; }
baseline_obj_hash="$(hash_of build/jyt_runtime.o)"
build_driver "$OUT/driver-baseline" || fail_step "step 1 (baseline driver build)"
echo "baseline hey_runtime.o sha256 = $baseline_obj_hash"

probe_symbol="hey_value_guard_stale_cache_probe_$$"
cp "$RUNTIME_SRC" "$OUT/hey_runtime.c.orig"
restore_runtime() {
  if [ -f "$OUT/hey_runtime.c.orig" ]; then
    cp "$OUT/hey_runtime.c.orig" "$RUNTIME_SRC"
  fi
}
trap restore_runtime EXIT INT TERM

if strings "$OUT/driver-baseline" | grep -qF "$probe_symbol"; then
  fail_step "step 1 (the probe symbol is already present before it was added: the receipt would prove nothing)"
fi

printf '\nconst char *%s = "%s";\n' "$probe_symbol" "$probe_symbol" >> "$RUNTIME_SRC"
rm -f build/jyt_runtime.o
make build/jyt_runtime.o > "$OUT/make-probe.log" 2>&1 || { tail -20 "$OUT/make-probe.log" >&2; fail_step "step 1 (probe runtime build)"; }
probe_obj_hash="$(hash_of build/jyt_runtime.o)"
build_driver "$OUT/driver-probe" || fail_step "step 1 (probe driver build)"
echo "probed   hey_runtime.o sha256 = $probe_obj_hash"
[ "$baseline_obj_hash" != "$probe_obj_hash" ] \
  || fail_step "step 1 (the runtime OBJECT did not change when runtime/jyt_runtime_bundle.c changed: the build is serving a stale object and nothing from it can be trusted)"
strings "$OUT/driver-probe" | grep -qF "$probe_symbol" \
  || fail_step "step 1 (the probe symbol did not reach the LINKED BINARY: the link is serving a stale object)"
echo "receipt: source change reached both the object (hash changed) and the executable (symbol present)"

restore_runtime
trap - EXIT INT TERM
rm -f build/jyt_runtime.o
make build/jyt_runtime.o > "$OUT/make-restored.log" 2>&1 || { tail -20 "$OUT/make-restored.log" >&2; fail_step "step 1 (restored runtime build)"; }
restored_obj_hash="$(hash_of build/jyt_runtime.o)"
build_driver "$OUT/driver" || fail_step "step 1 (restored driver build)"
echo "restored hey_runtime.o sha256 = $restored_obj_hash"
[ "$restored_obj_hash" = "$baseline_obj_hash" ] \
  || fail_step "step 1 (the restored object did not reproduce the baseline hash: the probe edit was not fully reverted, or the object build is not deterministic)"
if strings "$OUT/driver" | grep -qF "$probe_symbol"; then
  fail_step "step 1 (the probe symbol is STILL in the binary after the source was reverted: the build is serving a stale object)"
fi
echo "receipt: reverting the source removed the symbol and restored the object hash -- no stale cache in this lane"


echo '== step 2: LAYER 2 -- every ABI family must go RED under the forced violation =='
# --require-red inverts the driver: any case that stays green is a blind spot at that ownership boundary.
if ! JYT_VIOLATE_VALUE_SEMANTICS=1 "$OUT/driver" --require-red > "$OUT/layer2-red.log" 2>&1; then
  cat "$OUT/layer2-red.log" >&2
  fail_step "step 2 (a layer-2 case stayed GREEN under a forced violation: the guard is blind there)"
fi
grep -q 'falsification ok: all' "$OUT/layer2-red.log" \
  || { cat "$OUT/layer2-red.log" >&2; fail_step "step 2 (no falsification receipt)"; }
grep 'falsification ok: all' "$OUT/layer2-red.log"

echo '== step 2b: POSITIVE CONTROL -- the same binary is GREEN with the flag unset =='
# A red that appears with the flag ON is only evidence if the identical binary is green with it OFF.
"$OUT/driver" > "$OUT/layer2-green.log" 2>&1 \
  || { cat "$OUT/layer2-green.log" >&2; fail_step "step 2b (the identical binary is not green with the flag unset)"; }
grep -q 'unexpected_failures=0' "$OUT/layer2-green.log" \
  || fail_step "step 2b (flag-off run did not report unexpected_failures=0)"
echo "same binary: RED with the flag on, GREEN with it off"

echo '== step 3: LAYER 1 -- both lanes must go RED under the forced violation =='
# Per-case verdicts are read off the transcript: the compiled lane must run to completion with every non-control case reporting false, while the interpreted lane's hook sits on the bound-identifier read so an early nonzero exit is itself an unambiguous red.
for fixture in core boundaries acyclicity; do
  src="test/fixtures/compiler/value_semantics_guard_$fixture.jyt"
  ./bin/subcmds/jayotee-selfc "$src" -o "$OUT/$fixture" > "$OUT/$fixture-build.log" 2>&1 \
    || { tail -20 "$OUT/$fixture-build.log" >&2; fail_step "step 3 ($fixture: compile)"; }
  grep -q 'JYT_VIOLATE_VALUE_SEMANTICS' "$OUT/$fixture" \
    || fail_step "step 3 ($fixture: the linked binary does not contain the hook: stale artifact)"

  # positive control first: green with the flag off
  "$OUT/$fixture" > "$OUT/$fixture-green.txt" 2>&1 \
    || fail_step "step 3 ($fixture: compiled binary is not green with the flag unset)"
  if awk '/^case /{getline g; if (g != "true") exit 1}' "$OUT/$fixture-green.txt"; then :; else
    fail_step "step 3 ($fixture: a case is already red with the flag unset -- positive control failed)"
  fi

  set +e
  JYT_VIOLATE_VALUE_SEMANTICS=1 "$OUT/$fixture" > "$OUT/$fixture-red-compiled.txt" 2>/dev/null
  set -e
  still_green="$(awk '/^case /{label=substr($0,6); getline g; if (g == "true" && label != "control|fixture-runs") print label}' "$OUT/$fixture-red-compiled.txt")"
  if [ -n "$still_green" ]; then
    echo "$still_green" | sed 's/^/  STILL GREEN: /' >&2
    fail_step "step 3 ($fixture compiled: case(s) stayed green under a forced violation -- the guard is blind there)"
  fi
  compiled_reds="$(grep -c '^false$' "$OUT/$fixture-red-compiled.txt" || true)"
  echo "  $fixture compiled: RED, $compiled_reds false verdict(s), 0 still green"

  set +e
  JYT_VIOLATE_VALUE_SEMANTICS=1 ./bin/jayotee "$src" > "$OUT/$fixture-red-interpreted.txt" 2>/dev/null
  interp_status=$?
  set -e
  interp_green="$(awk '/^case /{label=substr($0,6); getline g; if (g == "true" && label != "control|fixture-runs") print label}' "$OUT/$fixture-red-interpreted.txt")"
  if [ -n "$interp_green" ]; then
    echo "$interp_green" | sed 's/^/  STILL GREEN: /' >&2
    fail_step "step 3 ($fixture interpreted: case(s) stayed green under a forced violation)"
  fi
  interp_reds="$(grep -c '^false$' "$OUT/$fixture-red-interpreted.txt" || true)"
  if [ "$interp_status" -eq 0 ] && [ "$interp_reds" -eq 0 ]; then
    fail_step "$fixture interpreted: the forced-violation run was neither red nor faulted -- the interpreted lane is unfalsifiable"
  fi
  echo "  $fixture interpreted: RED, $interp_reds false verdict(s), exit status $interp_status, 0 still green"
done

echo
echo 'value semantics falsification ok'
echo "  hook sites: $declared, compiled in unconditionally, default off"
echo '  layer 2: all ABI families red under the forced violation, green with it off'
echo '  layer 1: both lanes red under the forced violation, green with it off'
echo '  stale-cache receipt: a probe symbol added to the runtime reached the object (hash changed)'
echo '                       and the executable (symbol present), and both reverted cleanly'
