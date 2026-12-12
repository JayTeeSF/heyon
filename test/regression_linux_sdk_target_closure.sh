#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

if [ "$(uname -s)" != Linux ] || [ "$(uname -m)" != x86_64 ]; then
  echo 'linux target-contained SDK regression skipped: requires Linux x86_64'
  exit 0
fi

make --no-print-directory package-tool >/dev/null

tmp=$(mktemp -d)
if [ "${HEY_KEEP_TMP:-0}" = 1 ]; then
  echo "target closure temp=$tmp" >&2
else
  trap 'rm -rf "$tmp"' EXIT HUP INT TERM
fi

toolchain="$tmp/toolchain"
sysroot="$tmp/sysroot"
native="$tmp/native"
sdk="$tmp/sdk"
relocated="$tmp/relocated-sdk"
run_bundle="$tmp/run-bundle"
mkdir -p "$toolchain/bin" "$toolchain/lib/clang" "$sysroot" "$native"

clang_path=$(command -v clang)
lld_path=$(command -v ld.lld)
[ -n "$clang_path" ] || { echo 'target closure requires clang' >&2; exit 1; }
[ -n "$lld_path" ] || { echo 'target closure requires ld.lld' >&2; exit 1; }
clang_path=$(readlink -f "$clang_path" 2>/dev/null || printf '%s' "$clang_path")
lld_path=$(readlink -f "$lld_path" 2>/dev/null || printf '%s' "$lld_path")
resource_dir=$($clang_path --print-resource-dir)
cp "$clang_path" "$toolchain/bin/clang"
cp "$lld_path" "$toolchain/bin/ld.lld"
ln -sf ld.lld "$toolchain/bin/ld"
cp -a "$(dirname "$resource_dir")/." "$toolchain/lib/clang/"
chmod +x "$toolchain/bin/clang" "$toolchain/bin/ld.lld"

copy_sysroot_path() {
  source_path=$1
  [ -e "$source_path" ] || [ -L "$source_path" ] || return 1
  destination="$sysroot$source_path"
  mkdir -p "$(dirname "$destination")"
  cp -L "$source_path" "$destination"
  resolved=$(readlink -f "$source_path" 2>/dev/null || printf '%s' "$source_path")
  if [ "$resolved" != "$source_path" ]; then
    resolved_destination="$sysroot$resolved"
    mkdir -p "$(dirname "$resolved_destination")"
    cp -L "$resolved" "$resolved_destination"
  fi
  case "$source_path" in
    /usr/lib/x86_64-linux-gnu/*)
      alt_path="/lib/x86_64-linux-gnu/${source_path##*/}"
      if [ -e "$alt_path" ] || [ -L "$alt_path" ]; then
        mkdir -p "$sysroot/lib/x86_64-linux-gnu"
        cp -L "$alt_path" "$sysroot$alt_path"
      fi
      ;;
    /lib/x86_64-linux-gnu/*)
      alt_path="/usr/lib/x86_64-linux-gnu/${source_path##*/}"
      if [ -e "$alt_path" ] || [ -L "$alt_path" ]; then
        mkdir -p "$sysroot/usr/lib/x86_64-linux-gnu"
        cp -L "$alt_path" "$sysroot$alt_path"
      fi
      ;;
  esac
}

copy_compiler_file() {
  name=$1
  path=$($clang_path -print-file-name="$name")
  [ "$path" != "$name" ] || { echo "clang could not locate $name" >&2; exit 1; }
  copy_sysroot_path "$path"
}

# glibc >= 2.34 merged libpthread into libc, so libpthread_nonshared.a may not exist; stage it only when the host ships it.
copy_compiler_file_if_present() {
  name=$1
  path=$($clang_path -print-file-name="$name")
  [ "$path" != "$name" ] || { echo "skipping $name (not shipped by this libc; glibc >= 2.34 merged libpthread into libc)" >&2; return 0; }
  copy_sysroot_path "$path"
}

for name in \
  crt1.o Scrt1.o crti.o crtn.o crtbegin.o crtbeginS.o crtend.o crtendS.o \
  libc.so libc.so.6 libc_nonshared.a libgcc.a libgcc_eh.a libgcc_s.so libgcc_s.so.1 \
  libpthread.a libssl.so libssl.so.3 libcrypto.so libcrypto.so.3 \
  libz.so.1 libzstd.so.1
 do
  copy_compiler_file "$name"
 done
for optional_lib in \
  libpthread_nonshared.a \
  libm.so libm.so.6 libmvec.so.1 libmvec_nonshared.a \
  libdl.a libdl.so libdl.so.2
 do
  copy_compiler_file_if_present "$optional_lib"
 done

loader=$($clang_path -print-file-name=ld-linux-x86-64.so.2)
if [ "$loader" = ld-linux-x86-64.so.2 ]; then
  loader=/lib64/ld-linux-x86-64.so.2
fi
copy_sysroot_path "$loader"
if [ -e /lib64/ld-linux-x86-64.so.2 ] || [ -L /lib64/ld-linux-x86-64.so.2 ]; then
  mkdir -p "$sysroot/lib64"
  cp -L /lib64/ld-linux-x86-64.so.2 "$sysroot/lib64/ld-linux-x86-64.so.2"
fi

copy_native_library() {
  name=$1
  path=$($clang_path -print-file-name="$name")
  [ "$path" != "$name" ] || { echo "clang could not locate native library $name" >&2; exit 1; }
  cp -L "$path" "$native/"
  resolved=$(readlink -f "$path" 2>/dev/null || printf '%s' "$path")
  if [ "$resolved" != "$path" ]; then
    cp -L "$resolved" "$native/"
  fi
}

for name in libssl.so libssl.so.3 libcrypto.so libcrypto.so.3 libz.so.1 libzstd.so.1
 do
  copy_native_library "$name"
 done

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
  --target linux-x64 \
  --toolchain-root "$toolchain" \
  --sysroot-root "$sysroot" \
  --native-root "$native" >"$tmp/stage.out"

mv "$sdk" "$relocated"

env PATH=/nonexistent HOME="$tmp" \
  "$relocated/libexec/jyt/jyt-toolchain" toolchain >"$tmp/toolchain.out"
grep -x 'compiler_toolchain_contained=ready' "$tmp/toolchain.out" >/dev/null
grep -x 'target_sysroot_contained=ready' "$tmp/toolchain.out" >/dev/null
grep -x 'native_libraries_contained=ready' "$tmp/toolchain.out" >/dev/null
grep -x 'self_contained_sdk=ready' "$tmp/toolchain.out" >/dev/null

mkdir -p "$tmp/app"
(
  cd "$tmp/app"
  env \
    -u JYT_ROOT \
    -u HEY_STDLIB_HEYC \
    -u HEY_SELFC_SEED_COMPILER \
    -u JYT_STDLIB_PATH \
    -u JYT_RUN_CACHE_DIR \
    PATH=/nonexistent \
    LD_LIBRARY_PATH=/nonexistent \
    HOME="$tmp" \
    "$relocated/bin/jayotee-selfc" \
      "$ROOT/test/fixtures/compiler/sdk_native_crypto_tls_app.jyt" \
      -o "$tmp/app/hello" >/dev/null
)

env PATH=/nonexistent LD_LIBRARY_PATH=/nonexistent HOME="$tmp" \
  "$tmp/app/hello" | grep -x 'openssl' >/dev/null
readelf -d "$tmp/app/hello" >"$tmp/app.ldd"
grep "$relocated/lib/hey/native" "$tmp/app.ldd" >/dev/null
grep '\$ORIGIN/../lib/hey/native' "$tmp/app.ldd" >/dev/null

./bin/jayotee tools/jyt_dist_stage.jyt \
  --kind run \
  --dest "$run_bundle" \
  --app "$tmp/app/hello" \
  --name hello \
  --target linux-x64 \
  --native-root "$relocated/lib/hey/native" >"$tmp/run-stage.out"

mv "$relocated" "$tmp/sdk-no-longer-at-linked-path"
env PATH=/nonexistent LD_LIBRARY_PATH=/nonexistent HOME="$tmp" \
  "$run_bundle/bin/hello" | grep -x 'openssl' >/dev/null
readelf -d "$run_bundle/bin/hello" >"$tmp/run.ldd"
grep '\$ORIGIN/../lib/hey/native' "$tmp/run.ldd" >/dev/null
grep -x 'bundled_native_libraries=true' "$run_bundle/lib/hey/toolchain/STATUS.md" >/dev/null

if [ -n "${JYT_LINUX_SDK_EXPORT:-}" ]; then
  export_parent=$(dirname "$JYT_LINUX_SDK_EXPORT")
  mkdir -p "$export_parent"
  rm -rf "$JYT_LINUX_SDK_EXPORT"
  if ! mv "$tmp/sdk-no-longer-at-linked-path" "$JYT_LINUX_SDK_EXPORT" 2>/dev/null; then
    cp -a "$tmp/sdk-no-longer-at-linked-path" "$JYT_LINUX_SDK_EXPORT"
  fi
fi

printf 'linux target-contained SDK and run bundle regression ok path_scrubbed=true relocated=true\n'
