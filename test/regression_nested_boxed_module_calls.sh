#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
expected="$tmp/expected.out"
printf 'true\n' > "$expected"
./bin/heyon test/fixtures/compiler/nested_boxed_module_call.hey > "$tmp/interpreter.out"
cmp "$expected" "$tmp/interpreter.out"
# The native-C lane is gone: stage0 lane retired: stage 0 deleted.
./bin/heyon build test/fixtures/compiler/nested_boxed_module_call.hey -o "$tmp/llvm" >/dev/null
"$tmp/llvm" > "$tmp/llvm.out"
cmp "$expected" "$tmp/llvm.out"
printf 'nested boxed module call regression ok interpreter=true llvm=true stage0=retired\n'
