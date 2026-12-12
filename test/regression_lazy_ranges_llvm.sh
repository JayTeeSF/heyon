#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-lazy-ranges-llvm
rm -rf "$OUT"
mkdir -p "$OUT"

# The native-C lane is gone (stage0 lane retired: stage 0 deleted); the interpreter answers the pinned values in its place.
./bin/jayotee test/fixtures/compiler/lazy_ranges_llvm.jyt >"$OUT/interp.stdout" 2>"$OUT/interp.stderr"
# --keep-ir leaves llvm.ll beside the binary for the lowering checks below.
./bin/jayotee build --keep-ir test/fixtures/compiler/lazy_ranges_llvm.jyt -o "$OUT/llvm" >"$OUT/llvm-build.out" 2>"$OUT/llvm-build.err"

"$OUT/llvm" >"$OUT/llvm.stdout" 2>"$OUT/llvm.stderr"
printf '10000\n9999\n49995000\n0\n' >"$OUT/expected"
cmp "$OUT/expected" "$OUT/interp.stdout"
cmp "$OUT/expected" "$OUT/llvm.stdout"
test ! -s "$OUT/interp.stderr"
test ! -s "$OUT/llvm.stderr"
[ "$(ruby test/support/llvm_facts.rb calls "$OUT/llvm.ll" jyt_llvm_range_until_value)" -gt 0 ]
[ "$(ruby test/support/llvm_facts.rb calls "$OUT/llvm.ll" hey_llvm_collections_range_value)" -eq 0 ]
! grep -F 'native-C compatibility' "$OUT/llvm-build.err" >/dev/null 2>&1
printf 'lazy half-open range LLVM regression ok materialized=false values=10000\n'
