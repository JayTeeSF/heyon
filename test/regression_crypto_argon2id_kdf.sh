#!/usr/bin/env sh
set -eu
HEY_RUN="${HEY_RUN:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)/build/jayotee}"
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
# (`hey build`) are each held to the pinned expected output. A missing product tool fails, never skips.
[ -x "$ROOT/build/jyt-selfc" ] || { echo "crypto argon2id: build/jyt-selfc is missing; run make build/jyt-selfc" >&2; exit 1; }
env JYT_ROOT="$ROOT" JYT_STDLIB_PATH="$ROOT/stdlib" JYT_COMPILER_BUILD_DIR="$ROOT/build" "$HEY_RUN" test/fixtures/compiler/crypto_argon2id_kdf.jyt > "$tmp/interpreter"
env JYT_ROOT="$ROOT" JYT_STDLIB_PATH="$ROOT/stdlib" JYT_COMPILER_BUILD_DIR="$ROOT/build" ./bin/jayotee build test/fixtures/compiler/crypto_argon2id_kdf.jyt -o "$tmp/llvm" >/dev/null
"$tmp/llvm" > "$tmp/llvm.out"
test "$(cat "$tmp/interpreter")" = true
test "$(cat "$tmp/llvm.out")" = true
printf '%s\n' 'crypto Argon2id KDF regression ok interpreter=true llvm=true stage0=retired'
