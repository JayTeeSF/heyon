#!/usr/bin/env sh
# Asserts only that these workloads are still approximately FLAT today: every figure is ru_maxrss, the PROCESS-WIDE PEAK of one whole run (never an intra-run sample), the dated BEFORE slopes (32.1/48.2/64.2 B/call) are historical artifacts this gate never rebuilds, and the thresholds below sit between observed noise and those defects.
set -eu

REPO_ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
. "$REPO_ROOT/tools/time_rss.sh"
cd "$REPO_ROOT"
. ./libexec/htgz-env.sh
JYT_NO_RUNTIME_OBJECT_CACHE=1; export JYT_NO_RUNTIME_OBJECT_CACHE

HEY="$REPO_ROOT/bin/jayotee"   # the product compiler (stage 0 is deleted)
BUILD_DIR="${BUILD_DIR:-$REPO_ROOT/build/gate-ownership-memory-bounded}"
fail() { printf 'RED: %s\n' "$*" >&2; exit 1; }
[ -x "$REPO_ROOT/build/jyt-selfc" ] || fail "missing build/jyt-selfc (run make build/jyt-selfc); this gate never builds it"
rm -rf "$BUILD_DIR"; mkdir -p "$BUILD_DIR"

BOUNDED_CEIL=8      # B/call; the repaired workload must stay under this
LEAK_FLOOR=16       # B/call; the unrepaired neighbour must stay above this

# Print the experiment's own parameters every run, or a later run cannot tell whether it compared the same experiment (a probe once silently read a different checkout's stdlib).
printf 'compiler        %s\n' "$("$HEY" --version 2>/dev/null | head -1) (built_by=bin/jayotee build)"
printf 'commit          %s\n' "$(git -C "$REPO_ROOT" rev-parse --short HEAD 2>/dev/null || echo unknown)"
printf 'instrument      /usr/bin/time -l  ru_maxrss (process PEAK per run, not an intra-run sample)\n'
printf 'env             JYT_NO_RUNTIME_OBJECT_CACHE=%s\n' \
  "$JYT_NO_RUNTIME_OBJECT_CACHE"
printf 'warmup          none -- each run is a fresh process, measured whole\n'
printf 'thresholds      repaired < %s B/call ; unrepaired control > %s B/call\n' "$BOUNDED_CEIL" "$LEAK_FLOOR"
printf '\n'

# ONE template for every cell, so all cells measure the same program shape; unused locals such as `v` cost one entry-block alloca and nothing per iteration, so they cancel exactly out of every slope.
emit() { # emit <label> <iters> <decls> <expr>
  cat > "$BUILD_DIR/$1_$2.jyt" <<EOF
$3
program
  let i = 0
  let n = 0
  let s = 'ABCDEFGH'
  let v = 42
  let xs = [1, 2]
  while i < $2
    set n = n + $4
    set i = i + 1
  end
  says n
end
EOF
  "$HEY" build "$BUILD_DIR/$1_$2.jyt" -o "$BUILD_DIR/$1_$2" >"$BUILD_DIR/$1_$2.build.log" 2>&1 \
    || fail "$1 at $2 iterations did not build: $(tail -1 "$BUILD_DIR/$1_$2.build.log")"
}

# rss <label> <iters> <expected-result> -> bytes.  rc and ANSWER first, memory second.
rss() {
  if ! hey_time_run "$BUILD_DIR/$1_$2" >"$BUILD_DIR/$1_$2.out" 2>"$BUILD_DIR/$1_$2.t"; then
    fail "$1 at $2 iterations did not exit 0 -- refusing to read memory from a failed run"
  fi
  _got="$(tr -d '\n' < "$BUILD_DIR/$1_$2.out")"
  [ "$_got" = "$3" ] || fail "$1 at $2 iterations answered '$_got', wanted '$3' -- a cheap wrong answer is not a repair"
  _r="$(hey_max_rss_bytes "$BUILD_DIR/$1_$2.t")" \
    || fail "$1 at $2 iterations produced no RSS line -- not measured is not zero"
  printf '%s' "$_r"
}

# CELL 1 (RULE 1, ownership DISCOVERED at a call result) -- three SEPARATE runs, not two: two can only give a slope, three show whether the curve is flat or merely slower between the endpoints.
DECL='fn br(b)
  return b[0]
end'
for N in 100000 400000 800000; do emit boxedRet "$N" "$DECL" 'br(xs)'; done
R1="$(rss boxedRet 100000 100000)"
R2="$(rss boxedRet 400000 400000)"
R3="$(rss boxedRet 800000 800000)"
SLOPE="$(awk -v a="$R1" -v b="$R3" 'BEGIN{printf "%.1f",(b-a)/700000}')"
MID="$(awk -v a="$R1" -v b="$R2" 'BEGIN{printf "%.1f",(b-a)/300000}')"
printf 'boxedRet (repaired)   iterations      peak RSS\n'
printf '                          100000      %s\n' "$R1"
printf '                          400000      %s\n' "$R2"
printf '                          800000      %s\n' "$R3"
printf '                      derived growth: %s B/call  (100k->400k leg: %s B/call)\n\n' "$SLOPE" "$MID"
if awk -v s="$SLOPE" -v c="$BOUNDED_CEIL" 'BEGIN{exit !(s >= c)}'; then
  printf 'cell1 RAW SAMPLES  100k=%s  400k=%s  800k=%s  (ru_maxrss bytes)\n' "$R1" "$R2" "$R3" >&2
  fail "cell1 the repaired workload is growing again at $SLOPE B/call (the defect it replaced was 32.1)"
fi
if awk -v s="$MID" -v c="$BOUNDED_CEIL" 'BEGIN{exit !(s >= c)}'; then
  printf 'cell1 RAW SAMPLES  100k=%s  400k=%s  800k=%s  (ru_maxrss bytes)\n' "$R1" "$R2" "$R3" >&2
  fail "cell1 growth appears between the first two runs ($MID B/call) even though the endpoints look flat"
fi
printf 'cell1=PASS[bounded] the repaired workload is flat across three separate runs\n'

# CELL 2 (RULE 2, ownership CREATED at argument conversion: `hs(s)` puts a `str` local into a `boxed` param, so the CALLER synthesises the box) -- a DIFFERENT rule from cell 1, whose call-identity fix cannot reach this leak because the call result is i64 and the leaking value never appears in MIR; do not merge the cells.
STR_DECL='fn hs(x)
  return 7
end'
for N in 100000 400000 800000; do emit strArg "$N" "$STR_DECL" 'hs(s)'; done
S1="$(rss strArg 100000 700000)"
S2="$(rss strArg 400000 2800000)"
S3="$(rss strArg 800000 5600000)"
STR_SLOPE="$(awk -v a="$S1" -v b="$S3" 'BEGIN{printf "%.1f",(b-a)/700000}')"
STR_MID="$(awk -v a="$S1" -v b="$S2" 'BEGIN{printf "%.1f",(b-a)/300000}')"
printf 'strArg (repaired)     iterations      peak RSS\n'
printf '                          100000      %s\n' "$S1"
printf '                          400000      %s\n' "$S2"
printf '                          800000      %s\n' "$S3"
printf '                      derived growth: %s B/call  (100k->400k leg: %s B/call)\n\n' "$STR_SLOPE" "$STR_MID"
if awk -v s="$STR_SLOPE" -v c="$BOUNDED_CEIL" 'BEGIN{exit !(s >= c)}'; then
  printf 'cell2 RAW SAMPLES  100k=%s  400k=%s  800k=%s  (ru_maxrss bytes)\n' "$S1" "$S2" "$S3" >&2
  fail "cell2 the argument conversion temporary is growing again at $STR_SLOPE B/call (the defect it replaced was 48.2)"
fi
if awk -v s="$STR_MID" -v c="$BOUNDED_CEIL" 'BEGIN{exit !(s >= c)}'; then
  printf 'cell2 RAW SAMPLES  100k=%s  400k=%s  800k=%s  (ru_maxrss bytes)\n' "$S1" "$S2" "$S3" >&2
  fail "cell2 growth appears between the first two runs ($STR_MID B/call) even though the endpoints look flat"
fi
printf 'cell2=PASS[bounded] the argument conversion temporary is flat across three separate runs\n'

# CELL 2b (RULE 2, i64 operand) -- kept separate from cell 2 because the i64 box has no payload and so leaks at a different rate; the callee must stay ZERO-USE, since a callee that READS its parameter is refused by the escape proof and is cell 3's control.
INT_DECL='fn hu(y)
  return 7
end'
for N in 100000 400000 800000; do emit intUnused "$N" "$INT_DECL" 'hu(v)'; done
I1="$(rss intUnused 100000 700000)"
I2="$(rss intUnused 400000 2800000)"
I3="$(rss intUnused 800000 5600000)"
INT_SLOPE="$(awk -v a="$I1" -v b="$I3" 'BEGIN{printf "%.1f",(b-a)/700000}')"
INT_MID="$(awk -v a="$I1" -v b="$I2" 'BEGIN{printf "%.1f",(b-a)/300000}')"
printf 'intUnused (repaired)  iterations      peak RSS\n'
printf '                          100000      %s\n' "$I1"
printf '                          400000      %s\n' "$I2"
printf '                          800000      %s\n' "$I3"
printf '                      derived growth: %s B/call  (100k->400k leg: %s B/call)\n\n' "$INT_SLOPE" "$INT_MID"
if awk -v s="$INT_SLOPE" -v c="$BOUNDED_CEIL" 'BEGIN{exit !(s >= c)}'; then
  printf 'cell2b RAW SAMPLES  100k=%s  400k=%s  800k=%s  (ru_maxrss bytes)\n' "$I1" "$I2" "$I3" >&2
  fail "cell2b the i64 conversion temporary is growing again at $INT_SLOPE B/call (the defect it replaced was 32.1)"
fi
if awk -v s="$INT_MID" -v c="$BOUNDED_CEIL" 'BEGIN{exit !(s >= c)}'; then
  printf 'cell2b RAW SAMPLES  100k=%s  400k=%s  800k=%s  (ru_maxrss bytes)\n' "$I1" "$I2" "$I3" >&2
  fail "cell2b growth appears between the first two runs ($INT_MID B/call) even though the endpoints look flat"
fi
printf 'cell2b=PASS[bounded] the i64 conversion temporary is flat across three separate runs\n'

# CELL 2c (RULE 3, ownership CREATED AND CONSUMED in one emitter arm: `b == nil` boxes the nil literal for a borrowing eq shim) -- no escape proof and no binding involved, so the release attaches at last use.
NIL_DECL='fn nb(b)
  if b == nil
    return 0
  end
  return 1
end'
for N in 100000 400000 800000; do emit nilBox "$N" "$NIL_DECL" 'nb(xs)'; done
X1="$(rss nilBox 100000 100000)"
X2="$(rss nilBox 400000 400000)"
X3="$(rss nilBox 800000 800000)"
NIL_SLOPE="$(awk -v a="$X1" -v b="$X3" 'BEGIN{printf "%.1f",(b-a)/700000}')"
NIL_MID="$(awk -v a="$X1" -v b="$X2" 'BEGIN{printf "%.1f",(b-a)/300000}')"
printf 'nilBox (repaired)     iterations      peak RSS\n'
printf '                          100000      %s\n' "$X1"
printf '                          400000      %s\n' "$X2"
printf '                          800000      %s\n' "$X3"
printf '                      derived growth: %s B/call  (100k->400k leg: %s B/call)\n\n' "$NIL_SLOPE" "$NIL_MID"
if awk -v s="$NIL_SLOPE" -v c="$BOUNDED_CEIL" 'BEGIN{exit !(s >= c)}'; then
  printf 'cell2c RAW SAMPLES  100k=%s  400k=%s  800k=%s  (ru_maxrss bytes)\n' "$X1" "$X2" "$X3" >&2
  fail "cell2c the expression temporary is growing again at $NIL_SLOPE B/call (the defect it replaced was 32.1)"
fi
if awk -v s="$NIL_MID" -v c="$BOUNDED_CEIL" 'BEGIN{exit !(s >= c)}'; then
  printf 'cell2c RAW SAMPLES  100k=%s  400k=%s  800k=%s  (ru_maxrss bytes)\n' "$X1" "$X2" "$X3" >&2
  fail "cell2c growth appears between the first two runs ($NIL_MID B/call) even though the endpoints look flat"
fi
printf 'cell2c=PASS[bounded] the expression temporary is flat across three separate runs\n'

# CELL 2d (previously CELL 3 control: callee reads its parameter via `y == nil`, now bounded via borrow/escape widening!).
INTARG_DECL='fn hi(y)
  if y == nil
    return 0
  end
  return 7
end'
for N in 100000 400000 800000; do emit intArg "$N" "$INTARG_DECL" 'hi(v)'; done
IA1="$(rss intArg 100000 700000)"
IA2="$(rss intArg 400000 2800000)"
IA3="$(rss intArg 800000 5600000)"
IA_SLOPE="$(awk -v a="$IA1" -v b="$IA3" 'BEGIN{printf "%.1f",(b-a)/700000}')"
IA_MID="$(awk -v a="$IA1" -v b="$IA2" 'BEGIN{printf "%.1f",(b-a)/300000}')"
printf 'intArg (repaired)     iterations      peak RSS\n'
printf '                          100000      %s\n' "$IA1"
printf '                          400000      %s\n' "$IA2"
printf '                          800000      %s\n' "$IA3"
printf '                      derived growth: %s B/call  (100k->400k leg: %s B/call)\n\n' "$IA_SLOPE" "$IA_MID"
if awk -v s="$IA_SLOPE" -v c="$BOUNDED_CEIL" 'BEGIN{exit !(s >= c)}'; then
  printf 'cell2d RAW SAMPLES  100k=%s  400k=%s  800k=%s  (ru_maxrss bytes)\n' "$IA1" "$IA2" "$IA3" >&2
  fail "cell2d the parameter-read conversion temporary is growing again at $IA_SLOPE B/call"
fi
if awk -v s="$IA_MID" -v c="$BOUNDED_CEIL" 'BEGIN{exit !(s >= c)}'; then
  printf 'cell2d RAW SAMPLES  100k=%s  400k=%s  800k=%s  (ru_maxrss bytes)\n' "$IA1" "$IA2" "$IA3" >&2
  fail "cell2d growth appears between the first two runs ($IA_MID B/call)"
fi
printf 'cell2d=PASS[bounded] the parameter-read conversion temporary is flat across three separate runs\n'

# CELL 3 [MEASUREMENT VALIDITY] -- a live-retaining neighbour must grow above LEAK_FLOOR in the SAME invocation so we prove hey_max_rss_bytes distinguishes O(N) retention from O(1) bounded execution.
emit_retaining() { # emit_retaining <label> <iters>
  cat > "$BUILD_DIR/$1_$2.jyt" <<EOF
program
  let i = 0
  let n = 0
  let s = 'ABCDEFGH'
  let v = 42
  let xs = []
  while i < $2
    set xs = push(xs, [i, v, s])
    set n = n + 7
    set i = i + 1
  end
  if len(xs) != $2
    fail 'unexpected retained len'
  end
  says n
end
EOF
  "$HEY" build "$BUILD_DIR/$1_$2.jyt" -o "$BUILD_DIR/$1_$2" >"$BUILD_DIR/$1_$2.build.log" 2>&1 \
    || fail "$1 at $2 iterations did not build: $(tail -1 "$BUILD_DIR/$1_$2.build.log")"
}
emit_retaining liveRetain 100000
emit_retaining liveRetain 800000
C1="$(rss liveRetain 100000 700000)"
C2="$(rss liveRetain 800000 5600000)"
CTRL_SLOPE="$(awk -v a="$C1" -v b="$C2" 'BEGIN{printf "%.1f",(b-a)/700000}')"
printf 'liveRetain (control)  iterations      peak RSS\n'
printf '                          100000      %s\n' "$C1"
printf '                          800000      %s\n' "$C2"
printf '                      derived growth: %s B/call  (live retained array control)\n\n' "$CTRL_SLOPE"
if awk -v s="$CTRL_SLOPE" -v f="$LEAK_FLOOR" 'BEGIN{exit !(s < f)}'; then
  printf 'cell3 RAW SAMPLES  liveRetain 100k=%s 800k=%s ; boxedRet %s/%s/%s ; strArg %s/%s/%s ; intUnused %s/%s/%s ; nilBox %s/%s/%s\n' \
    "$C1" "$C2" "$R1" "$R2" "$R3" "$S1" "$S2" "$S3" "$I1" "$I2" "$I3" "$X1" "$X2" "$X3" >&2
  fail "cell3 measurement validity is unproven on this run (slope=$CTRL_SLOPE B/call < $LEAK_FLOOR)"
fi
printf 'cell3=PASS[measurement-valid] live-retaining control grows at %s B/call, so this run can tell leaking from bounded\n' "$CTRL_SLOPE"

# CELL 4 -- bounded is not enough: a repair that frees too early looks perfect above, so EVERY repaired workload is re-run under Guard Malloc (the CREATED-ownership ones can free something the callee still holds).
guarded() { # guarded <binary> <expected>
  _grc=0
  DYLD_INSERT_LIBRARIES=/usr/lib/libgmalloc.dylib MALLOC_STRICT_SIZE=1 \
    "$BUILD_DIR/$1" >"$BUILD_DIR/$1.guarded.out" 2>/dev/null || _grc=$?
  [ "$_grc" -eq 0 ] || fail "cell4 $1 faulted under Guard Malloc at rc=$_grc -- it is reclaiming too early"
  _gg="$(tr -d '\n' < "$BUILD_DIR/$1.guarded.out")"
  [ "$_gg" = "$2" ] || fail "cell4 guarded $1 answered '$_gg', wanted '$2'"
}
guarded boxedRet_100000 100000
guarded strArg_100000 700000
guarded intUnused_100000 700000
guarded nilBox_100000 100000
guarded intArg_100000 700000
printf 'cell4=PASS[safe] all five repaired workloads are clean under Guard Malloc and still answer correctly\n'

printf '\n'
printf '%s\n' "PASS: FIVE workloads are bounded, by FOUR different rules."
printf '%s\n' "  RULE 1  boxedRet   $SLOPE B/call (was 32.1)  ownership DISCOVERED at a call result"
printf '%s\n' "  RULE 2  strArg     $STR_SLOPE B/call (was 48.2)  ownership CREATED at argument conversion"
printf '%s\n' "  RULE 2  intUnused  $INT_SLOPE B/call (was 32.1)  the same rule, i64 operand"
printf '%s\n' "  RULE 2d intArg     $IA_SLOPE B/call (was 32.1)  callee parameter read via borrow"
printf '%s\n' "  RULE 3  nilBox     $NIL_SLOPE B/call (was 32.1)  created AND consumed in one emitter arm"
printf '%s\n' "A live-retaining control measured in the same run grows at $CTRL_SLOPE B/call,"
printf '%s\n' 'so this run can tell the difference, and all five repairs are clean under Guard Malloc.'
