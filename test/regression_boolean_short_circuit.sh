#!/usr/bin/env sh
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

SOURCE="test/fixtures/compiler/boolean_short_circuit.jyt"
BUILD_DIR="build/regression-boolean-short-circuit"
EXPECTED="$BUILD_DIR/expected.txt"

rm -rf "$BUILD_DIR"
mkdir -p "$BUILD_DIR"
# (`hey build`) are each diffed against the pinned expected output. A missing product tool fails, never skips.
[ -x "$ROOT/build/jyt-selfc" ] || { echo 'boolean short-circuit: build/jyt-selfc is missing; run make build/jyt-selfc' >&2; exit 1; }

cat > "$EXPECTED" <<'OUT'
and-right
or-right
call-left-false
call-right-true
call-left-true
call-right-true
false
true
true
true
true
true
OUT

./bin/jayotee "$SOURCE" > "$BUILD_DIR/interpreted.out"
diff -u "$EXPECTED" "$BUILD_DIR/interpreted.out"

if ! ./bin/jayotee build "$SOURCE" -o "$BUILD_DIR/llvm" > "$BUILD_DIR/llvm-build.log" 2>&1; then
  cat "$BUILD_DIR/llvm-build.log" >&2
  exit 1
fi
"$BUILD_DIR/llvm" > "$BUILD_DIR/llvm.out"
diff -u "$EXPECTED" "$BUILD_DIR/llvm.out"

printf '%s\n' 'boolean short-circuit regression ok interpreter=true llvm=true stage0=retired'
