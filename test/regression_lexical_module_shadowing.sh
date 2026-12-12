#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
tmp=$(mktemp -d)
cleanup() { rm -rf "$tmp"; }
trap cleanup EXIT HUP INT TERM

cat > "$tmp/expected" <<'OUT'
{"ok":true,"value":"local"}
local-version
{"ok":true,"value":"module"}
true
OUT

./bin/jayotee test/fixtures/compiler/lexical_module_shadowing.jyt > "$tmp/interpreter"
cmp "$tmp/expected" "$tmp/interpreter"

# The native-C lane is gone: stage0 lane retired: stage 0 deleted.
./bin/jayotee build test/fixtures/compiler/lexical_module_shadowing.jyt -o "$tmp/llvm" >/dev/null
"$tmp/llvm" > "$tmp/llvm.out"
cmp "$tmp/expected" "$tmp/llvm.out"

printf 'lexical module shadowing regression ok locals_win=true modules_unshadowed=true interpreter=true llvm=true stage0=retired\n'
