#!/usr/bin/env bash
# Region allocation is general, not a benchmark special case (docs/developers/regions-and-reuse.md).
# Every fixture in test/fixtures/regions/ has a twin named *_escapes.hey whose graphs outlive their scope.
#   - output is identical to the expected output (computed without regions);
#   - absence of allocation-region optimization is an explicit performance observation, not a correctness failure;
#   - its escaping twin gets no region plan and opens no region for the escaping graphs;
#   - no region outlives its scope (one that does means a fact was wrong; memory stays safe either way);
#   - leaks --atExit reports no leaked blocks (Darwin).
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
. ./test/lib/resolved_route.sh
FIX="$ROOT/test/fixtures/regions"
OUT="${BUILD_DIR:-$ROOT/build/gate-regions-corpus}"
failures=0
performance_observations=0
red() { printf 'RED: %s\n' "$*"; failures=$((failures + 1)); }
record_performance() {
  printf 'PERFORMANCE OBSERVATION: %s (no speed win claimed)\n' "$*"
  performance_observations=$((performance_observations + 1))
}
check_region_observations() {
  local name=$1 plans=$2 opened=$3 outlived=$4 promotes=${5:-0}
  if [[ ! "$plans" =~ ^[0-9]+$ || ! "$opened" =~ ^[0-9]+$ || ! "$outlived" =~ ^[0-9]+$ ]]; then
    red "$name: missing or malformed region statistics"
    return
  fi
  [ "$outlived" = 0 ] || red "$name: $outlived regions outlived their scope"
  case "$name" in
    *_escapes) [ "$plans" = 0 ] || [ "$promotes" -ge "$plans" ] || red "$name: escaping graphs got $plans unpromoted region plans" ;;
    *) { [ "$plans" -gt 0 ] && [ "$opened" -gt 0 ]; } || record_performance "$name: no allocation-region optimization (plans=$plans opened=$opened)" ;;
  esac
}
check_region_memory() {
  local name=$1 status=$2 counts=$3
  [ "$status" -eq 0 ] || red "$name: leaks exited $status"
  [ "$counts" = '0 0' ] || red "$name: leaks count/bytes are ${counts:-missing}"
}
region_leak_counts() {
  sed -n 's/^Process [0-9]*: \([0-9]*\) leaks\{0,1\} for \([0-9]*\) total leaked bytes\.$/\1 \2/p' "$@"
}
policy_self_test() {
  [ "$(printf 'Process 7: 0 leaks for 0 total leaked bytes.\n' | region_leak_counts)" = '0 0' ] || return 1
  [ "$(printf 'Process 7: 1 leak for 8 total leaked bytes.\n' | region_leak_counts)" = '1 8' ] || return 1
  ( failures=0; performance_observations=0; check_region_observations ordinary 0 0 0;
    [ "$failures" -eq 0 ] && [ "$performance_observations" -eq 1 ] ) >/dev/null || return 1
  ( failures=0; performance_observations=0; check_region_observations ordinary_escapes 1 1 0;
    [ "$failures" -eq 1 ] && [ "$performance_observations" -eq 0 ] ) >/dev/null || return 1
  ( failures=0; performance_observations=0; check_region_observations ordinary 1 1 1;
    [ "$failures" -eq 1 ] && [ "$performance_observations" -eq 0 ] ) >/dev/null || return 1
  ( failures=0; check_region_memory ordinary 0 '1 8'; [ "$failures" -eq 1 ] ) >/dev/null || return 1
  ( failures=0; check_region_memory ordinary 1 '0 0'; [ "$failures" -eq 1 ] ) >/dev/null || return 1
  ( failures=0; check_region_memory ordinary 0 ''; [ "$failures" -eq 1 ] ) >/dev/null || return 1
  ( failures=0; check_region_memory ordinary 0 '0 0'; [ "$failures" -eq 0 ] ) >/dev/null || return 1
}
policy_self_test || { echo 'gate_regions_corpus: policy controls RED'; exit 1; }
if [[ "${1:-}" == --policy-self-test ]]; then
  echo 'gate_regions_corpus: policy controls PASS synthetic-only absence=PERFORMANCE escape/scope/leaks=RED'
  exit 0
fi
rm -rf "$OUT"; mkdir -p "$OUT"

for src in "$FIX"/*.hey; do
  name=$(basename "$src" .hey)
  dir="$OUT/$name"
  resolved_build "$src" "$dir" > /dev/null 2>&1 || { red "$name: build refused: $(grep -o 'error: .*' "$dir/build.log" | head -1)"; continue; }
  HEY_REGION_STATS=1 "$dir/app" > "$dir/out" 2> "$dir/err" || { red "$name: exit status $?"; continue; }
  cmp -s "$FIX/$name.expected" "$dir/out" || { red "$name: output differs"; diff "$FIX/$name.expected" "$dir/out" | head -4; continue; }
  read -r plans promotes < <(ruby -e '
    ll = File.read(ARGV[0])
    u0 = ll.scan(/define [^\n]*@hey_(?:fn|entry)_u0_[^\n]*\{\n(.*?)\n\}/m).map(&:first).join("\n")
    puts "#{u0.scan(/call ptr @hey_region_push/).size} #{u0.scan(/call ptr @hey_llvm_region_promote_value/).size}"
  ' "$dir/program.ll")
  opened=$(sed -n 's/^hey-region-stats opened=\([0-9]*\) .*/\1/p' "$dir/err")
  outlived=$(sed -n 's/^hey-region-stats .*outlived=\([0-9]*\).*/\1/p' "$dir/err")
  check_region_observations "$name" "$plans" "$opened" "$outlived" "$promotes"
  if [ "$(uname -s)" = Darwin ]; then
    leaks_status=0
    leaks --atExit -- "$dir/app" > "$dir/leaks.out" 2> "$dir/leaks.err" || leaks_status=$?
    counts=$(region_leak_counts "$dir/leaks.out" "$dir/leaks.err")
    check_region_memory "$name" "$leaks_status" "$counts"
  fi
  printf 'checked: %s plans=%s opened=%s outlived=%s\n' "$name" "$plans" "$opened" "$outlived"
done
[ "$failures" -eq 0 ] || { echo "gate_regions_corpus: $failures RED"; exit 1; }
echo "gate_regions_corpus: PASS correctness=output,escape,scope,leaks performance_observations=$performance_observations"
