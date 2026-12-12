#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

if [ "$(uname -s)" != Darwin ] || [ "$(uname -m)" != arm64 ]; then
  echo 'darwin target-contained SDK regression skipped: requires Apple Silicon macOS'
  exit 0
fi

[ -x build/jyt-package-llvm ] || make --no-print-directory JYT_BUILD_VERIFY_FIXPOINT=0 package-tool >/dev/null

tmp=$(mktemp -d)
stage=initialization
receipt_mode=${JYT_TARGET_RECEIPT_MODE:-required}
cleanup() {
  status=$?
  trap - EXIT
  if [ "$status" -ne 0 ]; then
    echo "darwin target-contained SDK regression failed stage=$stage tmp=$tmp" >&2
    for log in "$tmp"/*.out "$tmp"/*.err "$tmp"/*.otool; do
      if [ -f "$log" ]; then
        echo "--- $(basename "$log") ---" >&2
        cat "$log" >&2
      fi
    done
    echo "preserved diagnostic directory: $tmp" >&2
  else
    rm -rf "$tmp"
  fi
  return "$status"
}
trap cleanup EXIT

skip_or_fail() {
  message=$1
  if [ "$receipt_mode" = optional ]; then
    echo "darwin target-contained SDK regression skipped: $message"
    exit 0
  fi
  echo "$message" >&2
  exit 1
}

require_line() {
  expected=$1
  file=$2
  label=$3
  if ! grep -x "$expected" "$file" >/dev/null; then
    echo "$label: expected line '$expected' in $file" >&2
    return 1
  fi
}

require_text() {
  expected=$1
  file=$2
  label=$3
  if ! grep "$expected" "$file" >/dev/null; then
    echo "$label: expected '$expected' in $file" >&2
    return 1
  fi
}

toolchain="$tmp/toolchain"
sysroot="$tmp/sysroot"
native="$tmp/native"
sdk="$tmp/sdk"
relocated="$tmp/relocated-sdk"
run_bundle="$tmp/run-bundle"
mkdir -p "$toolchain/bin" "$toolchain/lib/clang" "$native"

stage=locate-toolchain
llvm_prefix=${JYT_DARWIN_LLVM_PREFIX:-}
if [ -z "$llvm_prefix" ] && command -v brew >/dev/null 2>&1; then
  llvm_prefix=$(brew --prefix llvm 2>/dev/null || true)
fi
if [ -n "$llvm_prefix" ] && [ -x "$llvm_prefix/bin/clang" ]; then
  clang_path=${JYT_DARWIN_CLANG:-$llvm_prefix/bin/clang}
else
  clang_path=${JYT_DARWIN_CLANG:-$(command -v clang)}
  llvm_prefix=$(CDPATH= cd -- "$(dirname -- "$clang_path")/.." 2>/dev/null && pwd || true)
fi
[ -x "$clang_path" ] || skip_or_fail 'Darwin target closure requires clang'
lld_path=${JYT_DARWIN_LLD:-}
if [ -z "$lld_path" ] && [ -n "$llvm_prefix" ] && [ -x "$llvm_prefix/bin/ld64.lld" ]; then
  lld_path="$llvm_prefix/bin/ld64.lld"
fi
if [ -z "$lld_path" ] && command -v brew >/dev/null 2>&1; then
  lld_prefix=$(brew --prefix lld 2>/dev/null || true)
  if [ -n "$lld_prefix" ] && [ -x "$lld_prefix/bin/ld64.lld" ]; then
    lld_path="$lld_prefix/bin/ld64.lld"
  fi
fi
if [ -z "$lld_path" ]; then
  lld_path=$(command -v ld64.lld 2>/dev/null || true)
fi
if [ -z "$lld_path" ] || [ ! -x "$lld_path" ]; then
  skip_or_fail 'Darwin target closure requires ld64.lld; set JYT_DARWIN_LLD or install an LLVM lld package'
fi

stage=copy-toolchain
resource_dir=$($clang_path --print-resource-dir)
./bin/subcmds/jayotee-stage-darwin-toolchain \
  --clang "$clang_path" \
  --lld "$lld_path" \
  --resource-dir "$resource_dir" \
  --dest "$toolchain" \
  --llvm-prefix "$llvm_prefix" >"$tmp/stage-toolchain.out" 2>"$tmp/stage-toolchain.err"

stage=verify-copied-toolchain
DYLD_LIBRARY_PATH="$toolchain/lib" "$toolchain/bin/clang" --version >"$tmp/copied-clang.out" 2>"$tmp/copied-clang.err"
"$toolchain/bin/ld64.lld" --version >"$tmp/copied-linker.out" 2>"$tmp/copied-linker.err"

stage=copy-sysroot
sdk_path=${JYT_DARWIN_SYSROOT:-$(xcrun --sdk macosx --show-sdk-path)}
[ -d "$sdk_path" ] || skip_or_fail 'Darwin target closure could not locate the macOS SDK'
mkdir -p "$sysroot"
./bin/subcmds/jayotee-copy-tree-preserving-links "$sdk_path" "$sysroot"

stage=stage-native-libraries
openssl_prefix=${JYT_OPENSSL_PREFIX:-}
if [ -z "$openssl_prefix" ] && command -v brew >/dev/null 2>&1; then
  openssl_prefix=$(brew --prefix openssl@3 2>/dev/null || true)
fi
[ -n "$openssl_prefix" ] || skip_or_fail 'Darwin target closure requires JYT_OPENSSL_PREFIX or brew openssl@3'
[ -f "$openssl_prefix/lib/libssl.3.dylib" ] || { echo 'missing libssl.3.dylib under OpenSSL prefix' >&2; exit 1; }
[ -f "$openssl_prefix/lib/libcrypto.3.dylib" ] || { echo 'missing libcrypto.3.dylib under OpenSSL prefix' >&2; exit 1; }

# Stage only versioned Mach-O files; the unversioned linker names are symlinks, so duplicates would share an install ID.
cp -L "$openssl_prefix/lib/libssl.3.dylib" "$native/libssl.3.dylib"
cp -L "$openssl_prefix/lib/libcrypto.3.dylib" "$native/libcrypto.3.dylib"
ln -s libssl.3.dylib "$native/libssl.dylib"
ln -s libcrypto.3.dylib "$native/libcrypto.dylib"

stage=rewrite-sign-native-libraries
codesign --remove-signature "$native/libssl.3.dylib" >/dev/null 2>&1 || true
install_name_tool -id '@rpath/libssl.3.dylib' "$native/libssl.3.dylib"
install_name_tool -change "$openssl_prefix/lib/libcrypto.3.dylib" '@rpath/libcrypto.3.dylib' "$native/libssl.3.dylib" || true
codesign --force --sign - "$native/libssl.3.dylib" >/dev/null
codesign --verify --strict "$native/libssl.3.dylib"

codesign --remove-signature "$native/libcrypto.3.dylib" >/dev/null 2>&1 || true
install_name_tool -id '@rpath/libcrypto.3.dylib' "$native/libcrypto.3.dylib"
codesign --force --sign - "$native/libcrypto.3.dylib" >/dev/null
codesign --verify --strict "$native/libcrypto.3.dylib"

otool -D "$native/libssl.3.dylib" >"$tmp/native-ssl.otool"
otool -D "$native/libcrypto.3.dylib" >"$tmp/native-crypto.otool"
require_text '@rpath/libssl.3.dylib' "$tmp/native-ssl.otool" native-ssl-install-id
require_text '@rpath/libcrypto.3.dylib' "$tmp/native-crypto.otool" native-crypto-install-id

stage=stage-sdk
./bin/jayotee tools/jyt_dist_stage.jyt \
  --kind sdk \
  --dest "$sdk" \
  --bootstrap build/jyt-toolchain \
  --hey build/jayotee \
  --jyt-full build/jyt-full \
  --repl build/jyt-repl \
  --selfc build/jyt-selfc \
  --pipeline build/jyt-selfc-pipeline-product \
  --resolver build/jyt-resolve \
  --package build/jyt-package-llvm \
  --runtime-object build/jyt_runtime.o \
  --target darwin-arm64 \
  --toolchain-root "$toolchain" \
  --sysroot-root "$sysroot" \
  --native-root "$native" >"$tmp/stage.out" 2>"$tmp/stage.err"

test -L "$sdk/lib/hey/native/libssl.dylib" || { echo 'staged SDK lost libssl.dylib symlink' >&2; exit 1; }
test -L "$sdk/lib/hey/native/libcrypto.dylib" || { echo 'staged SDK lost libcrypto.dylib symlink' >&2; exit 1; }

stage=relocated-toolchain-status
mv "$sdk" "$relocated"
env PATH=/nonexistent HOME="$tmp" \
  "$relocated/libexec/jyt/jyt-toolchain" toolchain >"$tmp/toolchain.out" 2>"$tmp/toolchain.err"
require_line 'self_contained_sdk=ready' "$tmp/toolchain.out" relocated-toolchain-status

stage=compile-relocated-app
mkdir -p "$tmp/app"
(
  cd "$tmp/app"
  env \
    -u JYT_ROOT \
    -u HEY_STDLIB_HEYC \
    -u HEY_SELFC_SEED_COMPILER \
    -u JYT_STDLIB_PATH \
    -u JYT_RUN_CACHE_DIR \
    -u JYT_OPENSSL_PREFIX \
    PATH=/nonexistent \
    DYLD_LIBRARY_PATH=/nonexistent \
    HOME="$tmp" \
    JYT_COMPILER_BUILD_DIR="$ROOT/build" \
    "$relocated/bin/jayotee-selfc" --receipt \
      "$ROOT/test/fixtures/compiler/sdk_native_crypto_tls_app.jyt" \
      -o "$tmp/app/hello" >"$tmp/compile.out" 2>"$tmp/compile.err"
)

stage=verify-sdk-private-compiler-cache
test -x "$relocated/libexec/jyt/jyt-selfc-pipeline"
grep -F "$relocated/libexec/jyt/jyt-selfc-pipeline" "$tmp/compile.out" >"$tmp/sdk-pipeline-cache.out"
if grep -F "$ROOT/build/jyt-selfc-pipeline" "$tmp/compile.err" "$tmp/compile.out" >/dev/null 2>&1; then
  echo 'relocated SDK reused the source checkout compiler pipeline' >&2
  exit 1
fi

stage=run-relocated-app
env PATH=/nonexistent DYLD_LIBRARY_PATH=/nonexistent HOME="$tmp" \
  "$tmp/app/hello" >"$tmp/app.out" 2>"$tmp/app.err"
require_line 'openssl' "$tmp/app.out" relocated-app-provider

otool -l "$tmp/app/hello" >"$tmp/app.otool"
require_text "$relocated/lib/hey/native" "$tmp/app.otool" app-sdk-rpath
require_text '@loader_path/../lib/hey/native' "$tmp/app.otool" app-relocatable-rpath

stage=stage-run-bundle
./bin/jayotee tools/jyt_dist_stage.jyt \
  --kind run \
  --dest "$run_bundle" \
  --app "$tmp/app/hello" \
  --name hello \
  --target darwin-arm64 \
  --native-root "$relocated/lib/hey/native" >"$tmp/run-stage.out" 2>"$tmp/run-stage.err"

test -L "$run_bundle/lib/hey/native/libssl.dylib" || { echo 'run bundle lost libssl.dylib symlink' >&2; exit 1; }
test -L "$run_bundle/lib/hey/native/libcrypto.dylib" || { echo 'run bundle lost libcrypto.dylib symlink' >&2; exit 1; }

stage=run-detached-bundle
mv "$relocated" "$tmp/sdk-no-longer-at-linked-path"
env PATH=/nonexistent DYLD_LIBRARY_PATH=/nonexistent HOME="$tmp" \
  "$run_bundle/bin/hello" >"$tmp/run-bundle.out" 2>"$tmp/run-bundle.err"
require_line 'openssl' "$tmp/run-bundle.out" detached-run-bundle-provider

if [ -n "${JYT_DARWIN_SDK_EXPORT:-}" ]; then
  stage=export-contained-sdk
  rm -rf "$JYT_DARWIN_SDK_EXPORT"
  if ! mv "$tmp/sdk-no-longer-at-linked-path" "$JYT_DARWIN_SDK_EXPORT" 2>/dev/null; then
    mkdir -p "$JYT_DARWIN_SDK_EXPORT"
    ./bin/subcmds/jayotee-copy-tree-preserving-links "$tmp/sdk-no-longer-at-linked-path" "$JYT_DARWIN_SDK_EXPORT"
  fi
fi

stage=complete
printf 'darwin target-contained SDK and run bundle regression ok path_scrubbed=true relocated=true signed=true aliases=symlinks linker=explicit diagnostics=staged\n'
