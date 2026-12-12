#!/bin/sh
# JYT_RC_ASSERT contract (refs >= 1 on every touch, refs == 1 before a licensed in-place indexed store), falsified by patched COPIES under build/ -- runtime/jyt_runtime_bundle.c is never written by this script.
set -u
cd "$(dirname "$0")/.."

OUT=build/regression-rc-field-assert
rm -rf "$OUT"
mkdir -p "$OUT"

CC="${JYT_LLVM_CC:-${CLANG:-cc}}"
TLS_CFLAGS="$(./bin/subcmds/jayotee-openssl-flags cflags 2>/dev/null || true)"
TLS_LIBS="$(./bin/subcmds/jayotee-openssl-flags libs 2>/dev/null || true)"
case "$(uname -s)" in
  Linux) LOADER_LIBS="-ldl" ;;
  *)     LOADER_LIBS="" ;;
esac
PROBE=test/fixtures/native/rc_field_probe.c
RUNTIME=runtime/jyt_rt_containers.c

fail_step() {
  echo "regression_rc_field_assert: FAILED at $1" >&2
  exit 1
}

# Hash the OBJECT, never the executable: a Mach-O LC_UUID changes on every link, so an executable hash cannot prove a source change took effect.
build_variant() { # $1=name $2=runtime-source
  _n="$1"; _src="$2"
  case "$_src" in
    /*) _inc_src="$_src" ;;
    *)  _inc_src="$PWD/$_src" ;;
  esac
  sed "s|\"jyt_rt_containers.c\"|\"$_inc_src\"|" runtime/jyt_runtime_bundle.c > "$OUT/$_n-bundle.c"
  $CC -O1 -g -Wall -Wextra -Werror -std=c11 -DHEY_RUNTIME_TEST_HOOKS=1 -pthread -Iruntime $TLS_CFLAGS \
    -DHEY_VERSION='"rcprobe"' -c "$OUT/$_n-bundle.c" -o "$OUT/$_n-runtime.o" \
    > "$OUT/$_n-build.log" 2>&1 || { tail -30 "$OUT/$_n-build.log" >&2; return 1; }
  $CC -O1 -g -Wall -Wextra -Werror -std=c11 -DHEY_RUNTIME_TEST_HOOKS=1 -pthread -Iruntime $TLS_CFLAGS \
    -DHEY_VERSION='"rcprobe"' "$PROBE" "$OUT/$_n-runtime.o" $TLS_LIBS $LOADER_LIBS \
    -o "$OUT/$_n" >> "$OUT/$_n-build.log" 2>&1 || { tail -30 "$OUT/$_n-build.log" >&2; return 1; }
  return 0
}

obj_hash() { shasum -a 256 "$OUT/$1-runtime.o" 2>/dev/null | awk '{print $1}'; }

echo "== step 0: the field, the chokepoints and the size tripwire are in the source =="
# These greps only buy a NAMED failure; each is corroborated by an actual run below.
for needle in \
  'uint32_t refs;' \
  'size_t refs;' \
  '_Static_assert(sizeof(JytJsonObject) == 40' \
  '_Static_assert(sizeof(JytJsonArray) == 32' \
  'JYT_RC_ASSERT_LIVE' \
  'JYT_RC_ASSERT_SOLE' \
  'jyt_rc_assert_acyclic' \
  'jyt_rc_assert_enabled'
do
  grep -qF "$needle" runtime/jyt_runtime_internal.h runtime/jyt_rt_internal.h runtime/jyt_rt_alloc.c "$RUNTIME" \
    || fail_step "step 0 (modular runtime headers/containers no longer contain: $needle)"
done
# The six chokepoint count is derived from the source below, never hand-maintained.
chokepoints=0
grep -q 'object->refs = 1;' "$RUNTIME" && chokepoints=$((chokepoints+1))   # object new
grep -q 'array->refs = 1;'  "$RUNTIME" && chokepoints=$((chokepoints+1))   # array  new
grep -q 'JYT_RC_ASSERT_LIVE("json_object", "jyt_json_object_clone (source)"' "$RUNTIME" && chokepoints=$((chokepoints+1))
grep -q 'JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_clone (source)"'   "$RUNTIME" && chokepoints=$((chokepoints+1))
grep -q 'JYT_RC_ASSERT_LIVE("json_object", "jyt_json_object_release"' "$RUNTIME" && chokepoints=$((chokepoints+1))
grep -q 'JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_release"'   "$RUNTIME" && chokepoints=$((chokepoints+1))
echo "  chokepoints carrying maintenance: $chokepoints of 6"
[ "$chokepoints" -eq 6 ] \
  || fail_step "step 0 (only $chokepoints of the 6 refcount chokepoints still carry their maintenance -- a new/clone/release site was refactored away from the field)"
# The acyclicity trip-wire must sit at BOTH in-place store sites, so stage (b) inherits a live assert rather than a TODO.
for site in jyt_json_object_set_take jyt_json_array_append_take; do
  grep -q "jyt_rc_assert_acyclic(.*\"$site\")" "$RUNTIME" \
    || fail_step "step 0 (the O(1) acyclicity assert is gone from $site)"
done
echo "  acyclicity assert present at both in-place store sites"

echo "== step 1: the CLEAN runtime is quiet, flag on and flag off =="
build_variant clean "$RUNTIME" || fail_step "step 1 (clean build)"
CLEAN_HASH=$(obj_hash clean)
echo "  clean runtime object sha256=$CLEAN_HASH"
"$OUT/clean" > "$OUT/clean-off.log" 2>&1 \
  || { cat "$OUT/clean-off.log" >&2; fail_step "step 1 (clean probe failed with JYT_RC_ASSERT unset)"; }
JYT_RC_ASSERT=1 "$OUT/clean" > "$OUT/clean-on.log" 2>&1 \
  || { cat "$OUT/clean-on.log" >&2; fail_step "step 1 (clean probe ABORTED under JYT_RC_ASSERT=1 -- the refcount bookkeeping is inconsistent)"; }
grep -q 'rc_assert_clean=yes' "$OUT/clean-on.log" \
  || fail_step "step 1 (clean probe did not run to completion under JYT_RC_ASSERT=1)"
# Both runs must print the same bytes: the assert may not change program output.
cmp -s "$OUT/clean-off.log" "$OUT/clean-on.log" \
  || fail_step "step 1 (JYT_RC_ASSERT changed the program's OUTPUT -- it is not assert-only)"
echo "  clean: identical output flag-on and flag-off, no fire"

echo "== step 2: the assert is compiled into the binary and named there =="
# The assert is compiled in unconditionally on purpose: a build-mode check rots silently.
grep -q 'JYT_RC_ASSERT' "$OUT/clean" \
  || fail_step "step 2 (the linked binary does not contain the env-var name: this build predates the assert)"
echo "  JYT_RC_ASSERT present in the linked binary; default-off exercised by step 1"

# Each watched red must check the object hash MOVED before trusting the abort: a stale build reusing the clean object is both a false red and a false green.
watched_red() { # $1=name $2=sed-expr $3=expected-substring $4=human description [$5=corrupting]
  _n="$1"; _sed="$2"; _needle="$3"; _desc="$4"; _corrupting="${5:-}"
  echo "== watched red [$_n]: $_desc =="
  sed "$_sed" "$RUNTIME" > "$OUT/$_n-runtime.c"
  cmp -s "$RUNTIME" "$OUT/$_n-runtime.c" \
    && fail_step "watched red [$_n] (the falsification patch did not apply -- the source shape moved; fix the patch, never delete the red)"
  build_variant "$_n" "$OUT/$_n-runtime.c" \
    || fail_step "watched red [$_n] (falsified build failed to compile)"
  _hash=$(obj_hash "$_n")
  [ "$_hash" != "$CLEAN_HASH" ] \
    || fail_step "watched red [$_n] (the falsified runtime object hashes IDENTICAL to the clean one: the build is stale and this red would be a lie)"
  echo "  falsified runtime object sha256=$_hash (differs from clean)"
  # (a) with the flag ON it must abort, loudly, naming the site.
  if JYT_RC_ASSERT=1 "$OUT/$_n" > "$OUT/$_n-on.log" 2>&1; then
    cat "$OUT/$_n-on.log" >&2
    fail_step "watched red [$_n] (the falsified runtime exited ZERO under JYT_RC_ASSERT=1: the assert does not assert)"
  fi
  grep -q 'JYT_RC_ASSERT violation' "$OUT/$_n-on.log" \
    || { cat "$OUT/$_n-on.log" >&2; fail_step "watched red [$_n] (nonzero exit, but no JYT_RC_ASSERT violation was printed: it died of something else)"; }
  grep -q "$_needle" "$OUT/$_n-on.log" \
    || { cat "$OUT/$_n-on.log" >&2; fail_step "watched red [$_n] (fired, but did not name the expected site '$_needle')"; }
  echo "  RED as required: $(grep -m1 'JYT_RC_ASSERT violation' "$OUT/$_n-on.log")"
  # (b) the SAME broken binary with the flag unset must be silent, or the gate leaks into production runs.
  # A corrupting patch (a forged count) may crash the unchecked run on its own, so there the control is
  # that no assert fired, not that the run survived.
  if [ -n "$_corrupting" ]; then
    "$OUT/$_n" > "$OUT/$_n-off.log" 2>&1
    ! grep -q "JYT_RC_ASSERT violation" "$OUT/$_n-off.log" \
      || { cat "$OUT/$_n-off.log" >&2; fail_step "watched red [$_n] (the assert fired with JYT_RC_ASSERT UNSET: the flag gate LEAKS)"; }
  else
    "$OUT/$_n" > "$OUT/$_n-off.log" 2>&1 \
      || { cat "$OUT/$_n-off.log" >&2; fail_step "watched red [$_n] (the falsified runtime aborted with JYT_RC_ASSERT UNSET: the flag gate LEAKS)"; }
  fi
  echo "  GREEN with the flag unset: the gate does not leak"
}

# 1. If `new` stops initialising the field, every later touch reads a dead header.
watched_red array_new_mints_zero \
  's/  array->refs = 1; \/\* I5 (a): CHOKEPOINT 4\/6/  array->refs = 0; \/* I5 (a): CHOKEPOINT 4\/6/' \
  'json_array' \
  'array allocation mints refs=0, so every later touch sees a dead header' corrupting

# 2. Nothing in the runtime self-stores today, so the acyclicity assert must be watched firing on an INJECTED one or it is an untested branch.
watched_red acyclic_self_store \
  's/  jyt_rc_assert_acyclic(object, value, "jyt_json_object_set_take");/  jyt_rc_assert_acyclic(object, jyt_json_value_take(object), "jyt_json_object_set_take");/' \
  'acyclicity' \
  'a store presents the receiver as its own child (self-embedding)'

echo
echo "rc field assert ok"
echo "  6 chokepoints maintained; 2 size tripwires; acyclicity assert at 2 in-place store sites"
echo "  clean runtime: quiet under JYT_RC_ASSERT=1, byte-identical output flag-on/flag-off"
echo "  2 watched reds, each with a MOVED object hash, a loud abort, and a silent flag-off run"
exit 0
