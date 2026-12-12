#!/bin/sh
# Ratios, never absolute counters, are what separate linear from quadratic; JYT_ALLOC_STATS=1 must stay exported or `clones` reads 0 and the explicit zero check fires.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
. ./libexec/htgz-env.sh
export JYT_ALLOC_STATS=1

run_timeout=180
# Measured worst ratio 2.29; 2.60 is headroom for corpus drift while still failing on a return to quadratic.
tokenizer_max_ratio=2.60
# push: measured ~2.00. 2.40 is linear plus slack.
linear_max_ratio=2.40
# spread: measured ~4.00; failing BELOW this is the point -- a linear spread means the comparison stopped comparing.
spread_min_ratio=3.00
# map clone COUNT: measured 3.81, a ratchet only -- the residual is the interpreter's per-access clone; the BYTES threshold is the linear one.
map_count_max_ratio=4.30

work=$(mktemp -d "${TMPDIR:-/tmp}/hey-value-clone-thresholds.XXXXXX")
trap 'rm -rf "$work"' EXIT INT TERM

fail() { printf 'regression_value_clone_thresholds.sh: FAIL -- %s\n' "$1" >&2; exit 1; }
# The receipts are the INTERPRETER's (L-CLI-21 once ran `heyc FILE -- ARGS`: a native run handed the

field() { sed -n "s/^$2=//p" "$1" | head -1; }

# --- A: tokenizer clone growth -------------------------------------------
sizes="2 4 8 16 32"
: > "$work/tokenizer.tsv"
for n in $sizes; do
  src="$work/corpus-$n.jyt"
  test/fixtures/workloads/generate_corpus.sh "$n" "$src" > /dev/null
  timeout "$run_timeout" ./build/jayotee test/fixtures/workloads/value_clone/tokenize_receipt.jyt \
    "$src" > "$work/receipt-$n.txt" 2>/dev/null \
    || fail "tokenizer receipt did not complete at n=$n"
  clones=$(field "$work/receipt-$n.txt" clones)
  bytes=$(field "$work/receipt-$n.txt" copied_bytes)
  [ -n "$clones" ] && [ "$clones" -gt 0 ] \
    || fail "clones=$clones at n=$n; is JYT_ALLOC_STATS reaching the runtime?"
  printf '%s\t%s\t%s\n' "$n" "$clones" "$bytes" >> "$work/tokenizer.tsv"
done

awk -F '\t' -v max_ratio="$tokenizer_max_ratio" '
  {
    n = $1 + 0; clones = $2 + 0; bytes = $3 + 0
    if (prev_clones > 0) {
      ratio = clones / prev_clones
      byte_ratio = bytes / prev_bytes
      printf "tokenizer %3d -> %3d: clones %10d -> %10d ratio %.3f | copied_bytes ratio %.3f\n",
             prev_n, n, prev_clones, clones, ratio, byte_ratio
      if (ratio > worst) { worst = ratio; worst_from = prev_n; worst_to = n }
      points++
    }
    prev_n = n; prev_clones = clones; prev_bytes = bytes
  }
  END {
    if (points < 1) { print "need at least two corpus sizes" > "/dev/stderr"; exit 1 }
    printf "A: worst tokenizer clone doubling ratio %.3f (n=%d -> n=%d) threshold %.2f\n",
           worst, worst_from, worst_to, max_ratio
    if (worst > max_ratio) {
      printf "regression_value_clone_thresholds.sh: FAIL -- tokenizer clone doubling ratio %.3f exceeds %.2f; the accumulator is being copied again (see stdlib/JytTokens.jyt read_source_file_into_tokens)\n",
             worst, max_ratio > "/dev/stderr"
      exit 1
    }
  }
' "$work/tokenizer.tsv"

# --- B and C: accumulator idioms ------------------------------------------
growth_ratio() { # $1=mode $2=clones|copied_bytes [$3=force_shared]
  if [ "${3:-}" = "force_shared" ]; then
    small=$(JYT_RC_COW_FORCE_SHARED=1 timeout "$run_timeout" ./build/jayotee test/fixtures/workloads/value_clone/accumulator_growth.jyt \
      200 "$1" 2>/dev/null | sed -n "s/^$2=//p")
    large=$(JYT_RC_COW_FORCE_SHARED=1 timeout "$run_timeout" ./build/jayotee test/fixtures/workloads/value_clone/accumulator_growth.jyt \
      400 "$1" 2>/dev/null | sed -n "s/^$2=//p")
  else
    small=$(timeout "$run_timeout" ./build/jayotee test/fixtures/workloads/value_clone/accumulator_growth.jyt \
      200 "$1" 2>/dev/null | sed -n "s/^$2=//p")
    large=$(timeout "$run_timeout" ./build/jayotee test/fixtures/workloads/value_clone/accumulator_growth.jyt \
      400 "$1" 2>/dev/null | sed -n "s/^$2=//p")
  fi
  [ -n "$small" ] && [ "$small" -gt 0 ] || fail "$2=0 for mode=$1; is JYT_ALLOC_STATS reaching the runtime?"
  awk -v a="$small" -v b="$large" 'BEGIN{printf "%.3f", b/a}'
}

push_ratio=$(growth_ratio push clones)
spread_default_ratio=$(growth_ratio spread clones)
spread_ratio=$(growth_ratio spread clones force_shared)
map_byte_ratio=$(growth_ratio map copied_bytes)
map_count_ratio=$(growth_ratio map clones)
printf 'B: push clone doubling ratio %s (threshold <= %s)\n' "$push_ratio" "$linear_max_ratio"
printf 'B: spread sole-owned clone doubling ratio %s (threshold <= %s)\n' "$spread_default_ratio" "$linear_max_ratio"
printf 'B: spread forced-shared clone doubling ratio %s (control, threshold >= %s)\n' "$spread_ratio" "$spread_min_ratio"
printf 'C: Collections.map copied-byte doubling ratio %s (threshold <= %s)\n' "$map_byte_ratio" "$linear_max_ratio"
printf 'C: Collections.map clone-count doubling ratio %s (ratchet <= %s; interpreter-owned residual)\n' "$map_count_ratio" "$map_count_max_ratio"

awk -v r="$push_ratio" -v m="$linear_max_ratio" 'BEGIN{exit !(r>m)}' \
  && fail "push-based accumulation is no longer linear (ratio $push_ratio) -- the interpreter's set/push in-place form may have changed shape"
awk -v r="$spread_default_ratio" -v m="$linear_max_ratio" 'BEGIN{exit !(r>m)}' \
  && fail "sole-owned spread accumulation regressed from linear (ratio $spread_default_ratio)"
awk -v r="$spread_ratio" -v m="$spread_min_ratio" 'BEGIN{exit !(r<m)}' \
  && fail "the forced-shared spread control is no longer quadratic (ratio $spread_ratio) -- this gate has stopped comparing anything; re-derive it before deleting it"
awk -v r="$map_byte_ratio" -v m="$linear_max_ratio" 'BEGIN{exit !(r>m)}' \
  && fail "Collections.map copies a superlinear number of BYTES again (ratio $map_byte_ratio) -- see the header of stdlib/Collections.jyt"
awk -v r="$map_count_ratio" -v m="$map_count_max_ratio" 'BEGIN{exit !(r>m)}' \
  && fail "Collections.map clone count got worse than the recorded ratchet (ratio $map_count_ratio)"

for program in test/fixtures/workloads/value_clone/tokenize_receipt.jyt test/fixtures/workloads/value_clone/accumulator_growth.jyt; do
  :
done
printf 'regression_value_clone_thresholds.sh: PASS\n'
