#!/usr/bin/env sh
# Gate: v0.1.1 missing `program ... end` diagnostics, stray top-level executable
# statement diagnostics, slim-SDK CLANG env guard, and macOS OpenSSL dlopen
# fallback for Crypto.argon2id.
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

HEY="$ROOT/bin/jayotee"
if [ ! -x "$ROOT/build/jayotee" ] || [ ! -x "$ROOT/build/jyt-driver" ] || [ ! -x "$ROOT/build/jyt-selfc-pipeline" ]; then
  echo "gate_v011_missing_program_and_sdk_ux: build/jayotee, build/jyt-driver, and build/jyt-selfc-pipeline are required; run make first" >&2
  exit 1
fi

WORK="$(mktemp -d "${TMPDIR:-/tmp}/hey-v011-ux.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

fail() {
  echo "gate_v011_missing_program_and_sdk_ux: FAIL: $*" >&2
  exit 1
}

assert_no_linker_noise() {
  log="$1"
  label="$2"
  if grep -Eqi 'undefined symbol:.*main|ld64\.lld|ld\.lld|linker command failed' "$log"; then
    cat "$log" >&2
    fail "$label leaked raw linker error instead of friendly Hey diagnostic"
  fi
}

# 1. costs.hey-style file (module + top-level let + stray top-level says without program..end)
cat > "$WORK/costs_bad.jyt" <<'HEY'
module Costs
  exposes daily_total
  fn daily_total(r)
    return r * 24
  end
end

let r = 0.2612
says "Daily: #{Costs.daily_total(r)}"
HEY

set +e
"$HEY" "$WORK/costs_bad.jyt" >"$WORK/case1_run.out" 2>"$WORK/case1_run.err"
rc=$?
set -e
[ "$rc" -ne 0 ] || fail "case1 (hey costs_bad.jyt) unexpectedly exited 0"
assert_no_linker_noise "$WORK/case1_run.err" "case1 (hey costs_bad.jyt)"
grep -q "program \.\.\. end" "$WORK/case1_run.err" || {
  cat "$WORK/case1_run.err" >&2
  fail "case1 (hey costs_bad.jyt) missing friendly 'program ... end' hint"
}

set +e
"$HEY" build "$WORK/costs_bad.jyt" -o "$WORK/costs_bad_bin" >"$WORK/case1_build.out" 2>"$WORK/case1_build.err"
rc=$?
set -e
[ "$rc" -ne 0 ] || fail "case1 (hey build costs_bad.jyt) unexpectedly exited 0"
assert_no_linker_noise "$WORK/case1_build.err" "case1 (hey build costs_bad.jyt)"
grep -q "program \.\.\. end" "$WORK/case1_build.err" || {
  cat "$WORK/case1_build.err" >&2
  fail "case1 (hey build costs_bad.jyt) missing friendly 'program ... end' hint"
}

set +e
"$HEY" check "$WORK/costs_bad.jyt" >"$WORK/case1_check.out" 2>"$WORK/case1_check.err"
rc=$?
set -e
[ "$rc" -ne 0 ] || fail "case1 (hey check costs_bad.jyt) unexpectedly exited 0"
grep -q "program \.\.\. end" "$WORK/case1_check.err" || {
  cat "$WORK/case1_check.err" >&2
  fail "case1 (hey check costs_bad.jyt) missing friendly 'program ... end' hint"
}

# 2. Pure library file (module Lib + top-level let constant, NO program..end)
cat > "$WORK/lib_only.jyt" <<'HEY'
let SCALE = 24

module Lib
  exposes daily_total
  fn daily_total(r)
    return r * SCALE
  end
end
HEY

"$HEY" check "$WORK/lib_only.jyt" >"$WORK/case2_check.out" 2>"$WORK/case2_check.err" || {
  cat "$WORK/case2_check.err" >&2
  fail "case2 (hey check lib_only.jyt) failed on valid library module"
}

set +e
"$HEY" "$WORK/lib_only.jyt" >"$WORK/case2_run.out" 2>"$WORK/case2_run.err"
rc=$?
set -e
[ "$rc" -ne 0 ] || fail "case2 (hey lib_only.jyt) unexpectedly exited 0"
assert_no_linker_noise "$WORK/case2_run.err" "case2 (hey lib_only.jyt)"
grep -q "no 'program \.\.\. end' entry block" "$WORK/case2_run.err" || {
  cat "$WORK/case2_run.err" >&2
  fail "case2 (hey lib_only.jyt) missing friendly no 'program ... end' entry block diagnostic"
}

set +e
"$HEY" build "$WORK/lib_only.jyt" -o "$WORK/lib_only_bin" >"$WORK/case2_build.out" 2>"$WORK/case2_build.err"
rc=$?
set -e
[ "$rc" -ne 0 ] || fail "case2 (hey build lib_only.jyt) unexpectedly exited 0"
assert_no_linker_noise "$WORK/case2_build.err" "case2 (hey build lib_only.jyt)"
grep -q "no 'program \.\.\. end' entry block" "$WORK/case2_build.err" || {
  cat "$WORK/case2_build.err" >&2
  fail "case2 (hey build lib_only.jyt) missing friendly no 'program ... end' entry block diagnostic"
}

# 3. Valid costs.jyt WITH program ... end
cat > "$WORK/costs_ok.jyt" <<'HEY'
module Costs
  exposes daily_total, monthly_total
  fn daily_total(r)
    return r * 24
  end
  fn monthly_total(r)
    return r * 24 * 30.5
  end
end

program
  let r = 0.2612
  says "Daily: #{Costs.daily_total(r)}, Monthly: #{Costs.monthly_total(r)}"
end
HEY

run_out="$("$HEY" "$WORK/costs_ok.jyt")"
[ "$run_out" = "Daily: 6.2688, Monthly: 191.1984" ] || fail "case3 (hey costs_ok.jyt) unexpected output: $run_out"

"$HEY" build "$WORK/costs_ok.jyt" -o "$WORK/costs_ok_bin"
built_out="$("$WORK/costs_ok_bin")"
[ "$built_out" = "Daily: 6.2688, Monthly: 191.1984" ] || fail "case3 (hey build costs_ok.jyt) unexpected output: $built_out"

# 4. hey -e "says 'ok'" still passes
eval_out="$("$HEY" -e "says 'ok'")"
[ "$eval_out" = "ok" ] || fail "case4 (hey -e) unexpected output: $eval_out"

# 5. Slim SDK + CLANG env guard (+ Crypto.argon2id without OpenSSL rpath on macOS)
UNAME_S="$(uname -s)"
UNAME_M="$(uname -m)"
HOST_TARGET="linux-x64"
LLD_NAME="ld.lld"
case "$UNAME_S:$UNAME_M" in
  Darwin:arm64|Darwin:aarch64) HOST_TARGET="darwin-arm64"; LLD_NAME="ld64.lld" ;;
  Darwin:x86_64) HOST_TARGET="darwin-x64"; LLD_NAME="ld64.lld" ;;
  Linux:aarch64|Linux:arm64) HOST_TARGET="linux-arm64"; LLD_NAME="ld.lld" ;;
  Linux:x86_64) HOST_TARGET="linux-x64"; LLD_NAME="ld.lld" ;;
esac

SDK="$WORK/slim-sdk"
mkdir -p "$SDK/bin" "$SDK/libexec/hey" "$SDK/lib/hey/targets/$HOST_TARGET"
cp "$ROOT/build/jayotee" "$SDK/bin/jayotee"
cp "$ROOT/build/jyt-driver" "$SDK/libexec/hey/hey-driver"
cp "$ROOT/build/jyt-full" "$SDK/libexec/hey/hey-full"
cp "$ROOT/build/jyt-selfc-pipeline" "$SDK/libexec/hey/hey-selfc-pipeline"
ln -s "$ROOT/stdlib" "$SDK/stdlib"

if [ -f "$ROOT/build/libhey_rt.a" ]; then
  cp "$ROOT/build/libhey_rt.a" "$SDK/lib/hey/targets/$HOST_TARGET/libhey_rt.a"
elif [ -f "$ROOT/build/jyt_runtime.o" ]; then
  ar rcs "$SDK/lib/hey/targets/$HOST_TARGET/libhey_rt.a" "$ROOT/build/jyt_runtime.o"
else
  fail "case5: neither build/libhey_rt.a nor build/jyt_runtime.o exists"
fi

cat > "$SDK/manifest.json" <<JSON
{"schema":"hey-slim-sdk-manifest-v1","target":"$HOST_TARGET","self_contained_sdk":true,"clang_included":false,"zero_external_dependencies":true}
JSON

# Note: intentionally NO $SDK/runtime/jyt_runtime_bundle.c!
CLANG_ENV_CAND=""
for cand in /opt/homebrew/opt/llvm/bin/clang /usr/local/opt/llvm/bin/clang "$(command -v clang 2>/dev/null || true)"; do
  if [ -n "$cand" ] && [ -x "$cand" ]; then
    CLANG_ENV_CAND="$cand"
    break
  fi
done
[ -n "$CLANG_ENV_CAND" ] || fail "case5: no clang binary found for CLANG env guard test"

env -u JYT_ROOT -u JYT_STDLIB_PATH -u JYT_COMPILER_BUILD_DIR -u JYT_PIPELINE_BIN \
  CLANG="$CLANG_ENV_CAND" \
  JYT_CACHE_HOME="$WORK/sdk-cache" \
  JYT_RUNTIME_OBJECT_CACHE_DIR="$WORK/sdk-rt-cache" \
  "$SDK/bin/jayotee" build "$WORK/costs_ok.jyt" -o "$WORK/sdk_costs_bin" >"$WORK/case5.out" 2>"$WORK/case5.err" || {
    cat "$WORK/case5.err" >&2
    fail "case5 (slim SDK + CLANG=$CLANG_ENV_CAND) failed to build with prebuilt runtime archive"
  }
sdk_out="$("$WORK/sdk_costs_bin")"
[ "$sdk_out" = "Daily: 6.2688, Monthly: 191.1984" ] || fail "case5 slim SDK output mismatch: $sdk_out"

# 5b. Full slim-codegen SDK (bundled llc + lld + stubs + prebuilt libhey_rt.a, NO runtime C sources)
# MUST stay on self-contained slim SDK even when CLANG is exported in the user's shell.
LLC_CAND=""
for cand in /opt/homebrew/opt/llvm/bin/llc /usr/local/opt/llvm/bin/llc "$(command -v llc 2>/dev/null || true)"; do
  if [ -n "$cand" ] && [ -x "$cand" ]; then
    LLC_CAND="$cand"
    break
  fi
done
LLD_CAND=""
for cand in /opt/homebrew/opt/lld/bin/lld /opt/homebrew/opt/llvm/bin/lld /usr/local/opt/lld/bin/lld "$(command -v lld 2>/dev/null || true)"; do
  if [ -n "$cand" ] && [ -x "$cand" ]; then
    LLD_CAND="$cand"
    break
  fi
done
if [ -n "$LLC_CAND" ] && [ -n "$LLD_CAND" ]; then
  mkdir -p "$SDK/libexec/hey/codegen/bin"
  ln -s "$LLC_CAND" "$SDK/libexec/hey/codegen/bin/llc"
  ln -s "$LLD_CAND" "$SDK/libexec/hey/codegen/bin/$LLD_NAME"
  "$HEY" "$ROOT/tools/jyt_codegen_stubs.jyt" \
    --target "$HOST_TARGET" \
    --out "$SDK/libexec/hey/codegen/stubs/$HOST_TARGET" \
    --llc "$LLC_CAND" \
    --lld "$SDK/libexec/hey/codegen/bin/$LLD_NAME" >"$WORK/case5b_stubs.out" 2>"$WORK/case5b_stubs.err" || {
      cat "$WORK/case5b_stubs.err" >&2
      fail "case5b: could not stage host clean-room stubs"
    }
  env -u JYT_ROOT -u JYT_STDLIB_PATH -u JYT_COMPILER_BUILD_DIR -u JYT_PIPELINE_BIN \
    CLANG="$CLANG_ENV_CAND" \
    JYT_CACHE_HOME="$WORK/sdk-cache" \
    JYT_RUNTIME_OBJECT_CACHE_DIR="$WORK/sdk-rt-cache" \
    "$SDK/bin/jayotee" build "$WORK/costs_ok.jyt" -o "$WORK/sdk_slim_direct_bin" >"$WORK/case5b.out" 2>"$WORK/case5b.err" || {
      cat "$WORK/case5b.err" >&2
      fail "case5b (slim-codegen SDK + CLANG=$CLANG_ENV_CAND) failed"
    }
  slim_out="$("$WORK/sdk_slim_direct_bin")"
  [ "$slim_out" = "Daily: 6.2688, Monthly: 191.1984" ] || fail "case5b slim-codegen SDK output mismatch: $slim_out"
fi

# 6. macOS OpenSSL dlopen fallback for Crypto.argon2id (built by slim SDK / without OpenSSL rpath)
cat > "$WORK/argon2_probe.jyt" <<'HEY'
import 'stdlib:Crypto'

program
  let salt = Crypto.random_bytes(16)
  if !salt.ok
    fail 'random_bytes failed'
  end
  let r = Crypto.argon2id('password', {salt: salt.value, m: 8192, t: 1, p: 1, length: 32})
  if !r.ok
    fail 'argon2id failed: ' + to_s(r.error)
  end
  says 'argon2id_ok:' + to_s(len(r.value))
end
HEY

if [ "$UNAME_S" = "Darwin" ] && { [ -f /opt/homebrew/opt/openssl@3/lib/libcrypto.3.dylib ] || [ -f /usr/local/opt/openssl@3/lib/libcrypto.3.dylib ]; }; then
  env -u JYT_ROOT -u JYT_STDLIB_PATH -u JYT_COMPILER_BUILD_DIR -u JYT_PIPELINE_BIN \
    CLANG="$CLANG_ENV_CAND" \
    JYT_OPENSSL_PREFIX=none \
    JYT_CACHE_HOME="$WORK/sdk-cache" \
    JYT_RUNTIME_OBJECT_CACHE_DIR="$WORK/sdk-rt-cache" \
    "$SDK/bin/jayotee" build "$WORK/argon2_probe.jyt" -o "$WORK/argon2_bin" >"$WORK/case6.out" 2>"$WORK/case6.err" || {
      cat "$WORK/case6.err" >&2
      fail "case6 (argon2id slim SDK build) failed"
    }
  if otool -l "$WORK/argon2_bin" 2>/dev/null | grep -qi 'openssl'; then
    fail "case6: expected argon2_bin built by slim SDK to carry no OpenSSL rpath"
  fi
  argon_out="$(env -u JYT_OPENSSL_PREFIX -u JYT_OPENSSL_LIB_DIR "$WORK/argon2_bin")"
  [ "$argon_out" = "argon2id_ok:32" ] || fail "case6 (argon2id macOS fallback) unexpected output: $argon_out"
fi

echo "gate_v011_missing_program_and_sdk_ux: PASS"
