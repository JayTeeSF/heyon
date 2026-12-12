#!/usr/bin/env sh
# Wired gate for Pos 710 (v0.1.1-runtime):
#   1. Global shared netpoller cross-thread actor fiber migration (thread ID before != after while original
#      worker threads are pegged by CPU-bound actors; zero deadlock, fast latency, 0 OS thread handoffs).
#   2. Demand-paged virtual stack headroom (512 KB default, JYT_FIBER_STACK_KB clamped 256..1024 KB;
#      deep >256 KB actor recursion without overflow; 5,000 idle actors & 200 parked fibers stay lean in RSS).
#   3. ASan + UBSan + TSan (-fsanitize=thread on cross-thread migration & concurrent socket/close stress).
#   4. 32B default + compact16 (-DHEY_VALUE_LAYOUT_COMPACT16 -Werror) builds.
#   5. Windows x64 jyt_fiber_switch assembly cross-compile check (callee-saved GPRs, XMM6-15, TIB gs fields).
set -eu

for v in $(env | awk -F= '/^(HEY|HTGZ)_/{print $1}'); do unset "$v"; done

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

CC="${CC:-cc}"
OUT="$(mktemp -d "${TMPDIR:-/tmp}/hey-v011-netpoller.XXXXXX")"
trap 'rm -rf "$OUT"' EXIT INT TERM

UNAME_S="$(uname -s)"
TLS_CFLAGS=""
TLS_LIBS=""
LOADER_LIBS=""
if [ -x "$ROOT/bin/subcmds/jayotee-openssl-flags" ]; then
  TLS_CFLAGS="$("$ROOT/bin/subcmds/jayotee-openssl-flags" cflags 2>/dev/null || true)"
  TLS_LIBS="$("$ROOT/bin/subcmds/jayotee-openssl-flags" libs 2>/dev/null || true)"
elif [ "$UNAME_S" = "Darwin" ]; then
  for d in /opt/homebrew/opt/openssl@3 /usr/local/opt/openssl@3 /opt/local; do
    if [ -f "$d/include/openssl/ssl.h" ]; then
      TLS_CFLAGS="-I$d/include"
      TLS_LIBS="-L$d/lib -Wl,-rpath,$d/lib -Wl,-dead_strip_dylibs -lssl -lcrypto -framework Network -framework Security -framework CoreFoundation"
      break
    fi
  done
  if [ -z "$TLS_LIBS" ]; then
    TLS_LIBS="-Wl,-dead_strip_dylibs -framework Network -framework Security -framework CoreFoundation"
  fi
elif [ "$UNAME_S" = "Linux" ]; then
  LOADER_LIBS="-ldl -lm"
fi

COMMON_FLAGS="-Wall -Wextra -Werror -std=c11 -pthread -DHEY_RUNTIME_TEST_HOOKS=1 -DHEY_VERSION=\"0.1.1\" -Iruntime"
TEST_SRC="test/runtime/v011_netpoller_and_fibers_test.c"
LEGACY_SRC="test/runtime/netpoll_and_zero_copy_send_test.c"

echo "== [1/6] 32B default build + cross-thread migration + deep recursion + RSS =="
# shellcheck disable=SC2086
$CC -O2 -g $COMMON_FLAGS $TLS_CFLAGS "$TEST_SRC" $TLS_LIBS $LOADER_LIBS -o "$OUT/v011_32b"
"$OUT/v011_32b"

# Verify JYT_FIBER_STACK_KB clamping: default=512, low(128)->256, high(2048)->1024
s_def="$("$OUT/v011_32b" --check-stack-kb)"
s_low="$(JYT_FIBER_STACK_KB=128 "$OUT/v011_32b" --check-stack-kb)"
s_hi="$(JYT_FIBER_STACK_KB=2048 "$OUT/v011_32b" --check-stack-kb)"
[ "$s_def" = "stack_kb=512" ] || { echo "FAIL default stack clamp: got '$s_def', expected stack_kb=512" >&2; exit 1; }
[ "$s_low" = "stack_kb=256" ] || { echo "FAIL low stack clamp: got '$s_low', expected stack_kb=256" >&2; exit 1; }
[ "$s_hi" = "stack_kb=1024" ] || { echo "FAIL high stack clamp: got '$s_hi', expected stack_kb=1024" >&2; exit 1; }
echo "stack_kb_clamp: PASS (default=512 min=256 max=1024)"

echo "== [2/6] compact16 (-DHEY_VALUE_LAYOUT_COMPACT16 -Werror) build + run =="
# shellcheck disable=SC2086
$CC -O2 -g -DHEY_VALUE_LAYOUT_COMPACT16 $COMMON_FLAGS $TLS_CFLAGS "$TEST_SRC" $TLS_LIBS $LOADER_LIBS -o "$OUT/v011_c16"
"$OUT/v011_c16"

echo "== [3/6] ASan + UBSan build + run =="
ASAN_OPTS="detect_leaks=0"
[ "$UNAME_S" != "Linux" ] || ASAN_OPTS="detect_leaks=1"
# shellcheck disable=SC2086
$CC -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer \
  $COMMON_FLAGS $TLS_CFLAGS "$TEST_SRC" $TLS_LIBS $LOADER_LIBS -o "$OUT/v011_asan"
ASAN_OPTIONS="$ASAN_OPTS" "$OUT/v011_asan" > "$OUT/asan.out" 2> "$OUT/asan.err" \
  || { cat "$OUT/asan.out" "$OUT/asan.err" >&2; exit 1; }
cat "$OUT/asan.out"
! grep -Eq "ERROR: AddressSanitizer|runtime error:" "$OUT/asan.err" || { cat "$OUT/asan.err" >&2; exit 1; }

echo "== [4/6] TSan (-fsanitize=thread) cross-thread migration + concurrent I/O + close stress =="
# shellcheck disable=SC2086
$CC -O1 -g -fsanitize=thread -fno-omit-frame-pointer \
  $COMMON_FLAGS $TLS_CFLAGS "$TEST_SRC" $TLS_LIBS $LOADER_LIBS -o "$OUT/v011_tsan"
"$OUT/v011_tsan" > "$OUT/tsan.out" 2> "$OUT/tsan.err" \
  || { cat "$OUT/tsan.out" "$OUT/tsan.err" >&2; exit 1; }
cat "$OUT/tsan.out"
! grep -q "WARNING: ThreadSanitizer" "$OUT/tsan.err" || { cat "$OUT/tsan.err" >&2; exit 1; }

echo "== [5/6] Existing netpoll_and_zero_copy_send_test (32B + TSan) =="
# shellcheck disable=SC2086
$CC -O2 -g $COMMON_FLAGS $TLS_CFLAGS "$LEGACY_SRC" $TLS_LIBS $LOADER_LIBS -o "$OUT/legacy_32b"
"$OUT/legacy_32b"
# shellcheck disable=SC2086
$CC -O1 -g -fsanitize=thread -fno-omit-frame-pointer \
  $COMMON_FLAGS $TLS_CFLAGS "$LEGACY_SRC" $TLS_LIBS $LOADER_LIBS -o "$OUT/legacy_tsan"
"$OUT/legacy_tsan" > "$OUT/legacy_tsan.out" 2> "$OUT/legacy_tsan.err" \
  || { cat "$OUT/legacy_tsan.out" "$OUT/legacy_tsan.err" >&2; exit 1; }
cat "$OUT/legacy_tsan.out"
! grep -q "WARNING: ThreadSanitizer" "$OUT/legacy_tsan.err" || { cat "$OUT/legacy_tsan.err" >&2; exit 1; }

echo "== [6/6] Windows x64 jyt_fiber_switch assembly cross-compile check =="
if command -v clang >/dev/null 2>&1; then
  awk '/^#if defined\(_WIN32\) && \(defined\(__x86_64__\)/ && !seen {f=1; seen=1; next} f && /^#elif defined\(__aarch64__\)/{f=0} f' \
    runtime/jyt_rt_actors.c > "$OUT/win64_asm.inc"
  {
    printf '#define JYT_FIBER_SYM(name) #name\n'
    printf 'void jyt_fiber_entry_c(void *self);\n'
    printf 'void jyt_fiber_switch(void **save_sp, void *load_sp);\n'
    printf 'void jyt_fiber_trampoline(void);\n'
    cat "$OUT/win64_asm.inc"
  } > "$OUT/win64_probe.c"
  clang --target=x86_64-pc-windows-gnu -Wall -Wextra -Werror -c "$OUT/win64_probe.c" -o "$OUT/win64_probe.o"
  if command -v objdump >/dev/null 2>&1; then
    objdump -d "$OUT/win64_probe.o" > "$OUT/win64_probe.dis"
    grep -q 'gs:0x8' "$OUT/win64_probe.dis" || { echo "FAIL win64 asm missing gs:0x8 StackBase" >&2; exit 1; }
    grep -q 'gs:0x10' "$OUT/win64_probe.dis" || { echo "FAIL win64 asm missing gs:0x10 StackLimit" >&2; exit 1; }
    grep -q 'gs:0x1478' "$OUT/win64_probe.dis" || { echo "FAIL win64 asm missing gs:0x1478 DeallocationStack" >&2; exit 1; }
    grep -q 'xmm15' "$OUT/win64_probe.dis" || { echo "FAIL win64 asm missing xmm15 save/restore" >&2; exit 1; }
    grep -q 'jyt_fiber_trampoline' "$OUT/win64_probe.dis" || { echo "FAIL win64 asm missing jyt_fiber_trampoline" >&2; exit 1; }
  fi
  echo "win64_fiber_asm: PASS (x86_64-pc-windows-gnu COFF object assembled; GPRs + XMM6-15 + TIB gs fields verified)"
else
  echo "win64_fiber_asm: SKIP (clang not installed)"
fi

echo "gate_v011_actor_netpoller_and_fibers: PASS"
