#!/usr/bin/env sh
# A self tail call that forwards a boxed parameter unchanged must not leak a box per step.
# MIR plans such a tail call as a loop transfer (the call becomes a backedge in one frame).
# 606a-integration 7888007ab stored a clone of every forwarded map/list parameter into the
# parameter's slot on each backedge and never released it: two boxes per step for the fixture,
# and every leaked clone held a reference to the map, so a later put on it had to copy the whole
# map. emit-llvm's own escape-scan helpers (hey_llvm_reg_escapes_direct?, alias_succ_escapes?)
# leaked the module-wide function table this way, about 94% of emit-llvm's leaked bytes.
# The fixture runs at two sizes with JYT_ALLOC_STATS=1; live boxes at exit must not grow.
# Usage: test/gate_tail_loop_forward_no_leak.sh   (the product builds the fixture: bin/jayotee build)
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
WORK="${BUILD_DIR:-$ROOT/build}/gate-tail-loop-forward-no-leak"
rm -rf "$WORK"; mkdir -p "$WORK"
fail() { printf 'tail-loop-forward-no-leak: FAIL %s\n' "$1" >&2; exit 1; }
[ -x "$ROOT/build/jyt-selfc" ] || fail 'build/jyt-selfc is missing (run make)'

"$ROOT/bin/jayotee" build test/fixtures/tail_loop_forward_leak/tail_loop_forward_leak.jyt -o "$WORK/app" > "$WORK/build.log" 2>&1 \
  || { tail -5 "$WORK/build.log" >&2; fail 'the fixture did not build'; }

live_after() {
  TAIL_N="$1" JYT_ALLOC_STATS=1 "$WORK/app" > "$WORK/run-$1.out" 2> "$WORK/run-$1.err" || fail "the fixture failed at $1 steps"
  grep -qx "hits $(( ($1 + 1) / 2 ))" "$WORK/run-$1.out" || fail "wrong answer at $1 steps: $(cat "$WORK/run-$1.out")"
  ruby -e '
    live = File.read(ARGV[0])[/"boxes_live":(\d+)/, 1] or abort "no boxes_live counter in JYT_ALLOC_STATS"
    print live' "$WORK/run-$1.err" || fail 'JYT_ALLOC_STATS carried no box accounting'
}

small=1000
large=4000
live_small=$(live_after $small)
live_large=$(live_after $large)
ruby -e '
  ls, ll, extra = ARGV.map(&:to_i)
  per = (ll - ls).to_f / extra
  printf("tail-loop-forward-no-leak: live boxes %d at %s steps, %d at %s steps, %.4f per extra step\n", ls, ARGV[3], ll, ARGV[4], per)
  exit(per > 0.001 ? 1 : 0)' "$live_small" "$live_large" "$(( large - small ))" "$small" "$large" \
  || fail 'a forwarded parameter leaks a box per tail step'
echo 'tail-loop-forward-no-leak: PASS'
