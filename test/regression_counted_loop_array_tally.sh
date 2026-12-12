#!/usr/bin/env sh
# A counted loop that increments elements of a loop-carried integer array read
# through a checked dynamic->Int conversion must compile (JytMirVerify must
# recompute the same trip-count bound JytMirFacts proved) and run correctly
# under JYT_RC_ASSERT=1, including the promoting path from near INT64_MAX.
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

OUT=build/regression-counted-loop-array-tally
rm -rf "$OUT"
mkdir -p "$OUT"

[ -x build/jyt-selfc ] || { echo 'counted_loop_array_tally: build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }
if ! ./bin/jayotee build test/fixtures/compiler/counted_loop_array_tally.jyt -o "$OUT/tally" >"$OUT/build.out" 2>"$OUT/build.err"; then
  echo 'counted_loop_array_tally: build refused:' >&2
  cat "$OUT/build.err" >&2
  exit 1
fi

JYT_RC_ASSERT=1 "$OUT/tally" >"$OUT/stdout" 2>"$OUT/stderr"
printf '[1,2,1]\n[0,0,0]\n[0,0,0]\n[0,0,7]\n[9223372036854775809,1]\n' >"$OUT/expected"
cmp "$OUT/expected" "$OUT/stdout"
test ! -s "$OUT/stderr"

printf 'counted loop array tally regression ok\n'
