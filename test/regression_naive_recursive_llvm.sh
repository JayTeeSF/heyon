#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
. "$ROOT/test/lib/a2a_symbol.sh"
OUT=build/regression-naive-recursive-llvm
rm -rf "$OUT"
mkdir -p "$OUT"

./bin/jayotee build --receipt --keep-ir \
  test/fixtures/compiler/naive_recursive_llvm.jyt \
  -o "$OUT/app" >"$OUT/build.out" 2>"$OUT/build.err"
"$OUT/app" 35 >"$OUT/stdout" 2>"$OUT/stderr"
printf '9227465\n' >"$OUT/expected"
cmp "$OUT/expected" "$OUT/stdout"
test ! -s "$OUT/stderr"

./build/jyt-selfc \
  test/fixtures/compiler/naive_recursive_llvm.jyt \
  --emit-hir -o "$OUT/program.hir" >/dev/null
./build/jyt-selfc \
  test/fixtures/compiler/naive_recursive_llvm.jyt \
  --emit-mir -o "$OUT/program.mir" >/dev/null

FIB_CALL_PAT="$(ruby -rjson -e '
  hir = JSON.parse(File.read(ARGV[0]))
  doc = JSON.parse(File.read(ARGV[1]))
  name = ARGV[2]
  targets = doc["targets"] || []
  orig = targets.find { |t| (t["export_name"] || t["name"]) == name }
  orig_id = orig && orig["target"]
  if orig_id.nil?
    ht = (hir["targets"] || []).find { |t| (t["export_name"] || t["name"]) == name }
    orig_id = { "unit" => ht.dig("target", "unit_id"), "id" => ht.dig("target", "function_id") } if ht
  end
  abort("missing target #{name}") unless orig_id
  syms = []
  syms << orig["symbol"] if orig && orig["symbol"]
  (doc["functions"] || []).each do |f|
    if f["worker_of"] == orig_id || f["target"] == orig_id
      wt = targets.find { |t| t["target"] == f["target"] }
      syms << wt["symbol"] if wt && wt["symbol"]
    end
  end
  syms.uniq!
  abort("missing MIR symbols for #{name}") if syms.empty?
  puts syms.join("|")
' "$OUT/program.hir" "$OUT/program.mir" fibonacci_naive)"
awk -v pat="^define (linkonce_odr )?(i64|ptr) @(${FIB_CALL_PAT})[(]" '
  $0 ~ pat {inside=1}
  inside {print}
  inside && /^}/ {exit}
' "$OUT/app.ll" >"$OUT/fibonacci.ll"

test "$(grep -Ec "call (i64|ptr) @(${FIB_CALL_PAT})\(" "$OUT/fibonacci.ll")" -eq 2
! grep -E "musttail call (i64|ptr) @(${FIB_CALL_PAT})\(" "$OUT/fibonacci.ll" >/dev/null 2>&1

grep -x 'selfhost_consumer=hey-llvm-text' "$OUT/build.out" >/dev/null
grep -x 'selfhost_output_backend=llvm' "$OUT/build.out" >/dev/null
! grep -F 'native-C compatibility' "$OUT/build.err" >/dev/null 2>&1

grep -F '"format":"hey-hir-artifact"' "$OUT/program.hir" >/dev/null
grep -F '"fibonacci_naive"' "$OUT/program.hir" >/dev/null
grep -F '"format":"hey-mir-artifact"' "$OUT/program.mir" >/dev/null

# Ordinary and proven tail recursion are companion contracts: a fix for one may not weaken the other.
test/regression_self_tail_call_llvm.sh >"$OUT/self-tail.out"
grep -F 'self tail call MIR elimination regression ok' "$OUT/self-tail.out" >/dev/null

printf 'naive recursive LLVM regression ok input=35 result=9227465 normal_calls=2 musttail_preserved=true\n'
