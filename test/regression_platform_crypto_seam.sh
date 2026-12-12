#!/usr/bin/env sh
# Compatibility gate for the platform-neutral crypto seam.
#
# SHA-256 is intentionally NOT part of the platform contract anymore: text and
# file hashing share the runtime's in-tree HeySha256 implementation. A platform
# supplies only secure random bytes and constant-time comparison. The executable
# proof of that contract is the Android NDK regression below.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

grep -F '#include JYT_RUNTIME_PLATFORM_CRYPTO_HEADER' runtime/jyt_rt_internal.h >/dev/null || {
  echo 'platform crypto seam has no target-provided header hook' >&2
  exit 1
}
if grep -F '#include <CommonCrypto/CommonDigest.h>' runtime/*.c runtime/*.h >/dev/null; then
  echo 'platform crypto seam regressed: file SHA-256 depends on CommonDigest' >&2
  exit 1
fi
grep -F 'JytSha256Ctx ctx;' runtime/pal_crypto.c >/dev/null || {
  echo 'platform crypto seam regressed: file SHA-256 is not using the in-tree implementation' >&2
  exit 1
}

exec "$ROOT/test/regression_android_platform_crypto_seam.sh"
