#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

if [ "$(uname -s)" != Linux ] || [ "$(uname -m)" != x86_64 ]; then
  echo 'vendor release compiler closure regression skipped: requires Linux x86_64'
  exit 0
fi

VERSION=$(./bin/jayotee --version)

./bin/jayotee test specs/compiler/967_vendor_container_modern_llvm_contract.jyt >/dev/null
./bin/jayotee test specs/compiler/978_linux_sdk_toolchain_closure_contract.jyt >/dev/null
./bin/jayotee test specs/language/980_boxed_version_surface.jyt >/dev/null
./bin/jayotee test specs/language/995_vendor_compiler_contained_sdk.jyt >/dev/null

build_root="build/vendor-release-closure"
release_dir="$build_root/release-$(uname -s)-$(uname -m)"
dist_dir="$build_root/dist"
toolchain_root="$build_root/toolchain"

if [ "${HEY_VENDOR_CLOSURE_REUSE:-0}" != 1 ]; then
  rm -rf "$build_root"
  mkdir -p "$toolchain_root/bin" "$toolchain_root/lib/clang"

  clang_path=$(command -v clang)
  lld_path=$(command -v ld.lld)
  [ -n "$clang_path" ] || { echo 'vendor closure requires clang' >&2; exit 1; }
  [ -n "$lld_path" ] || { echo 'vendor closure requires ld.lld' >&2; exit 1; }
  clang_path=$(readlink -f "$clang_path" 2>/dev/null || printf '%s' "$clang_path")
  lld_path=$(readlink -f "$lld_path" 2>/dev/null || printf '%s' "$lld_path")
  resource_dir=$($clang_path --print-resource-dir)
  cp "$clang_path" "$toolchain_root/bin/clang"
  cp "$lld_path" "$toolchain_root/bin/ld.lld"
  cp -a "$(dirname "$resource_dir")/." "$toolchain_root/lib/clang/"
  chmod +x "$toolchain_root/bin/clang" "$toolchain_root/bin/ld.lld"
else
  test -x "$toolchain_root/bin/clang"
  test -x "$toolchain_root/bin/ld.lld"
  test -d "$toolchain_root/lib/clang"
fi

make --no-print-directory \
  JYT_RELEASE_CFLAGS='-O0 -g0 -Wall -Wextra -Werror -std=c11 -pthread' \
  JYT_SDK_TOOLCHAIN_ROOT="$toolchain_root" \
  BUILD_DIR="$build_root" \
  RELEASE_BUILD_DIR="$release_dir" \
  DIST_DIR="$dist_dir" \
  dist-host >/dev/null

root_abs=$(CDPATH= cd -- "$ROOT" && pwd)
dist_abs="$root_abs/$dist_dir"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

cd "$tmp"
env \
  -u JYT_ROOT \
  -u HEY_STDLIB_HEYC \
  -u HEY_SELFC_SEED_COMPILER \
  -u JYT_STDLIB_PATH \
  -u JYT_RUN_CACHE_DIR \
  PATH=/nonexistent \
  HOME="$tmp" \
  "$dist_abs/libexec/hey/hey-toolchain" toolchain >"$tmp/toolchain.out"
grep -x 'compiler_toolchain_contained=ready' "$tmp/toolchain.out" >/dev/null

env \
  -u JYT_ROOT \
  -u HEY_STDLIB_HEYC \
  -u HEY_SELFC_SEED_COMPILER \
  -u JYT_STDLIB_PATH \
  -u JYT_RUN_CACHE_DIR \
  PATH=/nonexistent \
  HOME="$tmp" \
  "$dist_abs/bin/jayotee-selfc" \
  --emit-hir "$root_abs/examples/hello.jyt" \
  -o "$tmp/hello.hir" >/dev/null

test -s "$tmp/hello.hir"

env \
  -u JYT_ROOT \
  -u HEY_STDLIB_HEYC \
  -u HEY_SELFC_SEED_COMPILER \
  -u JYT_STDLIB_PATH \
  -u JYT_RUN_CACHE_DIR \
  PATH=/nonexistent \
  HOME="$tmp" \
  "$dist_abs/bin/jayotee-selfc" \
  "$root_abs/examples/hello.jyt" \
  -o "$tmp/hello" >/dev/null
"$tmp/hello" | grep -x 'Hello, world' >/dev/null

verified=$(
  env \
    -u JYT_ROOT \
    -u HEY_STDLIB_HEYC \
    -u HEY_SELFC_SEED_COMPILER \
    -u JYT_STDLIB_PATH \
    -u JYT_RUN_CACHE_DIR \
    HOME="$tmp" \
    "$dist_abs/bin/jayotee" "$root_abs/tools/jyt_vendor_verify.jyt"
)

printf '%s\n' "$verified" | grep '"ok":true' >/dev/null
printf '%s\n' "$verified" | grep '"version":"'"$VERSION"'"' >/dev/null
printf 'vendor release compiler and contained-toolchain closure regression ok version=%s\n' "$VERSION"
