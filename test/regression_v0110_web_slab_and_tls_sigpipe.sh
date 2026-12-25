#!/usr/bin/env bash
# Regression gate for Heyon v0.1.10 runtime fixes:
#   - HeyWebShardConn lazy 16->32->64->128 growth + HEY_SHARD_INLINE_IN=1024 (-4.3 MiB)
#   - 16 KiB HeySmallPage + 3-level 48-bit radix hey_small_map + pool/region slab trim (-1.0 to -1.5 MiB)
#   - Non-throwing hey_web_format_response_headers_nothrow + 0/1-header parse fastpath
#   - Plain Tls.connect / Tls.accept process-wide SIGPIPE SIG_IGN + SO_NOSIGPIPE
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

CC_BIN="${CC:-cc}"
UNAME_S="$(uname -s)"
TLS_CFLAGS=""
TLS_LIBS=""
LOADER_LIBS=""

if [ "$UNAME_S" = "Darwin" ]; then
  for d in /opt/homebrew/opt/openssl@3 /usr/local/opt/openssl@3; do
    if [ -f "$d/include/openssl/ssl.h" ]; then
      TLS_CFLAGS="-I$d/include"
      TLS_LIBS="-L$d/lib -Wl,-rpath,$d/lib -lssl -lcrypto -framework Network -framework Security -framework CoreFoundation"
      break
    fi
  done
  if [ -z "$TLS_LIBS" ]; then
    TLS_LIBS="-framework Network -framework Security -framework CoreFoundation"
  fi
elif [ "$UNAME_S" = "Linux" ]; then
  LOADER_LIBS="-ldl -lm"
fi

OUT="$(mktemp -d "${TMPDIR:-/tmp}/v0110-rt-gate.XXXXXX")"
trap 'rm -rf "$OUT"' EXIT

COMMON_FLAGS="-Wall -Wextra -Werror -std=c11 -pthread -DHEY_RUNTIME_TEST_HOOKS=1 -DHEY_VERSION=\"0.1.10\" -Iruntime"
SRC="test/runtime/v0110_web_slab_and_tls_sigpipe_test.c"

# shellcheck disable=SC2086
$CC_BIN -O2 -g $COMMON_FLAGS $TLS_CFLAGS "$SRC" $TLS_LIBS $LOADER_LIBS -o "$OUT/rt_32b"
"$OUT/rt_32b"

# shellcheck disable=SC2086
$CC_BIN -O2 -g -DHEY_VALUE_LAYOUT_COMPACT16 $COMMON_FLAGS $TLS_CFLAGS "$SRC" $TLS_LIBS $LOADER_LIBS -o "$OUT/rt_c16"
"$OUT/rt_c16"

ASAN_OPTS="detect_leaks=0"
# shellcheck disable=SC2086
$CC_BIN -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer \
  $COMMON_FLAGS $TLS_CFLAGS "$SRC" $TLS_LIBS $LOADER_LIBS -o "$OUT/rt_asan"
ASAN_OPTIONS="$ASAN_OPTS" "$OUT/rt_asan" > "$OUT/asan.out" 2> "$OUT/asan.err" \
  || { cat "$OUT/asan.out" "$OUT/asan.err" >&2; exit 1; }
cat "$OUT/asan.out"
! grep -Eq "ERROR: AddressSanitizer|runtime error:" "$OUT/asan.err" || { cat "$OUT/asan.err" >&2; exit 1; }

echo "regression_v0110_web_slab_and_tls_sigpipe: PASS"
