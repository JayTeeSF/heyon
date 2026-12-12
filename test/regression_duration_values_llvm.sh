#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-duration-values-llvm
rm -rf "$OUT"
mkdir -p "$OUT"
# A missing product compiler is a failure, never a skip.
[ -x "$ROOT/build/jyt-selfc" ] || { echo 'duration values: build/jyt-selfc is missing; run make build/jyt-selfc' >&2; exit 1; }
./bin/jayotee build test/fixtures/compiler/duration_values_llvm.jyt -o "$OUT/app" >"$OUT/build.out" 2>"$OUT/build.err"
"$OUT/app" >"$OUT/stdout" 2>"$OUT/stderr"
cat >"$OUT/expected" <<'EXPECTED'
true
300000
2500
0
true
EXPECTED
cmp "$OUT/expected" "$OUT/stdout"
test ! -s "$OUT/stderr"
! grep -F 'native-C compatibility' "$OUT/build.err" >/dev/null 2>&1
printf 'duration values direct LLVM regression ok\n'
