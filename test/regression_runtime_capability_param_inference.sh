#!/usr/bin/env sh
set -eu
HEY_RUN="${HEY_RUN:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)/build/jayotee}"
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
# Interpreter and product lanes, each against the pinned answer. stage0 lane retired: stage 0 deleted (the native-C
[ -x build/jyt-selfc ] || { echo 'runtime_capability_param_inference: build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }
FIXTURE=test/fixtures/compiler/runtime_capability_param_inference.jyt
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
expected='runtime_capability_param_inference=true'
"$HEY_RUN" "$FIXTURE" > "$tmp/interpreter"
./bin/jayotee build "$FIXTURE" -o "$tmp/llvm" >/dev/null
"$tmp/llvm" > "$tmp/llvm.out"
for output in "$tmp/interpreter" "$tmp/llvm.out"; do
  test "$(cat "$output")" = "$expected"
done
printf '%s\n' 'runtime capability parameter inference regression ok crypto=true sync=true annotation_free=true interpreter=true llvm=true'
