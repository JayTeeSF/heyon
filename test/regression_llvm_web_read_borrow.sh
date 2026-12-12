#!/usr/bin/env sh
# The two served requests differ ONLY in header count (2 vs 22), so a per-read whole-request copy shows up as clone/strdup SLOPE; levels are pinned too, because a change that made every size expensive would keep the slope flat.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
WORK=build/regression-llvm-web-read-borrow
rm -rf "$WORK"
mkdir -p "$WORK"

STEP="startup"
step() { STEP="$1"; printf 'step: %s\n' "$1"; }
fail() { printf 'regression_llvm_web_read_borrow FAILED at [%s]: %s\n' "$STEP" "$1" >&2; exit 1; }

FIXTURE=test/fixtures/compiler/web_read_borrow_dispatch.jyt
BIN="$WORK/dispatch"

step "1/5 build the served-dispatch measurement driver"
# The product route (`bin/jayotee build`; formerly `heyc build --backend llvm`, chosen over the since-retired llvm-direct lane, whose Net.listen_loopback handle did not survive into Net.connect_loopback in this shape).
./bin/jayotee build "$FIXTURE" -o "$BIN" > "$WORK/build.log" 2>&1 ||
  { cat "$WORK/build.log" >&2; fail "driver build failed"; }

step "2/5 collect the allocation receipts for both request shapes"
JYT_ALLOC_STATS=1 "$BIN" > "$WORK/on.txt" 2> "$WORK/on.err" ||
  { cat "$WORK/on.err" >&2; fail "driver run failed with JYT_ALLOC_STATS=1"; }
[ "$(wc -l < "$WORK/on.txt")" -eq 9 ] || { cat "$WORK/on.txt" >&2; fail "driver did not emit 9 receipt lines"; }

C_H2="$(sed -n 1p "$WORK/on.txt")"
C_H22="$(sed -n 2p "$WORK/on.txt")"
C_SLOPE="$(sed -n 3p "$WORK/on.txt")"
SD_H2="$(sed -n 4p "$WORK/on.txt")"
SD_H22="$(sed -n 5p "$WORK/on.txt")"
SD_SLOPE="$(sed -n 6p "$WORK/on.txt")"
GKF_H2="$(sed -n 7p "$WORK/on.txt")"
GKF_H22="$(sed -n 8p "$WORK/on.txt")"
WIRE_SAME="$(sed -n 9p "$WORK/on.txt")"

printf 'receipt: per dispatch clones h2=%s h22=%s slope=%s/header | strdups h2=%s h22=%s slope=%s/header | json_get_key_fast %s/%s\n' \
  "$C_H2" "$C_H22" "$C_SLOPE" "$SD_H2" "$SD_H22" "$SD_SLOPE" "$GKF_H2" "$GKF_H22"

step "3/5 the response is identical for both shapes (allocation-only change)"
[ "$WIRE_SAME" = "true" ] || fail "the two request shapes did not produce identical response bytes"

step "4/5 read counts per dispatch are exact and independent of request size"
# Counter parity: the borrowed siblings must bump json_get_key_fast exactly where their consuming originals did.
[ "$GKF_H2" = "$GKF_H22" ] ||
  fail "reads per dispatch depend on request size: $GKF_H2 (h=2) vs $GKF_H22 (h=22)"
# Current canonical read ledger:3middleware fn +request_id +body +secure headers
# +5Net handle reads +3driver result reads =14. Archived Web.method/path are
# generic json_gets, and the removed stdlib sidecar contributes no envelope reads.
# Keep this literal independent of the measured receipt; a lost read must fail.
[ "$GKF_H2" -eq 10 ] || fail "json_get_key_fast per dispatch changed: $GKF_H2 (expected 10)"

# Independent sensitivity control: add exactly one copy of an existing counted
# driver read per request. This replaces the removed delegation-envelope control.
# Neither the handler nor request sizes nor original allocation bounds change.
PROBE_FIXTURE="$WORK/one-extra-read.jyt"
ruby - "$FIXTURE" "$PROBE_FIXTURE" <<'RUBY_CONTROL'
source = File.binread(ARGV.fetch(0))
anchor = "    let conn = connected['value']\n"
abort 'expected exactly one driver read anchor' unless source.scan(anchor).length == 1
File.binwrite(ARGV.fetch(1), source.sub(anchor, "    let counter_probe = connected['value']\n" + anchor))
RUBY_CONTROL
./bin/jayotee build "$PROBE_FIXTURE" -o "$WORK/one-extra-read" > "$WORK/one-extra-read-build.log" 2>&1 ||
  { cat "$WORK/one-extra-read-build.log" >&2; fail "counter sensitivity driver build failed"; }
JYT_ALLOC_STATS=1 "$WORK/one-extra-read" > "$WORK/one-extra-read.txt" 2> "$WORK/one-extra-read.err" ||
  { cat "$WORK/one-extra-read.err" >&2; fail "counter sensitivity driver failed"; }
[ "$(wc -l < "$WORK/one-extra-read.txt")" -eq 9 ] || fail "counter sensitivity receipt must have9lines"
PROBE_H2="$(sed -n 7p "$WORK/one-extra-read.txt")"
PROBE_H22="$(sed -n 8p "$WORK/one-extra-read.txt")"
[ "$PROBE_H2" = 11 ] && [ "$PROBE_H22" = 11 ] ||
  fail "one extra driver read must produce 11/11, got $PROBE_H2/$PROBE_H22"
[ "$(sed -n 9p "$WORK/one-extra-read.txt")" = true ] || fail "counter sensitivity changed response equality"
printf 'receipt: canonical json_get_key_fast=%s one_extra_driver_read=%s/%s\n' "$GKF_H2" "$PROBE_H2" "$PROBE_H22"

# json_get_key_fast is NOT JYT_ALLOC_STATS-gated: same number with the flag off, and the gated counters must read zero.
env -u JYT_ALLOC_STATS "$BIN" > "$WORK/off.txt" 2>/dev/null || fail "driver run failed with the flag off"
printf '0\n0\n0\n0\n0\n0\n%s\n%s\ntrue\n' "$GKF_H2" "$GKF_H22" > "$WORK/off.expected"
cmp "$WORK/off.expected" "$WORK/off.txt" || fail "JYT_ALLOC_STATS off-state semantics changed"

step "5/5 the dispatch-path reads do not copy the request"
# SLOPE first -- it is the shape verdict: a read that copies the whole request costs one clone and one strdup per header.
[ "$C_SLOPE" -le 5 ] || fail "clones grow $C_SLOPE per request header (bound 5; 8 with the request-field reads consuming)"
[ "$SD_SLOPE" -le 13 ] || fail "strdups grow $SD_SLOPE per request header (bound 13; 18 with the request-field reads consuming)"

# LEVELS second, for the reads that are not per-header; 140 and not 160 because the tightest single-site revert (secure-headers) only costs +6 over the measured 136.
[ "$C_H2" -le 140 ] || fail "clones per dispatch regressed: $C_H2 > 140 (a dispatch-path read went back to copying)"
[ "$C_H22" -le 240 ] || fail "clones per dispatch at 22 headers regressed: $C_H22 > 240"
# 320 is the MEASURED floor, not a margin: it still contains ~15 strdups from hey_stdlib_executable_anchor_root, so when wresolvecache lands this must be tightened again (expect ~305). Measure and lower it; never raise it.
[ "$SD_H2" -le 320 ] || fail "strdups per dispatch regressed: $SD_H2 > 320 (ratcheted floor; see note above)"

echo 'llvm web dispatch read-borrow regression ok'
