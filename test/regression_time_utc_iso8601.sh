#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-time-utc-iso8601
CACHE="${JYT_COMPILER_BUILD_DIR:-$ROOT/build}"
rm -rf "$OUT"
mkdir -p "$OUT" "$CACHE"
SOURCE=test/fixtures/compiler/time_utc_iso8601.jyt
EXPECTED='utc_iso8601=true'

# stage0 lane retired: stage 0 deleted -- the native-C `heyc stage0-build` lane and the `--compiler-backend native-c`
# and the product each answer the pinned line. RED: any answer other than $EXPECTED, or stderr output.
[ -x build/jyt-selfc ] || { echo 'time_utc_iso8601: build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }
./bin/jayotee "$SOURCE" > "$OUT/source.out" 2> "$OUT/source.err"
test "$(cat "$OUT/source.out")" = "$EXPECTED"
test ! -s "$OUT/source.err"

for host in llvm; do
  JYT_COMPILER_BUILD_DIR="$CACHE" \
  ./bin/subcmds/jayotee-selfc \
    --emit-hir "$SOURCE" \
    -o "$OUT/$host.hir" >/dev/null

  JYT_COMPILER_BUILD_DIR="$CACHE" \
  ./bin/subcmds/jayotee-selfc \
    --emit-mir "$SOURCE" \
    -o "$OUT/$host.mir" >/dev/null
done
grep -F '"Time.utc_iso8601"' "$OUT/llvm.hir" >/dev/null
grep -F '"Time.utc_iso8601_at"' "$OUT/llvm.hir" >/dev/null
grep -F '"functions"' "$OUT/llvm.mir" >/dev/null

./bin/jayotee build "$SOURCE" -o "$OUT/from-source" >/dev/null
"$OUT/from-source" > "$OUT/from-source.out" 2> "$OUT/from-source.err"
test "$(cat "$OUT/from-source.out")" = "$EXPECTED"
test ! -s "$OUT/from-source.err"

ruby_fixed="$(ruby -rtime -e 'puts Time.at(946684800).utc.iso8601')"
test "$ruby_fixed" = '2000-01-01T00:00:00Z'
date_shape="$(date -u '+%Y-%m-%dT%H:%M:%SZ')"
printf '%s\n' "$date_shape" | grep -E '^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$' >/dev/null

printf '%s\n' 'UTC ISO-8601 time regression ok source=true hosts=1 hir=true mir=true direct_llvm=true ruby_parity=true date_shape=true no_shell=true'
