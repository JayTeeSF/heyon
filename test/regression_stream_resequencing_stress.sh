#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-stream-resequencing-stress
mkdir -p "$OUT"
# Built by the product (`hey build`; formerly heyc build, stage 0 deleted).
[ -x build/jyt-selfc ] || { echo 'stream_resequencing_stress: build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }
./bin/jayotee build test/fixtures/compiler/stream_resequencing_app.jyt -o "$OUT/resequence" >/dev/null
printf '4,3,2,1\n1,2,3,4\n' > "$OUT/expected"
i=1
while [ "$i" -le 20 ]; do
  "$OUT/resequence" > "$OUT/actual"
  cmp "$OUT/expected" "$OUT/actual"
  i=$((i + 1))
done
printf 'stream resequencing stress regression ok runs=20\n'
