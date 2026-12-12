#!/usr/bin/env sh
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

SOURCE="test/fixtures/compiler/jobs_dynamic_journal_path_llvm.jyt"
BUILD_DIR="build/regression-jobs-dynamic-journal-path-llvm"
EXPECTED="$BUILD_DIR/expected.txt"

rm -rf "$BUILD_DIR" build/jobs-dynamic-journal-path-fixture
mkdir -p "$BUILD_DIR"

cat > "$EXPECTED" <<'OUT'
42
true
2
true
OUT

./bin/jayotee "$SOURCE" > "$BUILD_DIR/interpreted.out"
diff -u "$EXPECTED" "$BUILD_DIR/interpreted.out"

# The native-C lane is gone: stage0 lane retired: stage 0 deleted.
rm -rf build/jobs-dynamic-journal-path-fixture
./bin/jayotee build "$SOURCE" -o "$BUILD_DIR/llvm"
"$BUILD_DIR/llvm" > "$BUILD_DIR/llvm.out"
diff -u "$EXPECTED" "$BUILD_DIR/llvm.out"

rm -rf build/jobs-dynamic-journal-path-fixture build/jobs-durable-example
./bin/jayotee build examples/jobs_durable_replay.jyt -o "$BUILD_DIR/jobs-durable-replay"
"$BUILD_DIR/jobs-durable-replay" > "$BUILD_DIR/jobs-durable-replay.out"
diff -u "$EXPECTED" "$BUILD_DIR/jobs-durable-replay.out"

printf '%s\n' 'dynamic Jobs journal path LLVM regression ok interpreter=true llvm=true example=true stage0=retired'
