#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-parallel-streams-stress
rm -rf "$OUT"
mkdir -p "$OUT"
./bin/jayotee build test/fixtures/compiler/parallel_streams_app.jyt -o "$OUT/streams" >/dev/null
printf '7,9,11,13\n4\n2\ntrue\n' > "$OUT/expected"
i=0
while [ "$i" -lt 20 ]; do
  "$OUT/streams" > "$OUT/run-$i.out"
  cmp "$OUT/expected" "$OUT/run-$i.out"
  i=$((i + 1))
done
printf 'parallel streams stress regression ok runs=20\n'
