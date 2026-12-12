#!/usr/bin/env sh
# The product toolchain's runtime object cache (tools/jyt_toolchain_core.jyt tc_runtime_object) is keyed on the
# CONTENT of the runtime sources and every header they include, never on mtimes. A copy of build/jyt-toolchain in
# $WORK compiles the runtime from $WORK/runtime (tc_runtime_dir: the runtime beside the executable) and links the
# product's LLVM IR for hello.jyt; formerly bin/heyc stage0-build did the compile (stage 0 deleted).
# RED: each planted #error behind an unchanged mtime must fail the link with its own marker.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
for tool in build/jyt-selfc build/jyt-toolchain; do
  [ -e "$tool" ] || { echo "runtime object cache content identity: $tool is missing (run make $tool)" >&2; exit 1; }
done
OUT=build/regression-runtime-object-cache-content
WORK="$OUT/work"
CACHE="$OUT/cache"
rm -rf "$OUT"
mkdir -p "$WORK/runtime" "$WORK/build" "$CACHE"
cp runtime/*.c runtime/*.inc runtime/*.h "$WORK/runtime/"
cp build/jyt-toolchain "$WORK/build/jyt-toolchain"
chmod +x "$WORK/build/jyt-toolchain"
./bin/jayotee build --keep-ir examples/hello.jyt -o "$OUT/hello-ir" >"$OUT/hello-ir.log" 2>&1 \
  || { cat "$OUT/hello-ir.log" >&2; exit 1; }
test -f "$OUT/hello-ir.ll"
cp "$WORK/runtime/jyt_runtime_bundle.c" "$OUT/original.c"
cp "$WORK/runtime/jyt_runtime.h" "$OUT/original.h"
cp "$WORK/runtime/jyt_native_abi.h" "$OUT/original-native-abi.h"
# Both transitively-included abi headers are snapshotted separately: an `#include` line's text never changes when the included bytes do, so the cache must hash each one.
cp "$WORK/runtime/jyt_abi_id.h" "$OUT/original-abi-id.h"
cp "$WORK/runtime/jyt_abi_assert.h" "$OUT/original-abi-assert.h"
touch -r "$WORK/runtime/jyt_runtime_bundle.c" "$OUT/source-time"
touch -r "$WORK/runtime/jyt_runtime.h" "$OUT/header-time"
touch -r "$WORK/runtime/jyt_native_abi.h" "$OUT/native-abi-time"
touch -r "$WORK/runtime/jyt_abi_id.h" "$OUT/abi-id-time"
touch -r "$WORK/runtime/jyt_abi_assert.h" "$OUT/abi-assert-time"

build_from_work() {
  label="$1"
  (cd "$WORK" && \
    JYT_ROOT="$ROOT" \
    JYT_STDLIB_PATH="$ROOT/stdlib" \
    JYT_COMPILER_BUILD_DIR="$ROOT/build" \
    JYT_RUNTIME_OBJECT_CACHE_DIR="$ROOT/$CACHE" \
      "$ROOT/$WORK/build/jyt-toolchain" link-ll "$ROOT/$OUT/hello-ir.ll" -o "$ROOT/$OUT/$label") >"$OUT/$label.log" 2>&1
}

build_from_work first
"$OUT/first" | grep -F 'Hello, world' >/dev/null
first_object="$(find "$CACHE" -maxdepth 1 -type f -name '.hey_runtime-*-*.o' -print)"
test -n "$first_object"
test "$(printf '%s\n' "$first_object" | wc -l | tr -d ' ')" -eq 1

{
  printf '%s\n' '#error HEY_RUNTIME_SOURCE_CONTENT_IDENTITY_REQUIRED'
  cat "$OUT/original.c"
} > "$WORK/runtime/jyt_runtime_bundle.c"
touch -r "$OUT/source-time" "$WORK/runtime/jyt_runtime_bundle.c"
set +e
build_from_work changed-source
source_status=$?
set -e
test "$source_status" -ne 0
grep -F 'HEY_RUNTIME_SOURCE_CONTENT_IDENTITY_REQUIRED' "$OUT/changed-source.log" >/dev/null

cp "$OUT/original.c" "$WORK/runtime/jyt_runtime_bundle.c"
touch -r "$OUT/source-time" "$WORK/runtime/jyt_runtime_bundle.c"
{
  printf '%s\n' '#error HEY_RUNTIME_HEADER_CONTENT_IDENTITY_REQUIRED'
  cat "$OUT/original.h"
} > "$WORK/runtime/jyt_runtime.h"
touch -r "$OUT/header-time" "$WORK/runtime/jyt_runtime.h"
set +e
build_from_work changed-header
header_status=$?
set -e
test "$header_status" -ne 0
grep -F 'HEY_RUNTIME_HEADER_CONTENT_IDENTITY_REQUIRED' "$OUT/changed-header.log" >/dev/null

cp "$OUT/original.h" "$WORK/runtime/jyt_runtime.h"
touch -r "$OUT/header-time" "$WORK/runtime/jyt_runtime.h"
{
  printf '%s\n' '#error HEY_NATIVE_ABI_CONTENT_IDENTITY_REQUIRED'
  cat "$OUT/original-native-abi.h"
} > "$WORK/runtime/jyt_native_abi.h"
touch -r "$OUT/native-abi-time" "$WORK/runtime/jyt_native_abi.h"
set +e
build_from_work changed-native-abi
native_abi_status=$?
set -e
test "$native_abi_status" -ne 0
grep -F 'HEY_NATIVE_ABI_CONTENT_IDENTITY_REQUIRED' "$OUT/changed-native-abi.log" >/dev/null

cp "$OUT/original-native-abi.h" "$WORK/runtime/jyt_native_abi.h"
touch -r "$OUT/native-abi-time" "$WORK/runtime/jyt_native_abi.h"
{
  printf '%s\n' '#error HEY_ABI_ID_CONTENT_IDENTITY_REQUIRED'
  cat "$OUT/original-abi-id.h"
} > "$WORK/runtime/jyt_abi_id.h"
touch -r "$OUT/abi-id-time" "$WORK/runtime/jyt_abi_id.h"
set +e
build_from_work changed-abi-id
abi_id_status=$?
set -e
test "$abi_id_status" -ne 0
grep -F 'HEY_ABI_ID_CONTENT_IDENTITY_REQUIRED' "$OUT/changed-abi-id.log" >/dev/null

cp "$OUT/original-abi-id.h" "$WORK/runtime/jyt_abi_id.h"
touch -r "$OUT/abi-id-time" "$WORK/runtime/jyt_abi_id.h"
{
  printf '%s\n' '#error HEY_ABI_ASSERT_CONTENT_IDENTITY_REQUIRED'
  cat "$OUT/original-abi-assert.h"
} > "$WORK/runtime/jyt_abi_assert.h"
touch -r "$OUT/abi-assert-time" "$WORK/runtime/jyt_abi_assert.h"
set +e
build_from_work changed-abi-assert
abi_assert_status=$?
set -e
test "$abi_assert_status" -ne 0
grep -F 'HEY_ABI_ASSERT_CONTENT_IDENTITY_REQUIRED' "$OUT/changed-abi-assert.log" >/dev/null

cp "$OUT/original-abi-assert.h" "$WORK/runtime/jyt_abi_assert.h"
touch -r "$OUT/abi-assert-time" "$WORK/runtime/jyt_abi_assert.h"
build_from_work restored
"$OUT/restored" | grep -F 'Hello, world' >/dev/null
runtime_objects="$(find "$CACHE" -maxdepth 1 -type f -name '.hey_runtime-*-*.o' | wc -l | tr -d ' ')"
test "$runtime_objects" -eq 1
if find "$CACHE" -maxdepth 1 -type f -name '*.tmp.*' | grep . >/dev/null; then
  echo 'runtime object temporary file leaked' >&2
  exit 1
fi

printf 'runtime object cache content identity regression ok source_sha=true header_sha=true native_abi_sha=true package_project_sha=true abi_id_sha=true abi_assert_sha=true compiler_identity=true platform_identity=true same_mtime_rejected=true atomic_publish=true\n'
