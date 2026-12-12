#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT="${BUILD_DIR:-$ROOT/build/regression-crypto-pbkdf2-portable}"
rm -rf "$OUT"
mkdir -p "$OUT"

cat > "$OUT/pbkdf2_vector.c" <<'EOF'
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern int jyt_crypto_pbkdf2_sha256_portable(
    const unsigned char *password, size_t password_len,
    const unsigned char *salt, size_t salt_len,
    unsigned int iterations, unsigned char *out, size_t out_len);

static int check(unsigned int iterations, const unsigned char expected[32]) {
  const unsigned char password[] = "password";
  const unsigned char salt[] = "salt";
  unsigned char out[32];
  if (!jyt_crypto_pbkdf2_sha256_portable(password, 8, salt, 4, iterations, out, sizeof(out))) return 0;
  return memcmp(out, expected, sizeof(out)) == 0;
}

int main(void) {
  static const unsigned char v1[32] = {
    0x12,0x0f,0xb6,0xcf,0xfc,0xf8,0xb3,0x2c,0x43,0xe7,0x22,0x52,0x56,0xc4,0xf8,0x37,
    0xa8,0x65,0x48,0xc9,0x2c,0xcc,0x35,0x48,0x08,0x05,0x98,0x7c,0xb7,0x0b,0xe1,0x7b};
  static const unsigned char v2[32] = {
    0xae,0x4d,0x0c,0x95,0xaf,0x6b,0x46,0xd3,0x2d,0x0a,0xdf,0xf9,0x28,0xf0,0x6d,0xd0,
    0x2a,0x30,0x3f,0x8e,0xf3,0xc2,0x51,0xdf,0xd6,0xe2,0xd8,0x5a,0x95,0x47,0x4c,0x43};
  static const unsigned char v4096[32] = {
    0xc5,0xe4,0x78,0xd5,0x92,0x88,0xc8,0x41,0xaa,0x53,0x0d,0xb6,0x84,0x5c,0x4c,0x8d,
    0x96,0x28,0x93,0xa0,0x01,0xce,0x4e,0x11,0xa4,0x96,0x38,0x73,0xaa,0x98,0x13,0x4a};
  if (!check(1, v1) || !check(2, v2) || !check(4096, v4096)) return 1;
  puts("portable_pbkdf2_sha256=PASS vectors=1,2,4096");
  return 0;
}
EOF

OPENSSL_PREFIX="$("$ROOT/bin/subcmds/jayotee-openssl-flags" prefix 2>/dev/null || true)"
SSL_INC=''
SSL_LIB=''
if [ -n "$OPENSSL_PREFIX" ]; then
  SSL_INC="-I$OPENSSL_PREFIX/include"
  SSL_LIB="-L$OPENSSL_PREFIX/lib"
fi
if [ -f "$ROOT/build/jyt_runtime.o" ]; then
  RT_OBJ="$ROOT/build/jyt_runtime.o"
else
  # shellcheck disable=SC2086
  cc -O1 -w -std=c11 -DHEY_RUNTIME_TEST_HOOKS=1 -pthread $SSL_INC -DHEY_VERSION='"pbkdf2-test"' -Iruntime -c runtime/jyt_runtime_bundle.c -o "$OUT/hey_runtime.o"
  RT_OBJ="$OUT/hey_runtime.o"
fi
cc -O1 -Wall -Wextra -Werror -std=c11 -DHEY_RUNTIME_TEST_HOOKS=1 -c "$OUT/pbkdf2_vector.c" -o "$OUT/pbkdf2_vector.o"
# shellcheck disable=SC2086
cc -pthread "$OUT/pbkdf2_vector.o" "$RT_OBJ" $SSL_LIB -lssl -lcrypto $(sh "$ROOT/tools/native_link_libs.sh") -o "$OUT/pbkdf2_vector"
"$OUT/pbkdf2_vector"
printf 'crypto pbkdf2 portable regression ok\n'
