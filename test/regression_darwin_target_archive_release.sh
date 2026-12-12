#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

case "$(uname -s):$(uname -m)" in
  Darwin:arm64) ;;
  *) echo "darwin target archive release regression skipped host=$(uname -s):$(uname -m)"; exit 0 ;;
esac

version=$(./bin/subcmds/jayotee-version current)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
sdk=$tmp/contained-sdk
archive=$tmp/hey-$version-darwin-arm64.tar.gz

JYT_TARGET_RECEIPT_MODE=required JYT_DARWIN_SDK_EXPORT="$sdk" \
  test/regression_darwin_sdk_target_closure.sh > "$tmp/closure.out"
grep -x 'darwin target-contained SDK and run bundle regression ok path_scrubbed=true relocated=true signed=true aliases=symlinks linker=explicit diagnostics=staged' "$tmp/closure.out" >/dev/null
grep -F 'self_contained_sdk=true' "$sdk/lib/hey/toolchain/STATUS.md" >/dev/null

./bin/jayotee target pack --sdk "$sdk" --target darwin-arm64 --out "$archive" > "$tmp/pack.out"
./bin/jayotee target verify --archive "$archive" --target darwin-arm64 --extract-to "$tmp/extracted" \
  --compiler-smoke > "$tmp/verify.out"
grep -x "target archive verify ok version=$version target=darwin-arm64 checksums=true provenance=true publication_ready=false relocated=true native_execution=passed" "$tmp/verify.out" >/dev/null
grep -x "target archive compiler smoke target=darwin-arm64 status=passed reflection_embedded=true unrelated_source=true" "$tmp/verify.out" >/dev/null
payload=$tmp/extracted/hey-$version-darwin-arm64
install_prefix=$tmp/install/hey
install_bin=$tmp/install/bin
HOME=$tmp/home "$payload/install.sh" --prefix "$install_prefix" --bin-dir "$install_bin" > "$tmp/install.out"
installed=$install_prefix/$version

mkdir -p "$tmp/unrelated"
(
  cd "$tmp/unrelated"
  env \
    -u JYT_ROOT \
    -u HEY_STDLIB_HEYC \
    -u HEY_SELFC_SEED_COMPILER \
    -u JYT_STDLIB_PATH \
    -u JYT_RUN_CACHE_DIR \
    PATH=/nonexistent \
    DYLD_LIBRARY_PATH=/nonexistent \
    HOME="$tmp/home" \
    "$installed/bin/jayotee-selfc" \
      "$ROOT/test/fixtures/compiler/sdk_native_crypto_tls_app.jyt" \
      -o "$tmp/unrelated/archive-app" >/dev/null
)

env PATH=/nonexistent DYLD_LIBRARY_PATH=/nonexistent HOME="$tmp/home" \
  "$tmp/unrelated/archive-app" | grep -x 'openssl' >/dev/null
otool -L "$tmp/unrelated/archive-app" > "$tmp/archive-app.otool"
grep '@rpath/libssl.3.dylib' "$tmp/archive-app.otool" >/dev/null
grep '@rpath/libcrypto.3.dylib' "$tmp/archive-app.otool" >/dev/null
codesign --verify --strict "$installed/lib/hey/native/libssl.3.dylib"
codesign --verify --strict "$installed/lib/hey/native/libcrypto.3.dylib"

"$installed/uninstall.sh" > "$tmp/uninstall.out"
test ! -e "$installed"

printf 'darwin target archive release regression ok contained_sdk=true one_download=true relocated_install=true unrelated_compile=true native_libraries=true signed=true recipient_compiler=false\n'
