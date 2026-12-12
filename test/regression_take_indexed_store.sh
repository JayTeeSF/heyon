#!/bin/sh
# g17 take-discipline indexed store: both properties are MEASURED, a leak is a SLOPE and never a level, the thresholds are set against the pre-slice figures (21.6x curve ratio vs the 6x limit; 57.9 MB growth vs the 6 MB limit), and a check that cannot RUN must report FAILURE rather than a plausible zero.
set -u
cd "$(dirname "$0")/.."
ROOT=$(pwd)
OUT="${TMPDIR:-/tmp}/take_indexed_store.$$"
rm -rf "$OUT"; mkdir -p "$OUT"
trap 'rm -rf "$OUT"' EXIT
RC=0
fail() { echo "FAIL: $*"; RC=1; }
pass() { echo "PASS: $*"; }

# Seed with a LITERAL array so no spread-push enters the body, and use no `%`, which the i64 expression classifier does not lower.
gen() { # $1=N  $2=iters  $3=out
  _n=$1; _it=$2; _out=$3
  _seed=""; _i=0
  while [ "$_i" -lt "$_n" ]; do
    if [ -z "$_seed" ]; then _seed="'x'"; else _seed="$_seed, 0"; fi
    _i=$((_i+1))
  done
  {
    echo "import 'stdlib:Time'"
    echo "program"
    echo "  let a = [$_seed]"
    echo "  let t = 0"
    echo "  let j = 0"
    echo "  let started = Time.now_ns()"
    echo "  while t < $_it"
    echo "    set a = put(a, j, a[0])"
    echo "    set j = j + 1"
    echo "    if j == $_n"
    echo "      set j = 0"
    echo "    end"
    echo "    set t = t + 1"
    echo "  end"
    echo "  let elapsed = Time.elapsed_ns(started)"
    echo "  says 'total_ns=' + elapsed"
    echo "  says 'check=' + a[1]"
    echo "end"
  } > "$_out"
}

# Built by the product (`hey build --keep-ir`; formerly build/heyc build --keep-ir, stage 0 deleted).
[ -x build/jyt-selfc ] || { echo 'take_indexed_store: build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }
build_app() { # $1=src $2=stem  -> echoes nothing; sets BUILD_RC
  ./bin/jayotee build --keep-ir "$1" -o "$2" > "$OUT/build.log" 2>&1
  BUILD_RC=$?
}

# (0) Without this, the two measurements below could both pass on a build where the take arm never fired.
gen 32 1 "$OUT/probe.jyt"
build_app "$OUT/probe.jyt" "$OUT/probe"
if [ "$BUILD_RC" -ne 0 ]; then
  fail "step 0 (probe build failed rc=$BUILD_RC); see $OUT/build.log"
  cat "$OUT/build.log"
  echo "g17 take-discipline indexed store: RC=$RC"
  exit $RC
fi
if [ ! -s "$OUT/probe.ll" ]; then
  fail "step 0 (hey build --keep-ir produced no .ll — nothing to inspect)"
else
  takes_idx=$(ruby test/support/llvm_facts.rb calls "$OUT/probe.ll" hey_llvm_json_put_index_value_take)
  takes_both=$(ruby test/support/llvm_facts.rb calls "$OUT/probe.ll" jyt_llvm_json_put_value_take_both)
  takes=$(( takes_idx + takes_both ))
  clones=$(ruby test/support/llvm_facts.rb calls "$OUT/probe.ll" hey_llvm_json_put_index_value)
  if [ "$takes" = "1" ] && [ "$clones" = "0" ]; then
    pass "step 0: the self-store with a subscript-read value emits the take shim (take=$takes clone=$clones)"
  else
    fail "step 0: expected take=1 clone=0, got take=$takes clone=$clones"
  fi
fi

# ---- (1) THE CURVE ----------------------------------------------------------
ITERS=100000
CURVE_LIMIT_NUM=6      # ratio limit, N=512 total vs N=8 total
for n in 8 512; do
  gen "$n" "$ITERS" "$OUT/curve_$n.jyt"
  build_app "$OUT/curve_$n.jyt" "$OUT/curve_$n"
  if [ "$BUILD_RC" -ne 0 ]; then fail "step 1 (N=$n build rc=$BUILD_RC)"; cat "$OUT/build.log"; continue; fi
  best=""
  r=0
  while [ $r -lt 3 ]; do
    "$OUT/curve_$n" > "$OUT/curve_$n.out" 2> "$OUT/curve_$n.err"; rrc=$?
    if [ $rrc -ne 0 ]; then fail "step 1 (N=$n run rc=$rrc); stderr follows"; cat "$OUT/curve_$n.err"; break; fi
    if [ ! -s "$OUT/curve_$n.out" ]; then fail "step 1 (N=$n produced NO OUTPUT — not a zero, a failure)"; break; fi
    tot=$(sed -n 's/^total_ns=//p' "$OUT/curve_$n.out")
    if [ -z "$tot" ]; then fail "step 1 (N=$n: could not parse total_ns from $OUT/curve_$n.out)"; break; fi
    if [ -z "$best" ] || [ "$tot" -lt "$best" ]; then best="$tot"; fi
    r=$((r+1))
  done
  eval "CURVE_$n=\$best"
done
if [ -n "${CURVE_8:-}" ] && [ -n "${CURVE_512:-}" ] && [ "${CURVE_8:-0}" -gt 0 ]; then
  # integer ratio, rounded down; 64x the pre-slice N=512/N=8 ratio was 21
  ratio=$(( CURVE_512 * 100 / CURVE_8 ))
  limit=$(( CURVE_LIMIT_NUM * 100 ))
  if [ "$ratio" -lt "$limit" ]; then
    pass "step 1: the O(N) clone is gone — N=512 total is ${ratio}% of N=8 total (limit ${limit}%; pre-slice was 2162%)"
  else
    fail "step 1: shape-C put is curving with N again — N=512 total is ${ratio}% of N=8 total (limit ${limit}%)"
  fi
else
  fail "step 1: curve measurement did not complete (N=8='${CURVE_8:-}' N=512='${CURVE_512:-}')"
fi

# (2) THE LEAK: the DIFFERENCE in peak RSS between 200K and 2M iterations is the leak; the level itself is platform-dependent and irrelevant.
LEAK_LIMIT_BYTES=6291456        # 6 MB; pre-slice growth was 57.9 MB
rss_of() { # $1=app ; echoes bytes on stdout, empty on failure
  _app=$1
  if /usr/bin/time -l "$_app" > "$OUT/rss.out" 2> "$OUT/rss.err"; then
    # BSD / Darwin: "<bytes>  maximum resident set size"
    _b=$(awk '/maximum resident set size/{print $1}' "$OUT/rss.err")
    if [ -n "$_b" ]; then echo "$_b"; return 0; fi
  fi
  if /usr/bin/time -v "$_app" > "$OUT/rss.out" 2> "$OUT/rss.err"; then
    # GNU coreutils: "Maximum resident set size (kbytes): <kb>"
    _k=$(awk -F': *' '/Maximum resident set size/{print $2}' "$OUT/rss.err")
    if [ -n "$_k" ]; then echo $(( _k * 1024 )); return 0; fi
  fi
  return 1
}
LEAK_OK=1
for it in 200000 2000000; do
  gen 64 "$it" "$OUT/leak_$it.jyt"
  build_app "$OUT/leak_$it.jyt" "$OUT/leak_$it"
  if [ "$BUILD_RC" -ne 0 ]; then fail "step 2 (iters=$it build rc=$BUILD_RC)"; cat "$OUT/build.log"; LEAK_OK=0; continue; fi
  bytes=$(rss_of "$OUT/leak_$it")
  if [ -z "$bytes" ]; then
    fail "step 2: COULD NOT MEASURE peak RSS on this platform — neither \`/usr/bin/time -l\` (BSD/Darwin) nor \`/usr/bin/time -v\` (GNU) produced a 'maximum resident set size' line. This is a FAILED CHECK, not a passed one; see $OUT/rss.err"
    LEAK_OK=0
    continue
  fi
  eval "LEAK_$it=\$bytes"
done
if [ "$LEAK_OK" -eq 1 ] && [ -n "${LEAK_200000:-}" ] && [ -n "${LEAK_2000000:-}" ]; then
  growth=$(( LEAK_2000000 - LEAK_200000 ))
  per_put=$(( growth * 1000 / 1800000 ))   # milli-bytes per put over the 1.8M extra iterations
  if [ "$growth" -lt "$LEAK_LIMIT_BYTES" ]; then
    pass "step 2: the put_index_value carrier leak is closed — peak RSS grew ${growth} B across 1.8M extra puts (${per_put} milli-B/put; limit ${LEAK_LIMIT_BYTES} B; pre-slice was 57851904 B = 32140 milli-B/put)"
  else
    fail "step 2: the carrier leak is BACK — peak RSS grew ${growth} B across 1.8M extra puts (${per_put} milli-B/put; limit ${LEAK_LIMIT_BYTES} B)"
  fi
else
  fail "step 2: leak measurement did not complete (200K='${LEAK_200000:-}' 2M='${LEAK_2000000:-}')"
fi

echo "g17 take-discipline indexed store: RC=$RC"
exit $RC
