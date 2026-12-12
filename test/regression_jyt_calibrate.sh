#!/usr/bin/env sh
# `hey calibrate` caches five positive nanosecond costs per toolchain build and machine, and Cost.*_ns() then reports them as calibrated.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT HUP INT TERM
export JYT_CACHE_HOME="$OUT/cache"
unset HTGZ_KEEP_CACHE_HOME
export JYT_HTGZ_KEEP_CACHE_HOME=1

cat > "$OUT/before.jyt" <<'HEY'
import 'stdlib:Cost'
program
  says Cost.source()
end
HEY
before=$(./bin/jayotee "$OUT/before.jyt")
[ "$before" = "built-in" ] || { echo "expected built-in costs before calibration, got: $before" >&2; exit 1; }

./bin/jayotee calibrate > "$OUT/calibrate.log"
cache=$(find "$OUT/cache/calibration" -name '*.json' | head -1)
[ -n "$cache" ] || { echo "hey calibrate wrote no cache" >&2; cat "$OUT/calibrate.log" >&2; exit 1; }
for name in function_call_ns actor_message_ns pool_item_ns job_item_ns stream_element_ns; do
  grep -Eq "\"$name\":[1-9][0-9]*" "$cache" || { echo "cache lacks a positive $name: $(cat "$cache")" >&2; exit 1; }
done

cat > "$OUT/after.jyt" <<'HEY'
import 'stdlib:Cost'
program
  says Cost.source()
  says Cost.job_item_ns() > 0
end
HEY
after=$(./bin/jayotee "$OUT/after.jyt")
expected=$(printf 'calibrated\ntrue')
[ "$after" = "$expected" ] || { echo "expected calibrated costs after calibration, got: $after" >&2; exit 1; }
echo "PASS: hey calibrate caches the five costs and Cost.*_ns() reports them"
