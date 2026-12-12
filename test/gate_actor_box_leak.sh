#!/usr/bin/env sh
# Compiled actor code must not leak a boxed value cell per message.
# test/fixtures/actor_box_leak/actor_box_leak.jyt sends computed values from actor
# turns and from the program and updates actor state from computed values. It is
# built with the shipping compiler and run with JYT_ALLOC_STATS=1 at two message
# counts; the runtime reports boxes_made and boxes_retired. The live count at exit
# must not grow with the message count. 0.99.597a leaked two cells per message here
# (the cloned send payload and the cloned `count + 1`), and its runtime had no
# box counters at all, so this gate fails there either way.
# Usage: test/gate_actor_box_leak.sh   (builds with the product, bin/jayotee build; stage 0 is deleted)
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
HEY="$ROOT/bin/jayotee"
WORK="${BUILD_DIR:-$ROOT/build}/gate-actor-box-leak"
rm -rf "$WORK"; mkdir -p "$WORK"
fail() { printf 'actor-box-leak: FAIL %s\n' "$1" >&2; exit 1; }
# A missing product compiler is a failure, never a skip.
[ -x "$ROOT/build/jyt-selfc" ] || fail "build/jyt-selfc is missing (run make build/jyt-selfc)"

"$HEY" build test/fixtures/actor_box_leak/actor_box_leak.jyt -o "$WORK/leak" > "$WORK/build.log" 2>&1 \
  || { tail -5 "$WORK/build.log" >&2; fail 'the fixture did not build'; }

live_after() {
  JYT_ALLOC_STATS=1 "$WORK/leak" "$1" > "$WORK/run-$1.out" 2> "$WORK/run-$1.err" || fail "the fixture failed at $1 messages per producer"
  grep -qx "collected $(( $1 * 4 ))" "$WORK/run-$1.out" || fail "wrong answer at $1 messages per producer"
  grep -qx 'done' "$WORK/run-$1.out" || fail "the fixture did not finish at $1 messages per producer"
  ruby -e '
    text = File.read(ARGV[0])
    live = text[/"boxes_live":(\d+)/, 1] or abort "no boxes_live counter in JYT_ALLOC_STATS (a runtime without box accounting cannot pass)"
    print live' "$WORK/run-$1.err" || fail 'JYT_ALLOC_STATS carried no box accounting'
}

small=5000
large=50000
live_small=$(live_after $small)
live_large=$(live_after $large)
# Messages per run: 4 producers x m, plus 2m relay hops, plus the program's sends.
extra_messages=$(( (large - small) * 6 ))
ruby -e '
  ls, ll, extra = ARGV.map(&:to_i)
  per = (ll - ls).to_f / extra
  printf("actor-box-leak: live boxes %d at the small run, %d at the large run, %.4f per extra message\n", ls, ll, per)
  exit(per > 0.001 ? 1 : 0)' "$live_small" "$live_large" "$extra_messages" \
  || fail 'boxed value cells leak with the message count'
echo 'actor-box-leak: PASS'
