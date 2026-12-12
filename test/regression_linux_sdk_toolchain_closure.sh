#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

case "$(uname -s):$(uname -m)" in
  Linux:x86_64|Linux:amd64) ;;
  *) printf 'linux SDK toolchain closure skipped host=%s:%s\n' "$(uname -s)" "$(uname -m)"; exit 0 ;;
esac

OUT=build/regression-linux-sdk-toolchain
TOOLCHAIN="$OUT/toolchain"
SDK="$OUT/sdk"
rm -rf "$OUT"
mkdir -p "$TOOLCHAIN/bin" "$TOOLCHAIN/lib/clang"

clang_path="$(command -v clang)"
lld_path="$(command -v ld.lld)"
[ -n "$clang_path" ] || { echo 'clang is required for Linux SDK closure regression' >&2; exit 1; }
[ -n "$lld_path" ] || { echo 'ld.lld is required for Linux SDK closure regression' >&2; exit 1; }
clang_path="$(readlink -f "$clang_path")"
lld_path="$(readlink -f "$lld_path")"
resource_dir="$("$clang_path" --print-resource-dir)"
cp "$clang_path" "$TOOLCHAIN/bin/clang"
cp "$lld_path" "$TOOLCHAIN/bin/ld.lld"
ln -sf ld.lld "$TOOLCHAIN/bin/ld"
cp -a "$(dirname "$resource_dir")/." "$TOOLCHAIN/lib/clang/"
chmod +x "$TOOLCHAIN/bin/clang" "$TOOLCHAIN/bin/ld.lld"

# The ordinary source build omits the optional package command, so build it here rather than depend on residue from a previous distribution build.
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
  --toolchain-root "$TOOLCHAIN" \
  --target linux-x64 >"$OUT/stage.out"

grep -x 'compiler_toolchain_contained=true' "$OUT/stage.out" >/dev/null
grep -F 'compiler_toolchain_contained=true' "$SDK/lib/hey/toolchain/STATUS.md" >/dev/null

(
  cd /tmp
  PATH=/nonexistent \
  JYT_ROOT="$ROOT/$SDK" \
  JYT_COMPILER_BUILD_DIR="$ROOT/$OUT/compiler-cache" \
    "$ROOT/$SDK/libexec/jyt/jyt-toolchain" toolchain >"$ROOT/$OUT/toolchain.out"
)
grep -x 'llvm_toolchain_source=sdk-bundled' "$OUT/toolchain.out" >/dev/null
grep -x 'llvm_linker=sdk-bundled-lld' "$OUT/toolchain.out" >/dev/null
grep -x 'llvm_resource_dir=sdk-bundled' "$OUT/toolchain.out" >/dev/null
grep -x 'compiler_toolchain_contained=ready' "$OUT/toolchain.out" >/dev/null

(
  cd /tmp
  PATH=/nonexistent \
  JYT_ROOT="$ROOT/$SDK" \
  JYT_COMPILER_BUILD_DIR="$ROOT/$OUT/compiler-cache" \
    "$ROOT/$SDK/bin/jayotee-selfc" \
      "$ROOT/examples/hello.jyt" \
      -o "$ROOT/$OUT/hello" >/dev/null
)
"$OUT/hello" >"$OUT/hello.out"
grep -x 'Hello, world' "$OUT/hello.out" >/dev/null

# A packaged SDK without an SDK-matching JYT_ROOT must not reuse an inherited source-checkout compiler pipeline.
mkdir -p "$OUT/sdk-home"
(
  cd /tmp
  env -u JYT_ROOT -u HEY_SDK_COMPILER_BUILD_DIR \
    PATH=/usr/bin:/bin \
    HOME="$ROOT/$OUT/sdk-home" \
    JYT_COMPILER_BUILD_DIR="$ROOT/build" \
    "$ROOT/$SDK/bin/jayotee-selfc" \
      --receipt "$ROOT/examples/hello.jyt" \
      -o "$ROOT/$OUT/hello-isolated"
) >"$OUT/sdk-cache-isolation.out"
grep -F "selfhost_pipeline=$ROOT/$SDK/libexec/jyt/jyt-selfc-pipeline" "$OUT/sdk-cache-isolation.out" >/dev/null
if grep -F "selfhost_pipeline=$ROOT/build/jyt-selfc-pipeline" "$OUT/sdk-cache-isolation.out" >/dev/null; then
  echo 'packaged SDK reused a foreign source-checkout compiler cache' >&2
  exit 1
fi

printf 'linux SDK compiler toolchain closure regression ok path_scrubbed=true sdk_cache_isolated=true\n'
