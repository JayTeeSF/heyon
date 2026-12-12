#!/usr/bin/env sh
set -eu
HEY_RUN="${HEY_RUN:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)/build/jayotee}"
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
# Interpreter and product lanes, each against the pinned answer. stage0 lane retired: stage 0 deleted (the native-C
[ -x build/jyt-selfc ] || { echo "$0: build/jyt-selfc is missing (run make build/jyt-selfc)" >&2; exit 1; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
expected='vss_blind_sync=true'
"$HEY_RUN" test/fixtures/compiler/vss_blind_sync_contract.jyt > "$tmp/interpreter"
./bin/jayotee build test/fixtures/compiler/vss_blind_sync_contract.jyt -o "$tmp/llvm" >/dev/null
"$tmp/llvm" > "$tmp/llvm.out"
for output in "$tmp/interpreter" "$tmp/llvm.out"; do
  test "$(cat "$output")" = "$expected"
done
printf '%s\n' 'VSS blind sync contract ok ciphertext_only=true metadata_merge=true client_decrypt=true interpreter=true llvm=true'
