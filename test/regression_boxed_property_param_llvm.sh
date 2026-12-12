#!/usr/bin/env sh
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

SOURCE="test/fixtures/compiler/boxed_property_param_llvm.jyt"
BUILD_DIR="build/regression-boxed-property-param-llvm"
EXPECTED="$BUILD_DIR/expected.txt"

rm -rf "$BUILD_DIR"
mkdir -p "$BUILD_DIR"
# (`hey build`) are each diffed against the pinned expected output. A missing product tool fails, never skips.
[ -x "$ROOT/build/jyt-selfc" ] || { echo 'boxed property param: build/jyt-selfc is missing; run make build/jyt-selfc' >&2; exit 1; }

cat > "$EXPECTED" <<'OUT'
true
false
OUT

./bin/jayotee "$SOURCE" > "$BUILD_DIR/interpreted.out"
diff -u "$EXPECTED" "$BUILD_DIR/interpreted.out"

./bin/jayotee build "$SOURCE" -o "$BUILD_DIR/llvm"
"$BUILD_DIR/llvm" > "$BUILD_DIR/llvm.out"
diff -u "$EXPECTED" "$BUILD_DIR/llvm.out"

./bin/jayotee build tools/jyt_test_receipt.jyt -o "$BUILD_DIR/hey-test-receipt"

printf '%s\n' 'boxed property parameter LLVM regression ok interpreter=true llvm=true stage0=retired receipt_tool=true'
