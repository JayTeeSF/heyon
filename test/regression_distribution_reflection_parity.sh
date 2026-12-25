#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

OUT=build/distribution-reflection
SDK="$OUT/sdk"
APP="$OUT/app"
rm -rf "$OUT"
mkdir -p "$OUT"

[ -x build/hey-package-llvm ] || make --no-print-directory package-tool >/dev/null 2>&1
./bin/heyon tools/hey_dist_stage.hey \
  --kind sdk \
  --dest "$SDK" \
  --bootstrap build/hey-toolchain \
  --hey build/heyon \
  --hey-full build/hey-full \
  --repl build/hey-repl \
  --selfc build/hey-selfc \
  --pipeline build/hey-selfc-pipeline-product \
  --resolver build/hey-resolve \
  --package build/hey-package-llvm \
  --runtime-object build/hey_runtime.o \
  --target linux-x64 >"$OUT/stage.out"

(
  cd /tmp
  HEY_ROOT="$ROOT/$SDK" \
  HEY_COMPILER_BUILD_DIR="$ROOT/$OUT/compiler-cache" \
    "$ROOT/$SDK/bin/heyon-selfc" --receipt \
      "$ROOT/test/fixtures/compiler/reflection_app.hey" \
      -o "$ROOT/$APP"
) >"$OUT/build.out"

grep 'selfhost_consumer=hey-llvm-text' "$OUT/build.out" >/dev/null
test ! -e "$APP.reflection.json"
"$APP" >"$OUT/app.out"
grep '^greet$' "$OUT/app.out" >/dev/null
grep '^worker$' "$OUT/app.out" >/dev/null
grep '^actor$' "$OUT/app.out" >/dev/null

printf '%s\n' 'distribution reflection parity regression ok staged_sdk=true unrelated_cwd=true compiler=selfhost reflection_embedded=true'
