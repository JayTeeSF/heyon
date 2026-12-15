#!/usr/bin/env sh
# Gate: Heyon v0.1.3 first-class hey.native.json + hey_native_<name>_extension_v1,
# Apache-2.0 hey_native_abi.h header, self-contained slim-SDK `heyon native`
# under strict env -i (zero HEY_ROOT / zero source checkout), and canonical
# HEYON_* / HEY_* env var precedence with HEY_* transition fallback.
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

HEYON="$ROOT/bin/heyon"
VER="$("$HEYON" --version)"

fail() {
  echo "gate_v013_hey_native_and_env: FAIL: $*" >&2
  exit 1
}

WORK="$(mktemp -d "${TMPDIR:-/tmp}/heyon-v013.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

# 1. Verify --sdk-include and `native include-dir` in checkout
chk_inc1="$("$HEYON" --sdk-include)"
chk_inc2="$("$HEYON" native include-dir)"
[ "$chk_inc1" = "$chk_inc2" ] || fail "checkout --sdk-include ($chk_inc1) != native include-dir ($chk_inc2)"
[ -f "$chk_inc1/hey_native_abi.h" ] || fail "missing hey_native_abi.h in $chk_inc1"

# 2. Verify canonical HEYON_* / HEY_* env var precedence over legacy JAYOTEE_* / JYT_*
mkdir -p "$WORK/env_hey_cache" "$WORK/env_heyon_cache" "$WORK/env_legacy_cache"
cat > "$WORK/cache_probe.hey" <<'HEY'
import 'stdlib:Cache'

program
  says Cache.home()
end
HEY

c_heyon="$(env -u HEYON_CACHE_HOME -u HEYON_CACHE_DIR -u HEY_CACHE_HOME -u HEY_CACHE_DIR -u JAYOTEE_CACHE_HOME -u JAYOTEE_CACHE_DIR -u JYT_CACHE_HOME -u JYT_CACHE_DIR HEYON_CACHE_DIR="$WORK/env_heyon_cache" HEY_CACHE_DIR="$WORK/env_hey_cache" JAYOTEE_CACHE_HOME="$WORK/env_legacy_cache" "$HEYON" "$WORK/cache_probe.hey")"
[ "$c_heyon" = "$WORK/env_heyon_cache" ] || fail "HEYON_CACHE_DIR precedence failed: got '$c_heyon'"

c_hey="$(env -u HEYON_CACHE_HOME -u HEYON_CACHE_DIR -u HEY_CACHE_HOME -u HEY_CACHE_DIR -u JAYOTEE_CACHE_HOME -u JAYOTEE_CACHE_DIR -u JYT_CACHE_HOME -u JYT_CACHE_DIR HEY_CACHE_DIR="$WORK/env_hey_cache" JAYOTEE_CACHE_HOME="$WORK/env_legacy_cache" "$HEYON" "$WORK/cache_probe.hey")"
[ "$c_hey" = "$WORK/env_hey_cache" ] || fail "HEY_CACHE_DIR precedence failed: got '$c_hey'"

c_hey_home="$(env -u HEYON_CACHE_HOME -u HEYON_CACHE_DIR -u HEY_CACHE_HOME -u HEY_CACHE_DIR -u JAYOTEE_CACHE_HOME -u JAYOTEE_CACHE_DIR -u JYT_CACHE_HOME -u JYT_CACHE_DIR HEY_CACHE_HOME="$WORK/env_legacy_cache" "$HEYON" "$WORK/cache_probe.hey")"
[ "$c_hey_home" = "$WORK/env_legacy_cache" ] || fail "HEY_CACHE_HOME fallback failed: got '$c_hey_home'"

# 3. Verify explicit descriptor_symbol override in hey.native.json
mkdir -p "$WORK/custom_pkg"
cat > "$WORK/custom_pkg/hey.native.json" <<'JSON'
{
  "schema": "hey-native-package-v1",
  "name": "hey_custom",
  "version": "0.1.0",
  "target": "host",
  "descriptor_symbol": "hey_native_custom_override_v1",
  "headers": ["hey_custom.h"],
  "sources": ["hey_custom.c"],
  "libraries": [],
  "functions": [
    {
      "name": "inc",
      "symbol": "hey_custom_inc",
      "arguments": [{"name": "x", "type": "i64", "ownership": "none", "nullable": false}],
      "return": {"type": "i64", "ownership": "none", "nullable": false},
      "blocking": false,
      "thread_safe": true
    }
  ]
}
JSON
"$HEYON" native generate "$WORK/custom_pkg/hey.native.json" --out "$WORK/custom_gen" > "$WORK/custom_gen.out"
grep -q 'descriptor_symbol=hey_native_custom_override_v1' "$WORK/custom_gen.out" || fail "missing custom descriptor_symbol in receipt"
grep -q 'hey_native_custom_override_v1' "$WORK/custom_gen/hey_custom_ffi.h" || fail "missing custom descriptor_symbol in header"
grep -q '#include "hey_native_abi.h"' "$WORK/custom_gen/hey_custom_ffi.h" || fail "missing hey_native_abi.h include in header"
[ -f "$WORK/custom_gen/hey.native.lock.json" ] || fail "missing hey.native.lock.json"

# 4. Slim SDK end-to-end verification under strict env -i (ZERO HEY_ROOT, ZERO checkout)
os_s="$(uname -s)"
arch_s="$(uname -m)"
plat=""
case "$os_s:$arch_s" in
  Darwin:arm64) plat="darwin-arm64" ;;
  Darwin:x86_64) plat="darwin-x64" ;;
  Linux:x86_64|Linux:amd64) plat="linux-x64" ;;
  Linux:arm64|Linux:aarch64) plat="linux-arm64" ;;
esac

ARCHIVE="$ROOT/dist/heyon-${VER}-${plat}-slim.tar.gz"
if [ -n "$plat" ] && [ -f "$ARCHIVE" ]; then
  SDK_EXTRACT="$WORK/sdk_extract"
  mkdir -p "$SDK_EXTRACT" "$WORK/sdk_home" "$WORK/sdk_tmp" "$WORK/pkg/src" "$WORK/pkg/gen"
  tar -xzf "$ARCHIVE" -C "$SDK_EXTRACT"
  SDK_ROOT="$SDK_EXTRACT/heyon-${VER}-${plat}"
  SDK_BIN="$SDK_ROOT/bin"

  [ -x "$SDK_ROOT/libexec/hey/hey-native-gen" ] || fail "slim SDK missing libexec/hey/hey-native-gen"
  [ -L "$SDK_BIN/heyon-native" ] || fail "slim SDK missing bin/heyon-native symlink"
  [ -f "$SDK_ROOT/include/hey_native_abi.h" ] || fail "slim SDK missing include/hey_native_abi.h"
  [ -f "$SDK_ROOT/libexec/hey/include/hey_native_abi.h" ] || fail "slim SDK missing libexec/hey/include/hey_native_abi.h"

  sdk_inc1="$(env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" "$SDK_BIN/heyon" --sdk-include)"
  sdk_inc2="$(env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" "$SDK_BIN/heyon" native include-dir)"
  [ "$sdk_inc1" = "$sdk_inc2" ] || fail "slim SDK --sdk-include ($sdk_inc1) != native include-dir ($sdk_inc2)"
  [ -f "$sdk_inc1/hey_native_abi.h" ] || fail "slim SDK include dir missing hey_native_abi.h: $sdk_inc1"

  # Create a real hey_* native package using ONLY #include "hey_native_abi.h"
  cat > "$WORK/pkg/src/hey_demo.h" <<'H'
#ifndef HEY_DEMO_H
#define HEY_DEMO_H
#include "hey_native_abi.h"
int64_t hey_demo_mul_add(int64_t a, int64_t b, int64_t c);
#endif
H

  cat > "$WORK/pkg/src/hey_demo.c" <<'C'
#include "hey_demo.h"
int64_t hey_demo_mul_add(int64_t a, int64_t b, int64_t c) {
  return a * b + c;
}
C

  cat > "$WORK/pkg/hey.native.json" <<'JSON'
{
  "schema": "hey-native-package-v1",
  "name": "hey_demo",
  "version": "0.1.0",
  "target": "host",
  "headers": ["hey_demo.h"],
  "sources": ["hey_demo.c"],
  "libraries": [],
  "functions": [
    {
      "name": "mul_add",
      "symbol": "hey_demo_mul_add",
      "arguments": [
        {"name": "a", "type": "i64", "ownership": "none", "nullable": false},
        {"name": "b", "type": "i64", "ownership": "none", "nullable": false},
        {"name": "c", "type": "i64", "ownership": "none", "nullable": false}
      ],
      "return": {"type": "i64", "ownership": "none", "nullable": false},
      "blocking": false,
      "thread_safe": true
    }
  ]
}
JSON

  # Generate C shims inside strict env -i from outside the source repo
  (
    cd "$WORK/pkg"
    env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" \
      "$SDK_BIN/heyon" native generate hey.native.json --out "$WORK/pkg/gen" > "$WORK/pkg/gen.out"
  )
  grep -q 'descriptor_symbol=hey_native_hey_demo_extension_v1' "$WORK/pkg/gen.out" || fail "slim SDK native generate missing expected descriptor_symbol"
  grep -q '#include "hey_native_abi.h"' "$WORK/pkg/gen/hey_demo_ffi.h" || fail "slim SDK generated header missing hey_native_abi.h include"

  # Compile shared library using ONLY the SDK include dir (and generated out dir)
  case "$os_s" in
    Darwin)
      lib_path="$WORK/pkg/libhey_demo.dylib"
      cc -dynamiclib -fPIC -std=c11 -Wall -Wextra -Werror \
        -I"$sdk_inc1" -I"$WORK/pkg/gen" -I"$WORK/pkg/src" \
        "$WORK/pkg/gen/hey_demo_ffi.c" "$WORK/pkg/src/hey_demo.c" \
        -o "$lib_path"
      ;;
    Linux)
      lib_path="$WORK/pkg/libhey_demo.so"
      cc -shared -fPIC -std=c11 -Wall -Wextra -Werror \
        -I"$sdk_inc1" -I"$WORK/pkg/gen" -I"$WORK/pkg/src" \
        "$WORK/pkg/gen/hey_demo_ffi.c" "$WORK/pkg/src/hey_demo.c" \
        -o "$lib_path"
      ;;
    *)
      fail "unsupported host OS: $os_s"
      ;;
  esac

  # Load & call via Native.open using ONLY extracted slim SDK under strict env -i
  cat > "$WORK/pkg/test_native.hey" <<HEY
import 'stdlib:Native'

program
  let opened = Native.open('$lib_path', 'hey_native_hey_demo_extension_v1')
  if !opened.ok
    fail 'Native.open failed: ' + opened.code
  end
  let h = opened.value.handle
  let res = Native.call(h, 'mul_add', [6, 7, 1])
  if !res.ok
    fail 'Native.call failed: ' + res.code
  end
  let closed = Native.close(h)
  if !closed.ok
    fail 'Native.close failed'
  end
  says 'hey_native_ok=' + to_s(res.value) + ' pkg=' + opened.value.package
end
HEY

  run_out="$(cd "$WORK/pkg" && env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" "$SDK_BIN/heyon" "$WORK/pkg/test_native.hey")"
  [ "$run_out" = "hey_native_ok=43 pkg=hey_demo" ] || fail "slim SDK Native.open run mismatch: got '$run_out'"

  # Also compile binary via `heyon build --release` under strict env -i and run it
  (cd "$WORK/pkg" && env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" "$SDK_BIN/heyon" build --release "$WORK/pkg/test_native.hey" -o "$WORK/pkg/test_native_bin")
  bin_out="$(env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" "$WORK/pkg/test_native_bin")"
  [ "$bin_out" = "hey_native_ok=43 pkg=hey_demo" ] || fail "slim SDK compiled binary Native.open mismatch: got '$bin_out'"

  echo "gate_v013_hey_native_and_env: PASS (version=${VER}, hey.native.json=ok, hey_native_abi.h=ok, slim_sdk_native_env_i=ok, hey_env_precedence=ok)"
else
  echo "gate_v013_hey_native_and_env: PASS (version=${VER}, hey.native.json=ok, hey_native_abi.h=ok, hey_env_precedence=ok; slim archive not present at $ARCHIVE)"
fi
