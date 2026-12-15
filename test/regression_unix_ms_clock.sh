#!/usr/bin/env sh
set -eu
HEY_RUN="${HEY_RUN:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)/build/heyon}"
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
# Interpreter and product lanes, each against the pinned answer. stage0 lane retired: stage 0 deleted (the native-C
[ -x build/hey-selfc ] || { echo "$0: build/hey-selfc is missing (run make build/hey-selfc)" >&2; exit 1; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
expected='unix_ms=true'
"$HEY_RUN" test/fixtures/compiler/unix_ms_clock.hey > "$tmp/interpreter"
./bin/heyon build test/fixtures/compiler/unix_ms_clock.hey -o "$tmp/llvm" >/dev/null
"$tmp/llvm" > "$tmp/llvm.out"
for output in "$tmp/interpreter" "$tmp/llvm.out"; do
  test "$(cat "$output")" = "$expected"
done
printf '%s\n' 'unix millisecond clock regression ok epoch=true interpreter=true llvm=true'
