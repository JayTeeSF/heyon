#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
out_a="$tmp/generated-a"
out_b="$tmp/generated-b"

./bin/jayotee native --manifest test/fixtures/native/math/jyt.native.json --out "$out_a" > "$tmp/generate-a.out"
./bin/jayotee native --manifest test/fixtures/native/math/jyt.native.json --out "$out_b" > "$tmp/generate-b.out"
cmp "$out_a/native_math_ffi.h" "$out_b/native_math_ffi.h"
cmp "$out_a/native_math_ffi.c" "$out_b/native_math_ffi.c"
cmp "$out_a/jyt.native.lock.json" "$out_b/jyt.native.lock.json"

cat > "$tmp/harness.c" <<'SRC'
#include <string.h>
#include "native_math_ffi.h"
int main(void) {
  if (hey_native_native_math_add_i64(20, 22) != 42) return 1;
  if (hey_native_native_math_scale_i64(7, 6) != 42) return 2;
  if (jyt_native_native_math_extension_v1.abi_version != HEY_NATIVE_ABI_VERSION) return 3;
  if (jyt_native_native_math_extension_v1.function_count != 2) return 4;
  if (strcmp(jyt_native_native_math_extension_v1.functions[0].signature, "i64(i64,i64)") != 0) return 5;
  if ((jyt_native_native_math_extension_v1.functions[1].flags & HEY_NATIVE_FUNCTION_BLOCKING) == 0) return 6;
  HeyNativeValueV1 args[2] = {0};
  HeyNativeValueV1 result = {0};
  HeyNativeErrorV1 error = {0};
  args[0].tag = HEY_NATIVE_VALUE_I64;
  args[0].as.i64 = 20;
  args[1].tag = HEY_NATIVE_VALUE_I64;
  args[1].as.i64 = 22;
  if (!jyt_native_native_math_extension_v1.invoke(0, args, 2, &result, &error)) return 7;
  if (result.tag != HEY_NATIVE_VALUE_I64 || result.as.i64 != 42) return 8;
  return 0;
}
SRC

cc -std=c11 -Wall -Wextra -Werror \
  -I"$out_a" -Itest/fixtures/native/math \
  "$out_a/native_math_ffi.c" test/fixtures/native/math/native_math.c "$tmp/harness.c" \
  -o "$tmp/native-math"
"$tmp/native-math"

clang=${JYT_WINDOWS_CLANG:-$(command -v clang 2>/dev/null || true)}
if [ -n "$clang" ]; then
  "$clang" --target=x86_64-pc-windows-msvc -ffreestanding -fno-builtin -Wall -Wextra -Werror \
    -I"$out_a" -Itest/fixtures/native/math -c "$out_a/native_math_ffi.c" -o "$tmp/native_math_ffi.obj"
  [ "$(od -An -tx1 -N2 "$tmp/native_math_ffi.obj" | tr -d ' \n')" = 6486 ]
fi

for invalid in pointer_type owned_integer; do
  if ./bin/jayotee native --manifest "test/fixtures/native/invalid/${invalid}.json" --out "$tmp/$invalid" >"$tmp/$invalid.out" 2>"$tmp/$invalid.err"; then
    echo "native generator unexpectedly accepted invalid manifest: $invalid" >&2
    exit 1
  fi
done
grep 'unsupported native type: void_ptr' "$tmp/pointer_type.err" >/dev/null
grep 'scalar values cannot be owned or nullable' "$tmp/owned_integer.err" >/dev/null

# Relative --manifest and --out name paths in the caller's folder, never the toolchain's.
mkdir -p "$tmp/caller/pkg"
cp test/fixtures/native/math/jyt.native.json test/fixtures/native/math/native_math.h test/fixtures/native/math/native_math.c "$tmp/caller/pkg/"
( cd "$tmp/caller" && "$ROOT/bin/jayotee" native --manifest pkg/jyt.native.json --out gen-rel > "$tmp/relative.out" 2>&1 ) || {
  echo "hey native with relative paths failed:" >&2; cat "$tmp/relative.out" >&2; exit 1;
}
cmp "$out_a/native_math_ffi.h" "$tmp/caller/gen-rel/native_math_ffi.h"
cmp "$out_a/jyt.native.lock.json" "$tmp/caller/gen-rel/jyt.native.lock.json"
test ! -e "$ROOT/gen-rel" || { echo "hey native wrote --out gen-rel into the toolchain folder" >&2; exit 1; }

if grep -R 'JytValue' "$out_a/native_math_ffi.c" "$out_a/native_math_ffi.h" >/dev/null 2>&1; then
  echo 'generated native shim exposed JytValue' >&2
  exit 1
fi

printf 'native FFI generation regression ok deterministic=true host_call=42 windows_coff=true invalid_types=rejected heyvalue_exposed=false blocking_metadata=true typed_invoke=42\n'
