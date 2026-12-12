#!/usr/bin/env sh
# Android must be able to compile the shared Hey runtime without pretending to
# be Apple and without importing OpenSSL. The platform seam owns only secure
# random and constant-time compare; SHA-256 stays in-tree.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

OUT="${BUILD_DIR:-$ROOT/build/regression-android-platform-crypto-seam}"
rm -rf "$OUT"
mkdir -p "$OUT/include"

CLANG="${JYT_ANDROID_CLANG:-}"
TARGET="${HEY_ANDROID_TARGET:-aarch64-linux-android35}"
if [ -z "$CLANG" ]; then
  for candidate in \
    "$HOME/Library/Android/sdk/ndk/"*/toolchains/llvm/prebuilt/darwin-x86_64/bin/clang \
    "${ANDROID_NDK_ROOT:-/nonexistent}/toolchains/llvm/prebuilt/linux-x86_64/bin/clang"; do
    [ -x "$candidate" ] && CLANG="$candidate"
  done
fi
if [ -z "$CLANG" ] || [ ! -x "$CLANG" ]; then
  echo "regression_android_platform_crypto_seam: NOT-MEASURED no Android NDK clang"
  exit 0
fi

cat > "$OUT/include/hey_runtime_platform_crypto_fixture.h" <<'EOF'
#ifndef HEY_RUNTIME_PLATFORM_CRYPTO_FIXTURE_H
#define HEY_RUNTIME_PLATFORM_CRYPTO_FIXTURE_H
#include <stddef.h>
int jyt_runtime_platform_random_bytes(unsigned char *out, size_t length);
int jyt_runtime_platform_constant_time_bcmp(const void *left, const void *right, size_t length);
#endif
EOF

env -u CPATH -u C_INCLUDE_PATH -u CPLUS_INCLUDE_PATH -u OBJC_INCLUDE_PATH \
    -u LIBRARY_PATH -u CPPFLAGS -u CFLAGS -u CXXFLAGS -u LDFLAGS -u SDKROOT \
  "$CLANG" --target="$TARGET" -std=c11 -DHEY_RUNTIME_TEST_HOOKS=1 -O1 -fPIC -pthread -Wall -Wextra -Werror \
  -DHEY_VERSION='"android-platform-crypto-gate"' \
  -DHEY_RUNTIME_NO_TLS_CLIENT=1 -DHEY_RUNTIME_NO_TLS_SERVER=1 \
  -DHEY_RUNTIME_NO_AEAD=1 -DHEY_RUNTIME_NO_PASSWORD_KDF=1 \
  -DHEY_RUNTIME_PLATFORM_CRYPTO=1 \
  -DHEY_RUNTIME_PLATFORM_CRYPTO_HEADER='"hey_runtime_platform_crypto_fixture.h"' \
  -I"$OUT/include" -Iruntime -Icompiler/generated \
  -MMD -MF "$OUT/runtime.d" -c runtime/jyt_runtime_bundle.c -o "$OUT/runtime.o"

tr ' \\' '\n\n' < "$OUT/runtime.d" | grep -Ei 'CommonCrypto|openssl' > "$OUT/foreign-headers.txt" || true
if [ -s "$OUT/foreign-headers.txt" ]; then
  echo "regression_android_platform_crypto_seam: RED: foreign crypto headers entered Android runtime:" >&2
  cat "$OUT/foreign-headers.txt" >&2
  exit 1
fi

NM="$(dirname "$CLANG")/llvm-nm"
bad=$("$NM" -u "$OUT/runtime.o" 2>/dev/null | awk '{print $NF}' |
  grep -E '^(CC_|CCKeyDerivation|CCRandom|timingsafe_bcmp|BIO_|CRYPTO_|ERR_|EVP_|OPENSSL|OSSL_|PKCS5_|RAND_|SSL_|TLS_)' || true)
if [ -n "$bad" ]; then
  echo "regression_android_platform_crypto_seam: RED: Apple/OpenSSL symbols remain:" >&2
  printf '%s\n' "$bad" >&2
  exit 1
fi

"$NM" -u "$OUT/runtime.o" | grep -q 'jyt_runtime_platform_random_bytes' ||
  { echo "regression_android_platform_crypto_seam: RED: neutral random provider is not used" >&2; exit 1; }
"$NM" -u "$OUT/runtime.o" | grep -q 'jyt_runtime_platform_constant_time_bcmp' ||
  { echo "regression_android_platform_crypto_seam: RED: neutral constant-time compare provider is not used" >&2; exit 1; }
"$NM" "$OUT/runtime.o" | grep -Eq ' [Tt] jyt_crypto_pbkdf2_sha256_portable$' ||
  { echo "regression_android_platform_crypto_seam: RED: portable PBKDF2 helper is not compiled into Android runtime" >&2; exit 1; }

echo "android_platform_crypto_seam=PASS target=$TARGET pbkdf2=portable"
