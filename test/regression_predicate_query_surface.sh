#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
tmp=$(mktemp -d)
cleanup() { rm -rf "$tmp"; }
trap cleanup EXIT HUP INT TERM

expected="$tmp/expected.out"
i=0
while [ "$i" -lt 24 ]; do
  printf 'true\n' >> "$expected"
  i=$((i + 1))
done

./bin/jayotee test/fixtures/compiler/predicate_query_surface.jyt > "$tmp/interpreter.out"
cmp "$expected" "$tmp/interpreter.out"

# The native-C lane is gone (stage0 lane retired: stage 0 deleted). Its own fixture's four predicates are kept
# and answered by the interpreter and the product instead of being dropped with the lane.
printf 'true\ntrue\ntrue\ntrue\n' > "$tmp/native-c-expected.out"
./bin/jayotee test/fixtures/compiler/predicate_query_native_c.jyt > "$tmp/native-c-fixture.interpreter.out"
cmp "$tmp/native-c-expected.out" "$tmp/native-c-fixture.interpreter.out"
./bin/jayotee build test/fixtures/compiler/predicate_query_native_c.jyt -o "$tmp/native-c-fixture" >/dev/null
"$tmp/native-c-fixture" > "$tmp/native-c-fixture.out"
cmp "$tmp/native-c-expected.out" "$tmp/native-c-fixture.out"

./bin/jayotee build test/fixtures/compiler/predicate_query_surface.jyt -o "$tmp/llvm" >/dev/null
"$tmp/llvm" > "$tmp/llvm.out"
cmp "$expected" "$tmp/llvm.out"

printf 'predicate query surface regression ok predicates=24 interpreter=true llvm=true stage0=retired\n'
