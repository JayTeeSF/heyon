#!/usr/bin/env sh
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

OUT=build/regression-unboxed-range-loop-llvm
rm -rf "$OUT"
mkdir -p "$OUT"

# Built by the product (`hey build --keep-ir`, which leaves llvm.ll; formerly heyc build, stage 0 deleted).
[ -x build/jyt-selfc ] || { echo 'unboxed_range_loop_llvm: build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }
./bin/jayotee build --keep-ir test/fixtures/compiler/unboxed_range_loop_llvm.jyt -o "$OUT/llvm" >"$OUT/llvm-build.out" 2>"$OUT/llvm-build.err"

"$OUT/llvm" >"$OUT/llvm.stdout" 2>"$OUT/llvm.stderr"
printf '499999500000\n60\n0\n' >"$OUT/expected"
cmp "$OUT/expected" "$OUT/llvm.stdout"
test ! -s "$OUT/llvm.stderr"

for ir in "$OUT/llvm.ll"
do
  grep -E 'icmp slt i64' "$ir" >/dev/null
  ! grep -F 'call ptr @jyt_llvm_range_until_value' "$ir" >/dev/null 2>&1
  ! grep -F 'call i64 @jyt_llvm_json_len_i64' "$ir" >/dev/null 2>&1
  ! grep -F 'call ptr @jyt_llvm_json_get_index_value' "$ir" >/dev/null 2>&1
done

! grep -F 'native-C compatibility' "$OUT/llvm-build.err" >/dev/null 2>&1

printf 'unboxed range loop LLVM regression ok values=1000000 allocations=none\n'
