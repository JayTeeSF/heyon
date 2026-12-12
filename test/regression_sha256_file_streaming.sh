#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
OUT=build/regression-sha256-file-streaming
rm -rf "$OUT"
mkdir -p "$OUT"
dd if=/dev/zero of="$OUT/large.bin" bs=1M count=128 status=none
expected=$(sha256sum "$OUT/large.bin" | awk '{print $1}')

# stage0 lane retired: stage 0 deleted (the legacy native-C bootstrap lane). The product answers the digest the
# host's sha256sum computed. RED: a different digest.
[ -x build/jyt-selfc ] || { echo 'sha256_file_streaming: build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }
./bin/jayotee build test/fixtures/compiler/sha256_large_file.jyt -o "$OUT/llvm" >/dev/null
for executable in "$OUT/llvm"; do
  actual=$(timeout 30 "$executable" "$OUT/large.bin")
  test "$actual" = "$expected"
done

grep -F 'JytSha256Ctx ctx;' runtime/pal_crypto.c >/dev/null
grep -F 'jyt_sha256_update(&ctx, buf, n)' runtime/pal_crypto.c >/dev/null
grep -F 'fread(buf, 1, 1024 * 1024, in)' runtime/pal_crypto.c >/dev/null
printf 'sha256 file streaming regression ok bytes=134217728 llvm=true target_neutral_sha256=true bounded_buffer=true\n'
