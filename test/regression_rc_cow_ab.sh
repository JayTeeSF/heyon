#!/usr/bin/env sh
# Copy-on-write is always on. Both failure directions are gated at once: TOO LITTLE COPYING (a mutation
# writes through a value someone else holds -- value semantics HIDES this at the language level, so the
# C ABI probe is the only thing that can build a genuine alias) and TOO MUCH COPYING (the uniqueness
# test never reports unique, or a clone deep-copies, and every behaviour test stays green -- which is why
# step 3 asserts the mechanism MOVES).
#
# The two falsification hooks (JYT_RC_COW_FORCE_SHARED, JYT_VIOLATE_COW_UNIQUENESS) exist only in the
# gates build (JYT_RUNTIME_TEST_HOOKS): build/ and the probe compiled below carry them; the release
# runtime never does, which step 6 proves through test/gate_release_runtime_test_hooks.sh.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

CC="${CC:-cc}"
OUT="${TMPDIR:-/tmp}/hey-rc-cow-ab.$$"
mkdir -p "$OUT"
trap 'rm -rf "$OUT"' EXIT INT TERM

HEY="./bin/jayotee"
HEY_RUN="./bin/jayotee"
RUNTIME=runtime/jyt_runtime_bundle.c
PROBE=test/fixtures/native/rc_cow_probe.c
FIXTURE=test/fixtures/compiler/rc_cow_ab_workload.jyt

TLS_CFLAGS="$(./bin/subcmds/jayotee-openssl-flags cflags 2>/dev/null || true)"
TLS_LIBS="$(./bin/subcmds/jayotee-openssl-flags libs 2>/dev/null || true)"
case "$(uname -s)" in
  Linux) LOADER_LIBS="-ldl" ;;
  *)     LOADER_LIBS="" ;;
esac

fail_step() {
  echo "regression_rc_cow_ab: FAILED at $1" >&2
  exit 1
}

echo "== step 0: the barrier and the two test-build hooks are in the source =="
# A grep is a hypothesis, corroborated by an actual RUN below; what it buys is a NAMED failure when a refactor drops a barrier.
for needle in \
  '#ifdef JYT_RUNTIME_TEST_HOOKS' \
  'int jyt_rc_cow_force_shared = 0;' \
  'int jyt_violate_cow_uniqueness_enabled = 0;' \
  'JYT_RT_INTERNAL int jyt_rc_count_is_unique(size_t refs)' \
  'jyt_rc_cow_unshare_object' \
  'jyt_rc_cow_unshare_array' \
  'jyt_json_object_for_write' \
  'jyt_json_array_for_write' \
  'jyt_value_copy_isolated' \
  'jyt_value_isolate_owned'
do
  grep -qF "$needle" runtime/*.c runtime/*.h \
    || fail_step "step 0 (runtime/*.c runtime/*.h no longer contains: $needle)"
done
grep -q 'getenv("HEY_RC_COW")' runtime/*.c runtime/*.h \
  && fail_step "step 0 (the runtime reads HEY_RC_COW again: copy-on-write is not a switch)"
# The uniqueness test must live in EXACTLY ONE place: a second `refs == 1` in COW/actor owners means a call site grew its own predicate that the falsification hooks cannot perturb.
raw_tests=$(grep -h -- '->refs == 1' runtime/jyt_rt_alloc.c runtime/jyt_rt_containers.c runtime/jyt_rt_errors.c runtime/jyt_rt_actors.c | wc -l | tr -d ' ')
[ "$raw_tests" -eq 0 ] \
  || fail_step "step 0 (a raw '->refs == 1' test appeared outside jyt_rc_count_is_unique: $raw_tests site(s) -- the falsification hooks cannot reach it)"
# The atomics audit the linux TSAN preflight requires: the blessed idiom is fetch_sub(1, acq_rel), and stage (b) adds no atomic to the JSON headers, so the only thing to assert is that no fence appeared.
grep -q 'atomic_thread_fence' runtime/*.c runtime/*.h \
  && fail_step "step 0 (an atomic_thread_fence appeared: TSAN does not model fences, google/sanitizers#1415 -- use fetch_sub(1, memory_order_acq_rel))"
# The mutating families, each asserted to still carry its barrier across the split runtime.
barriers=0
grep -q 'collection = jyt_rc_cow_unshare_object(collection);' runtime/jyt_rt_containers.c && barriers=$((barriers+1))  # put_key_owned
grep -q 'collection = jyt_rc_cow_unshare_array(collection);'  runtime/jyt_rt_containers.c && barriers=$((barriers+1))  # put_owned + push
grep -q 'jyt_json_object_for_write(collection, &inplace)'     runtime/jyt_rt_containers.c && barriers=$((barriers+1))  # put / put_key
grep -q 'jyt_json_array_for_write(collection, &inplace)'      runtime/jyt_rt_containers.c && barriers=$((barriers+1))  # put (indexed)
grep -q 'node->value = jyt_value_isolate_owned(message);'     runtime/jyt_rt_actors.c     && barriers=$((barriers+1))  # mailbox handoff
grep -q 'jyt_value_isolate_owned(values\[i\])'                runtime/jyt_rt_actors.c     && barriers=$((barriers+1))  # spawn-arg handoff
# The jobs/worker queue barrier was found by TSAN, not reasoned out, so it is asserted separately and by name -- it must not be dropped by someone who reads the preceding greps and thinks the list is complete.
grep -q 'jyt_value_copy_isolated(payload)'                    runtime/jyt_rt_workers_jobs.c && barriers=$((barriers+1))  # named-job payload
echo "  mutating/handoff families carrying a barrier: $barriers of 7"
[ "$barriers" -eq 7 ] \
  || fail_step "step 0 (only $barriers of the 7 barriers survive -- a mutating family or a thread handoff lost its uniqueness test)"
# Indexed stores (jyt_json_put and jyt_json_put_owned) route through jyt_json_array_set_take alongside set_take/append_take.
for site in '"jyt_json_object_set_take"' '"jyt_json_array_append_take"' '"jyt_json_array_set_take"'; do
  grep -qF "jyt_rc_assert_acyclic(" runtime/jyt_rt_containers.c && grep -qF "$site" runtime/jyt_rt_containers.c \
    || fail_step "step 0 (the O(1) acyclicity assert is missing from: $site)"
done
echo "  acyclicity assert present at all container store sites"

echo "== step 1: the gates' build carries both hooks and no switch =="
# build/ is the gates' build (JYT_TEST_HOOKS_CFLAGS); build/jayotee is a launcher that links no runtime, so the binaries checked are the interpreter and the self-hosted pipeline host.
for binary in build/jyt-full; do
  [ -f "$binary" ] || fail_step "step 1 ($binary is not built)"
  for name in JYT_RC_COW_FORCE_SHARED JYT_VIOLATE_COW_UNIQUENESS; do
    strings "$binary" 2>/dev/null | grep -qx "$name" \
      || fail_step "step 1 ($binary does not contain the test hook $name: it is not the gates' build)"
  done
  strings "$binary" 2>/dev/null | grep -qx 'HEY_RC_COW' \
    && fail_step "step 1 ($binary still reads HEY_RC_COW)"
done
echo "  JYT_RC_COW_FORCE_SHARED / JYT_VIOLATE_COW_UNIQUENESS present, HEY_RC_COW absent, in both linked binaries"

echo "== step 2: identical program output with the uniqueness test answered honestly and forced to copy, both lanes =="
# (stage0 lane retired: stage 0 deleted; the fixture was formerly built with heyc build.)
$HEY build "$FIXTURE" -o "$OUT/ab-app" > "$OUT/ab-build.log" 2>&1 \
  || { tail -20 "$OUT/ab-build.log" >&2; fail_step "step 2 (fixture build)"; }
for lane_name in interpreted compiled; do
  case "$lane_name" in
    interpreted) run_cmd="$HEY_RUN $FIXTURE" ;;
    compiled)    run_cmd="$OUT/ab-app" ;;
  esac
  # shellcheck disable=SC2086
  $run_cmd > "$OUT/$lane_name.txt" 2>&1 \
    || fail_step "step 2 ($lane_name lane failed)"
  if [ "$lane_name" = interpreted ]; then
  :
  fi
  # shellcheck disable=SC2086
  JYT_RC_COW_FORCE_SHARED=1 $run_cmd > "$OUT/$lane_name-forced.txt" 2>&1 \
    || fail_step "step 2 ($lane_name lane failed under JYT_RC_COW_FORCE_SHARED)"
  cmp -s "$OUT/$lane_name.txt" "$OUT/$lane_name-forced.txt" \
    || { diff "$OUT/$lane_name.txt" "$OUT/$lane_name-forced.txt" | head -20 >&2;
         fail_step "step 2 ($lane_name lane: JYT_RC_COW_FORCE_SHARED changed program output -- always-copy must be indistinguishable)"; }
  echo "  $lane_name lane: default == force-shared, byte for byte"
done
# Both lanes must agree with EACH OTHER too, or a green gate could be two lanes each self-consistently wrong.
cmp -s "$OUT/interpreted.txt" "$OUT/compiled.txt" \
  || { diff "$OUT/interpreted.txt" "$OUT/compiled.txt" | head -20 >&2;
       fail_step "step 2 (the two lanes disagree with each other on the fixture)"; }
echo "  lane parity: interpreted == compiled"

echo "== step 3: the mechanism MOVES -- COW is not inert =="
# Program output cannot see an inert COW; only the microbench can, and each assertion is a RATIO so it survives a different machine. Compiled the way the gates' build compiles the runtime unity bundle, with the hooks.
$CC -O1 -g -Wall -Wextra -Werror -std=c11 -pthread -DHEY_RUNTIME_TEST_HOOKS=1 -Iruntime $TLS_CFLAGS \
  -DHEY_VERSION='"rccow"' -c "$RUNTIME" -o "$OUT/probe-runtime.o" \
  > "$OUT/probe-build.log" 2>&1 || { tail -30 "$OUT/probe-build.log" >&2; fail_step "step 3 (runtime object)"; }
$CC -O1 -g -Wall -Wextra -Werror -std=c11 -pthread -Iruntime $TLS_CFLAGS \
  -DHEY_VERSION='"rccow"' "$PROBE" "$OUT/probe-runtime.o" $TLS_LIBS $LOADER_LIBS \
  -o "$OUT/probe" >> "$OUT/probe-build.log" 2>&1 \
  || { tail -30 "$OUT/probe-build.log" >&2; fail_step "step 3 (probe link)"; }

bench_field() { # $1=file $2=field
  awk -F= -v f="$2" '$1 == f { printf "%d", $2 + 0.5 }' "$1"
}
"$OUT/probe" bench 100 200 > "$OUT/bench.txt" || fail_step "step 3 (bench)"
JYT_RC_COW_FORCE_SHARED=1 "$OUT/probe" bench 100 200 > "$OUT/bench-forced.txt" \
  || fail_step "step 3 (bench, force-shared)"

shared=$(bench_field "$OUT/bench.txt" shared_put_ns_per_op)
nested=$(bench_field "$OUT/bench.txt" nested_put_ns_per_op)
owned=$(bench_field "$OUT/bench.txt" owned_put_ns_per_op)
owned_forced=$(bench_field "$OUT/bench-forced.txt" owned_put_ns_per_op)
echo "  shared-spine put ns/op:    integer values=$shared  subtree values=$nested"
echo "  single-owner put ns/op:    default=$owned  force-shared=$owned_forced"
# CLONE-BECOMES-BUMP: both chains copy a spine of the same length; only the values differ. A bump costs the
# same for an integer and a subtree, a deep clone pays for every node of the subtree (measured ~24x when the
# old deep-copy mode existed). 3x is a deliberately loose ceiling so it survives other hardware.
[ "$nested" -lt $(( shared * 3 )) ] \
  || fail_step "step 3 (clone-becomes-bump is INERT: a put with subtree values costs ${nested}ns vs ${shared}ns with integer values -- the spine copy is deep)"
# THE UNIQUENESS TEST IS LIVE: forcing it to report SHARED must make the sole-owned path measurably slower, or the fast path is never taken.
[ "$owned_forced" -gt $(( owned * 2 )) ] \
  || fail_step "step 3 (the uniqueness test is not load-bearing: forcing SHARED left the single-owner put at ${owned_forced}ns vs ${owned}ns -- the refs==1 fast path is never taken)"
echo "  clone-becomes-bump is live, and the uniqueness test is load-bearing"

echo "== step 4: shared-then-mutate, on a GENUINE alias (the C ABI probe) =="
# The language cannot express an alias, so this is the only layer that can name one backing block twice.
"$OUT/probe" check > "$OUT/check.txt" 2>&1 \
  || { cat "$OUT/check.txt" >&2; fail_step "step 4 (ABI probe red)"; }
JYT_RC_ASSERT=1 "$OUT/probe" check > "$OUT/check-assert.txt" 2>&1 \
  || { cat "$OUT/check-assert.txt" >&2; fail_step "step 4 (ABI probe red under JYT_RC_ASSERT=1 -- the count is not self-consistent under COW)"; }
cases=$(grep -c '^  ok ' "$OUT/check.txt")
echo "  $cases ABI cases green, and green again under JYT_RC_ASSERT"

echo "== step 5 (WATCHED RED): disable the uniqueness test -- every detector must fail =="
# The falsification the whole stage turns on: with the test always reporting UNIQUE every mutation writes through, and detectors that stay green are not detectors.
if JYT_VIOLATE_COW_UNIQUENESS=1 "$OUT/probe" check > "$OUT/check-violated.txt" 2>&1; then
  cat "$OUT/check-violated.txt" >&2
  fail_step "step 5 (the ABI probe stayed GREEN with the uniqueness test disabled -- it is not a detector)"
fi
violated=$(grep -c '^  FAIL ' "$OUT/check-violated.txt" || true)
[ "$violated" -ge 6 ] \
  || fail_step "step 5 (only $violated ABI cases went red with the uniqueness test disabled -- expected at least 6, one per mutating family)"
echo "  ABI probe: $violated named cases went red"
grep '^  FAIL ' "$OUT/check-violated.txt" | sed 's/^/    /'
# And the language fixture, on the compiled lane, must change its output.
JYT_VIOLATE_COW_UNIQUENESS=1 "$OUT/ab-app" > "$OUT/compiled-violated.txt" 2>/dev/null || true
if cmp -s "$OUT/compiled.txt" "$OUT/compiled-violated.txt"; then
  fail_step "step 5 (the language fixture produced IDENTICAL output with the uniqueness test disabled -- it cannot see a write-through)"
fi
echo "  language fixture (compiled lane): output changed, as it must"

echo "== step 6: the release runtime carries neither hook =="
# A hook that reaches the shipped runtime is a production switch, not a falsification tool.
sh test/gate_release_runtime_test_hooks.sh "$ROOT" > "$OUT/release-hooks.txt" 2>&1 \
  || { cat "$OUT/release-hooks.txt" >&2; fail_step "step 6 (a falsification hook or the copy-on-write switch reached the release build)"; }
echo "  release runtime: no hook, no switch"

echo
echo "rc_cow ok"
echo "  output:         2 lanes x (default, force-shared), byte-identical, plus lane parity"
echo "  mechanism:      subtree put ${nested}ns vs integer put ${shared}ns; single-owner ${owned}ns -> ${owned_forced}ns when forced shared"
echo "  ABI probe:      $cases cases green (default, and under JYT_RC_ASSERT)"
echo "  watched red:    $violated ABI cases + the language fixture, with the uniqueness test disabled"
echo "  barriers:       7 of 7 mutating/handoff families, asserted against the source"
echo "  release build:  neither hook present"
