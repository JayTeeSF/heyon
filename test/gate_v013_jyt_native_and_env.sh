#!/usr/bin/env sh
# Gate: Jayotee v0.1.3 first-class jyt.native.json + jyt_native_<name>_extension_v1,
# Apache-2.0 jyt_native_abi.h header, self-contained slim-SDK `jayotee native`
# under strict env -i (zero HEY_ROOT / zero source checkout), and canonical
# JAYOTEE_* / JYT_* env var precedence with HEY_* transition fallback.
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

JAYOTEE="$ROOT/bin/jayotee"
VER="$("$JAYOTEE" --version)"

fail() {
  echo "gate_v013_jyt_native_and_env: FAIL: $*" >&2
  exit 1
}

WORK="$(mktemp -d "${TMPDIR:-/tmp}/jayotee-v013.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

# 1. Verify --sdk-include and `native include-dir` in checkout
chk_inc1="$("$JAYOTEE" --sdk-include)"
chk_inc2="$("$JAYOTEE" native include-dir)"
[ "$chk_inc1" = "$chk_inc2" ] || fail "checkout --sdk-include ($chk_inc1) != native include-dir ($chk_inc2)"
[ -f "$chk_inc1/jyt_native_abi.h" ] || fail "missing jyt_native_abi.h in $chk_inc1"
[ -f "$chk_inc1/hey_native_abi.h" ] || fail "missing hey_native_abi.h in $chk_inc1"

# 2. Verify canonical JAYOTEE_* / JYT_* env var precedence over HEY_*
mkdir -p "$WORK/env_jyt_cache" "$WORK/env_jayotee_cache" "$WORK/env_hey_cache"
cat > "$WORK/cache_probe.jyt" <<'JYT'
import 'stdlib:Cache'

program
  says Cache.home()
end
JYT

c_jayotee="$(JAYOTEE_CACHE_DIR="$WORK/env_jayotee_cache" JYT_CACHE_DIR="$WORK/env_jyt_cache" HEY_CACHE_HOME="$WORK/env_hey_cache" "$JAYOTEE" "$WORK/cache_probe.jyt")"
[ "$c_jayotee" = "$WORK/env_jayotee_cache" ] || fail "JAYOTEE_CACHE_DIR precedence failed: got '$c_jayotee'"

c_jyt="$(JYT_CACHE_DIR="$WORK/env_jyt_cache" HEY_CACHE_HOME="$WORK/env_hey_cache" "$JAYOTEE" "$WORK/cache_probe.jyt")"
[ "$c_jyt" = "$WORK/env_jyt_cache" ] || fail "JYT_CACHE_DIR precedence failed: got '$c_jyt'"

c_hey="$(HEY_CACHE_HOME="$WORK/env_hey_cache" "$JAYOTEE" "$WORK/cache_probe.jyt")"
[ "$c_hey" = "$WORK/env_hey_cache" ] || fail "HEY_CACHE_HOME fallback failed: got '$c_hey'"

# 3. Verify explicit descriptor_symbol override in jyt.native.json
mkdir -p "$WORK/custom_pkg"
cat > "$WORK/custom_pkg/jyt.native.json" <<'JSON'
{
  "schema": "jyt-native-package-v1",
  "name": "jyt_custom",
  "version": "0.1.0",
  "target": "host",
  "descriptor_symbol": "jyt_native_custom_override_v1",
  "headers": ["jyt_custom.h"],
  "sources": ["jyt_custom.c"],
  "libraries": [],
  "functions": [
    {
      "name": "inc",
      "symbol": "jyt_custom_inc",
      "arguments": [{"name": "x", "type": "i64", "ownership": "none", "nullable": false}],
      "return": {"type": "i64", "ownership": "none", "nullable": false},
      "blocking": false,
      "thread_safe": true
    }
  ]
}
JSON
"$JAYOTEE" native generate "$WORK/custom_pkg/jyt.native.json" --out "$WORK/custom_gen" > "$WORK/custom_gen.out"
grep -q 'descriptor_symbol=jyt_native_custom_override_v1' "$WORK/custom_gen.out" || fail "missing custom descriptor_symbol in receipt"
grep -q 'jyt_native_custom_override_v1' "$WORK/custom_gen/jyt_custom_ffi.h" || fail "missing custom descriptor_symbol in header"
grep -q '#include "jyt_native_abi.h"' "$WORK/custom_gen/jyt_custom_ffi.h" || fail "missing jyt_native_abi.h include in header"
[ -f "$WORK/custom_gen/jyt.native.lock.json" ] || fail "missing jyt.native.lock.json"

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

ARCHIVE="$ROOT/dist/jayotee-${VER}-${plat}-slim.tar.gz"
if [ -n "$plat" ] && [ -f "$ARCHIVE" ]; then
  SDK_EXTRACT="$WORK/sdk_extract"
  mkdir -p "$SDK_EXTRACT" "$WORK/sdk_home" "$WORK/sdk_tmp" "$WORK/pkg/src" "$WORK/pkg/gen"
  tar -xzf "$ARCHIVE" -C "$SDK_EXTRACT"
  SDK_ROOT="$SDK_EXTRACT/jayotee-${VER}-${plat}"
  SDK_BIN="$SDK_ROOT/bin"

  [ -x "$SDK_ROOT/libexec/hey/hey-native-gen" ] || fail "slim SDK missing libexec/hey/hey-native-gen"
  [ -L "$SDK_BIN/jayotee-native" ] || fail "slim SDK missing bin/jayotee-native symlink"
  [ -f "$SDK_ROOT/include/jyt_native_abi.h" ] || fail "slim SDK missing include/jyt_native_abi.h"
  [ -f "$SDK_ROOT/include/hey_native_abi.h" ] || fail "slim SDK missing include/hey_native_abi.h"
  [ -f "$SDK_ROOT/libexec/hey/include/jyt_native_abi.h" ] || fail "slim SDK missing libexec/hey/include/jyt_native_abi.h"
  [ -f "$SDK_ROOT/libexec/hey/include/hey_native_abi.h" ] || fail "slim SDK missing libexec/hey/include/hey_native_abi.h"

  sdk_inc1="$(env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" "$SDK_BIN/jayotee" --sdk-include)"
  sdk_inc2="$(env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" "$SDK_BIN/jayotee" native include-dir)"
  [ "$sdk_inc1" = "$sdk_inc2" ] || fail "slim SDK --sdk-include ($sdk_inc1) != native include-dir ($sdk_inc2)"
  [ -f "$sdk_inc1/jyt_native_abi.h" ] || fail "slim SDK include dir missing jyt_native_abi.h: $sdk_inc1"

  # Create a real jyt_* native package using ONLY #include "jyt_native_abi.h"
  cat > "$WORK/pkg/src/jyt_demo.h" <<'H'
#ifndef JYT_DEMO_H
#define JYT_DEMO_H
#include "jyt_native_abi.h"
int64_t jyt_demo_mul_add(int64_t a, int64_t b, int64_t c);
#endif
H

  cat > "$WORK/pkg/src/jyt_demo.c" <<'C'
#include "jyt_demo.h"
int64_t jyt_demo_mul_add(int64_t a, int64_t b, int64_t c) {
  return a * b + c;
}
C

  cat > "$WORK/pkg/jyt.native.json" <<'JSON'
{
  "schema": "jyt-native-package-v1",
  "name": "jyt_demo",
  "version": "0.1.0",
  "target": "host",
  "headers": ["jyt_demo.h"],
  "sources": ["jyt_demo.c"],
  "libraries": [],
  "functions": [
    {
      "name": "mul_add",
      "symbol": "jyt_demo_mul_add",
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
      "$SDK_BIN/jayotee" native generate jyt.native.json --out "$WORK/pkg/gen" > "$WORK/pkg/gen.out"
  )
  grep -q 'descriptor_symbol=jyt_native_jyt_demo_extension_v1' "$WORK/pkg/gen.out" || fail "slim SDK native generate missing expected descriptor_symbol"
  grep -q '#include "jyt_native_abi.h"' "$WORK/pkg/gen/jyt_demo_ffi.h" || fail "slim SDK generated header missing jyt_native_abi.h include"

  # Compile shared library using ONLY the SDK include dir (and generated out dir)
  case "$os_s" in
    Darwin)
      lib_path="$WORK/pkg/libjyt_demo.dylib"
      cc -dynamiclib -fPIC -std=c11 -Wall -Wextra -Werror \
        -I"$sdk_inc1" -I"$WORK/pkg/gen" -I"$WORK/pkg/src" \
        "$WORK/pkg/gen/jyt_demo_ffi.c" "$WORK/pkg/src/jyt_demo.c" \
        -o "$lib_path"
      ;;
    Linux)
      lib_path="$WORK/pkg/libjyt_demo.so"
      cc -shared -fPIC -std=c11 -Wall -Wextra -Werror \
        -I"$sdk_inc1" -I"$WORK/pkg/gen" -I"$WORK/pkg/src" \
        "$WORK/pkg/gen/jyt_demo_ffi.c" "$WORK/pkg/src/jyt_demo.c" \
        -o "$lib_path"
      ;;
    *)
      fail "unsupported host OS: $os_s"
      ;;
  esac

  # Load & call via Native.open using ONLY extracted slim SDK under strict env -i
  cat > "$WORK/pkg/test_native.jyt" <<JYT
import 'stdlib:Native'

program
  let opened = Native.open('$lib_path', 'jyt_native_jyt_demo_extension_v1')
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
  says 'jyt_native_ok=' + to_s(res.value) + ' pkg=' + opened.value.package
end
JYT

  run_out="$(cd "$WORK/pkg" && env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" "$SDK_BIN/jayotee" "$WORK/pkg/test_native.jyt")"
  [ "$run_out" = "jyt_native_ok=43 pkg=jyt_demo" ] || fail "slim SDK Native.open run mismatch: got '$run_out'"

  # Also compile binary via `jayotee build --release` under strict env -i and run it
  (cd "$WORK/pkg" && env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" "$SDK_BIN/jayotee" build --release "$WORK/pkg/test_native.jyt" -o "$WORK/pkg/test_native_bin")
  bin_out="$(env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" "$WORK/pkg/test_native_bin")"
  [ "$bin_out" = "jyt_native_ok=43 pkg=jyt_demo" ] || fail "slim SDK compiled binary Native.open mismatch: got '$bin_out'"

  echo "gate_v013_jyt_native_and_env: PASS (version=${VER}, jyt.native.json=ok, jyt_native_abi.h=ok, slim_sdk_native_env_i=ok, jyt_env_precedence=ok)"
else
  echo "gate_v013_jyt_native_and_env: PASS (version=${VER}, jyt.native.json=ok, jyt_native_abi.h=ok, jyt_env_precedence=ok; slim archive not present at $ARCHIVE)"
fi
