#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-script-startup-benchmark
./libexec/perf script-startup --iterations 5 --out "$OUT" >"$OUT.receipt"
grep -F 'script startup benchmark ok iterations=5 compiler_started_on_warm=false' "$OUT.receipt" >/dev/null
grep -F 'compiler_started_on_warm' "$OUT/summary.tsv" | grep -F 'false' >/dev/null
grep -F "$(printf 'backend\tllvm')" "$OUT/summary.tsv" >/dev/null
grep -F 'cached_program' "$OUT/summary.tsv" >/dev/null
test -x "$(awk -F '\t' '$1=="cached_program"{print $2}' "$OUT/summary.tsv")"
printf '%s\n' 'script startup benchmark regression ok cold=true warm=true direct=true compiler_started_on_warm=false'
