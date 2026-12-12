#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-unified-io-product-lanes
rm -rf "$OUT"
mkdir -p "$OUT"
./bin/jayotee specs/language/933_unified_io_handle_model.jyt >"$OUT/source.out"
./bin/subcmds/jayotee-selfc \
  specs/language/933_unified_io_handle_model.jyt \
  -o "$OUT/llvm-app" >"$OUT/llvm-build.log" 2>&1
"$OUT/llvm-app" >"$OUT/llvm.out"
cmp "$OUT/source.out" "$OUT/llvm.out"
test "$(grep -c '^true$' "$OUT/llvm.out")" -eq 9
printf 'unified IO handles product lanes regression ok\n'
