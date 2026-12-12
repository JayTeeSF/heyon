#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

OUT=build/distribution-reflection
SDK="$OUT/sdk"
APP="$OUT/app"
rm -rf "$OUT"
mkdir -p "$OUT"

[ -x build/jyt-package-llvm ] || make --no-print-directory package-tool >/dev/null 2>&1
./bin/jayotee tools/jyt_dist_stage.jyt \
  --kind sdk \
  --dest "$SDK" \
  --bootstrap build/jyt-toolchain \
  --hey build/jayotee \
  --jyt-full build/jyt-full \
  --repl build/jyt-repl \
  --selfc build/jyt-selfc \
  --pipeline build/jyt-selfc-pipeline-product \
  --resolver build/jyt-resolve \
  --package build/jyt-package-llvm \
  --runtime-object build/jyt_runtime.o \
  --target linux-x64 >"$OUT/stage.out"

(
  cd /tmp
  JYT_ROOT="$ROOT/$SDK" \
  JYT_COMPILER_BUILD_DIR="$ROOT/$OUT/compiler-cache" \
    "$ROOT/$SDK/bin/jayotee-selfc" --receipt \
      "$ROOT/test/fixtures/compiler/reflection_app.jyt" \
      -o "$ROOT/$APP"
) >"$OUT/build.out"

grep 'selfhost_consumer=hey-llvm-text' "$OUT/build.out" >/dev/null
test ! -e "$APP.reflection.json"
"$APP" >"$OUT/app.out"
grep '^greet$' "$OUT/app.out" >/dev/null
grep '^worker$' "$OUT/app.out" >/dev/null
grep '^actor$' "$OUT/app.out" >/dev/null

printf '%s\n' 'distribution reflection parity regression ok staged_sdk=true unrelated_cwd=true compiler=selfhost reflection_embedded=true'
