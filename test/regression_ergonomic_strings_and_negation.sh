#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
# stage0 lane retired: stage 0 deleted (with it the stage-0 typed-IR dump check). The interpreter (proved by its lane
# receipt) and the product compiler (`hey build`) are each compared with the pinned expected output.
[ -x "$ROOT/build/jyt-selfc" ] || { echo 'ergonomic strings: build/jyt-selfc is missing; run make build/jyt-selfc' >&2; exit 1; }
cat > "$tmp/expected.out" <<'OUT'
raw 'single' "double" #{name}
hello Ada "quoted"
paired Ada [nested]
profile=Ada
nested=Grace
alpha
  beta Ada
raw #{name} "quoted"
true
false
true
OUT

./bin/jayotee test/fixtures/compiler/ergonomic_strings_and_negation.jyt > "$tmp/interpreter.out"
cmp "$tmp/expected.out" "$tmp/interpreter.out"

./bin/jayotee build test/fixtures/compiler/ergonomic_strings_and_negation.jyt -o "$tmp/llvm" >/dev/null
"$tmp/llvm" > "$tmp/llvm.out"
cmp "$tmp/expected.out" "$tmp/llvm.out"

printf 'ergonomic strings and negation regression ok interpreter=true llvm=true stage0=retired fixed_point_gate=external\n'
