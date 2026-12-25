#!/usr/bin/env sh
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

SOURCE="test/fixtures/compiler/boxed_property_param_llvm.hey"
BUILD_DIR="build/regression-boxed-property-param-llvm"
EXPECTED="$BUILD_DIR/expected.txt"

rm -rf "$BUILD_DIR"
mkdir -p "$BUILD_DIR"
# (`hey build`) are each diffed against the pinned expected output. A missing product tool fails, never skips.
[ -x "$ROOT/build/hey-selfc" ] || { echo 'boxed property param: build/hey-selfc is missing; run make build/hey-selfc' >&2; exit 1; }

cat > "$EXPECTED" <<'OUT'
true
false
OUT

./bin/heyon "$SOURCE" > "$BUILD_DIR/interpreted.out"
diff -u "$EXPECTED" "$BUILD_DIR/interpreted.out"

./bin/heyon build "$SOURCE" -o "$BUILD_DIR/llvm"
"$BUILD_DIR/llvm" > "$BUILD_DIR/llvm.out"
diff -u "$EXPECTED" "$BUILD_DIR/llvm.out"

./bin/heyon build tools/hey_test_receipt.hey -o "$BUILD_DIR/hey-test-receipt"

printf '%s\n' 'boxed property parameter LLVM regression ok interpreter=true llvm=true stage0=retired receipt_tool=true'
