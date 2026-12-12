#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
tmp=$(mktemp -d)
cleanup() { rm -rf "$tmp"; }
trap cleanup EXIT HUP INT TERM
# (`hey build`) are each compared with the pinned expected output. A missing product tool fails, never skips.
[ -x "$ROOT/build/jyt-selfc" ] || { echo 'receiver chains: build/jyt-selfc is missing; run make build/jyt-selfc' >&2; exit 1; }

cat > "$tmp/expected" <<'OUT'
[{"id":1,"name":"one"},{"id":2,"name":"two"}]
2
letters: 3
OUT

./bin/jayotee test/fixtures/compiler/call_result_receiver_chains.jyt > "$tmp/interpreter"
cmp "$tmp/expected" "$tmp/interpreter"

./bin/jayotee build test/fixtures/compiler/call_result_receiver_chains.jyt -o "$tmp/llvm" >/dev/null
"$tmp/llvm" > "$tmp/llvm.out"
cmp "$tmp/expected" "$tmp/llvm.out"

printf 'call-result receiver chain regression ok calls=true literals=true properties=true interpreter=true llvm=true stage0=retired\n'
