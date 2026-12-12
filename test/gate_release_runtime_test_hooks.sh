#!/usr/bin/env sh
# The shipped runtime carries no copy-on-write switch and no falsification hook; the gates' build does.
#
# Copy-on-write is always on, so HEY_RC_COW is read by no build at all. The falsification hooks
# (JYT_RC_COW_FORCE_SHARED, JYT_VIOLATE_COW_UNIQUENESS) and the write-decision counters they move
# (json_write_inplace, json_write_cow_copy) exist only under JYT_RUNTIME_TEST_HOOKS, which the release
# build never defines. This gate compiles runtime/jyt_runtime_bundle.c twice, the way the release build and the
# gates' build do, and reads the strings of each object:
#   release object:    none of the names may appear
#   test-hooks object: the hooks and counters must appear, which proves the release check can see them
# Stage 0 (runtime/heyc.c) and the C interpreter (runtime/hey_interp.c) are deleted.
#
# Usage: test/gate_release_runtime_test_hooks.sh [ROOT]   (ROOT defaults to this checkout)
set -eu
for v in $(env | sed -n 's/^\(HEY_[A-Z0-9_]*\)=.*/\1/p'); do unset "$v"; done
ROOT="${1:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
CC="${CC:-cc}"
WORK="${TMPDIR:-/tmp}/hey-release-test-hooks.$$"
mkdir -p "$WORK"
trap 'rm -rf "$WORK"' EXIT INT TERM
TLS_CFLAGS="$("$ROOT/bin/subcmds/jayotee-openssl-flags" cflags 2>/dev/null || true)"
errors=0

compile() { # <out.o> <source> [define...]
  out="$1"; src="$2"; shift 2
  "$CC" -O3 -DNDEBUG -std=c11 -pthread $TLS_CFLAGS -DHEY_VERSION='"gate"' "$@" \
    -I"$ROOT/runtime" -I"$ROOT/compiler/generated" -c "$src" -o "$out"
}

compile "$WORK/release.o" "$ROOT/runtime/jyt_runtime_bundle.c"
compile "$WORK/test.o" "$ROOT/runtime/jyt_runtime_bundle.c" -DHEY_RUNTIME_TEST_HOOKS=1
strings -a "$WORK/release.o" > "$WORK/release.strings"
strings -a "$WORK/test.o" > "$WORK/test.strings"

# Every test-only name the runtime reads (evidence/docs-2026/HEY-ENV-INVENTORY.md, TEST-ONLY), plus the two counters.
RUNTIME_TEST_ONLY='JYT_RC_COW_FORCE_SHARED JYT_VIOLATE_COW_UNIQUENESS json_write_inplace json_write_cow_copy
  JYT_ALLOC_STATS JYT_CAPABILITY_PROFILE JYT_CGROUP_BASE JYT_CGROUP_SELF_FILE JYT_FALSIFY_BYTES_FROM_INTS JYT_RC_ASSERT
  JYT_RC_STRING_FORCE_COPY JYT_REGION_STATS JYT_SLEEP_FIBERS JYT_STATS JYT_VIOLATE_BOX_ISOLATION JYT_VIOLATE_STRING_BACKING
  JYT_VIOLATE_STRING_RELEASE JYT_VIOLATE_VALUE_SEMANTICS JYT_VIOLATE_ JYT_WEB_TEST_KP_AFTER_MB JYT_WEB_TEST_KP_MB
  JYT_WEB_TEST_KP_TICKS JYT_WEB_TEST_LIMIT_DEDICATED JYT_WEB_TEST_LIMIT_MB JYT_WEB_TEST_RSS_MB'
# Names that are deleted outright: no build may contain them.
DELETED='HEY_RC_COW HEY_RC_STRING HEY_VIOLATE_BOX_RC HEY_SHAPE_EAGER HEY_SHAPE_LOCKED HEY_BUFFER_STDOUT HEY_WEB_CLONE_ROUTES
  HEY_WEB_MULTIPLEX HEY_BACKEND HEY_LLVM_OPT HEY_POOL_ACTORS HEY_THREAD_ACTORS HEY_TREE_SHAKE HEY_TREE_SHAKE_REPORT
  HEY_TEST_PHASE_TIMINGS HEY_COMPILER_NODES_OBJECT HEY_FALSIFY_ARITH_RELEASE HEY_FALSIFY_INLINE_READ
  HEY_FALSIFY_INLINE_STORE HEY_FALSIFY_STMT_RELEASE HEY_FALSIFY_SEED_REUSE HEY_RUN_FAST_DISABLE
  HEY_LLVM_POINTER_MODE HEY_STDLIB_NO_ARCHIVE HEY_FALSIFY_FLOAT_LEXICAL_GATE HEY_FALSIFY_HAS_DISPATCH
  HEY_FALSIFY_INPLACE_ACC HEY_FALSIFY_PUSH_INPLACE HEY_FALSIFY_TAKE_COLL HEY_FALSIFY_TAKE_PUT HEY_FALSIFY_UNBOX
  HEY_FALSIFY_WEB_FACADE HEY_LLVM_DIAGNOSTIC_LIMIT'

# The cgroup reads exist only on Linux, so another platform cannot see them in either object.
case "$(uname -s)" in Linux) PLATFORM_ABSENT='' ;; *) PLATFORM_ABSENT='JYT_CGROUP_BASE JYT_CGROUP_SELF_FILE' ;; esac
for name in $RUNTIME_TEST_ONLY; do
  if grep -q "$name" "$WORK/release.strings"; then
    echo "FAIL: the release runtime object contains $name"; errors=$((errors + 1))
  fi
  case " $PLATFORM_ABSENT " in *" $name "*) continue ;; esac
  if ! grep -q "$name" "$WORK/test.strings"; then
    echo "FAIL: the test-hooks runtime object lacks $name, so the release check above cannot see it"; errors=$((errors + 1))
  fi
done
# Deleted switches are gone from every build: an exact string match, so a longer hook name does not count.
for object in release test; do
  for name in $DELETED; do
    if grep -qx "$name" "$WORK/$object.strings"; then
      echo "FAIL: the $object runtime object still reads $name"; errors=$((errors + 1))
    fi
  done
done

# L-CLI-17: JYT_RUN_FULL is compiled into the gates' jyt_run_fast.o only under JYT_RUNTIME_TEST_HOOKS, never release.
compile "$WORK/run_fast_release.o" "$ROOT/runtime/jyt_run_fast.c"
compile "$WORK/run_fast_test.o" "$ROOT/runtime/jyt_run_fast.c" -DHEY_RUNTIME_TEST_HOOKS=1
strings -a "$WORK/run_fast_release.o" > "$WORK/run_fast_release.strings"
strings -a "$WORK/run_fast_test.o" > "$WORK/run_fast_test.strings"
if grep -q "JYT_RUN_FULL" "$WORK/run_fast_release.strings"; then
  echo "FAIL: the release jyt_run_fast object contains JYT_RUN_FULL"; errors=$((errors + 1))
fi
if ! grep -q "JYT_RUN_FULL" "$WORK/run_fast_test.strings"; then
  echo "FAIL: the test-hooks jyt_run_fast object lacks JYT_RUN_FULL"; errors=$((errors + 1))
fi

if [ "$errors" -ne 0 ]; then
  echo "gate_release_runtime_test_hooks: FAILED ($errors)"
  exit 1
fi
echo "gate_release_runtime_test_hooks: ok (release runtime carries no hook; the gates' build carries them)"
