#!/usr/bin/env sh
# The product toolchain's runtime object identity (tools/jyt_toolchain_core.jyt tc_runtime_object_identity) hashes
# the C compiler's BYTES: two same-size, same-mtime compilers must get two cached runtime objects. Formerly
# exercised through bin/heyc stage0-build and runtime/heyc.c (stage 0 deleted); now through build/jyt-toolchain
# link-ll of the product's LLVM IR. RED: the second compiler reusing the first compiler's object (count 1, not 2).
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
for tool in build/jyt-selfc build/jyt-toolchain; do
  [ -e "$tool" ] || { echo "runtime object compiler identity: $tool is missing (run make $tool)" >&2; exit 1; }
done
OUT=build/regression-runtime-object-compiler-identity
CACHE="$OUT/cache"
WRAPPER="$OUT/cc-wrapper"
rm -rf "$OUT"
mkdir -p "$CACHE"

grep -F "'compiler_sha256=' + compiler_sha" tools/jyt_toolchain_core.jyt >/dev/null \
  || { echo 'runtime object identity no longer names the compiler sha256' >&2; exit 1; }
./bin/jayotee build --keep-ir examples/hello.jyt -o "$OUT/hello-ir" >/dev/null
test -f "$OUT/hello-ir.ll"

real_cc="$(command -v "${CLANG:-clang}")"
write_wrapper() {
  marker="$1"
  cat > "$WRAPPER" <<EOF
#!/bin/sh
# compiler marker $marker
exec "$real_cc" "\$@"
EOF
  chmod +x "$WRAPPER"
}

write_wrapper A
cp "$WRAPPER" "$OUT/wrapper-a"
touch -r "$OUT/wrapper-a" "$WRAPPER"
JYT_LLVM_CC="$ROOT/$WRAPPER" JYT_RUNTIME_OBJECT_CACHE_DIR="$ROOT/$CACHE" JYT_COMPILER_BUILD_DIR="$ROOT/build" \
  ./build/jyt-toolchain link-ll "$OUT/hello-ir.ll" -o "$OUT/hello-a" >/dev/null
"$OUT/hello-a" | grep -F 'Hello, world' >/dev/null
first_count="$(find "$CACHE" -maxdepth 1 -type f -name '.hey_runtime-*.o' | wc -l | tr -d ' ')"
[ "$first_count" -eq 1 ]

write_wrapper B
[ "$(wc -c < "$WRAPPER" | tr -d ' ')" = "$(wc -c < "$OUT/wrapper-a" | tr -d ' ')" ]
touch -r "$OUT/wrapper-a" "$WRAPPER"
JYT_LLVM_CC="$ROOT/$WRAPPER" JYT_RUNTIME_OBJECT_CACHE_DIR="$ROOT/$CACHE" JYT_COMPILER_BUILD_DIR="$ROOT/build" \
  ./build/jyt-toolchain link-ll "$OUT/hello-ir.ll" -o "$OUT/hello-b" >/dev/null
"$OUT/hello-b" | grep -F 'Hello, world' >/dev/null
second_count="$(find "$CACHE" -maxdepth 1 -type f -name '.hey_runtime-*.o' | wc -l | tr -d ' ')"
[ "$second_count" -eq 2 ]

printf '%s\n' 'runtime compiler identity portability regression ok compiler_sha=true same_size=true same_mtime=true darwin_stat_portable=true'
