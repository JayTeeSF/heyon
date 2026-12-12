#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-thin-job-declaration-stress
rm -rf "$OUT"
mkdir -p "$OUT"
# Built by the product (`hey build`; formerly heyc build, stage 0 deleted).
[ -x build/jyt-selfc ] || { echo 'thin_job_declaration_stress: build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }
./bin/jayotee build test/fixtures/compiler/thin_job_syntax_app.jyt -o "$OUT/thin" >/dev/null
printf '40\n42\n' > "$OUT/expected"
run=1
while [ "$run" -le 20 ]; do
  "$OUT/thin" > "$OUT/run-$run.out"
  cmp "$OUT/expected" "$OUT/run-$run.out"
  run=$((run + 1))
done
printf 'thin Job declaration stress regression ok runs=20\n'
