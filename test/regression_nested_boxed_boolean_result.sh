#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
printf 'true\ntrue\n' > "$tmp/expected.out"
./bin/heyon test/fixtures/compiler/nested_boxed_boolean_result.hey > "$tmp/interpreter.out"
cmp "$tmp/expected.out" "$tmp/interpreter.out"
# The native-C lane is gone: stage0 lane retired: stage 0 deleted.
./bin/heyon build test/fixtures/compiler/nested_boxed_boolean_result.hey -o "$tmp/llvm" >/dev/null
"$tmp/llvm" > "$tmp/llvm.out"
cmp "$tmp/expected.out" "$tmp/llvm.out"
printf 'nested boxed boolean result regression ok interpreter=true llvm=true stage0=retired\n'
