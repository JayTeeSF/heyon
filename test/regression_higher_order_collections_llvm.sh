#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-higher-order-collections-llvm
rm -rf "$OUT"
mkdir -p "$OUT"
# A missing product compiler is a failure, never a skip.
[ -x "$ROOT/build/jyt-selfc" ] || { echo 'higher-order collections: build/jyt-selfc is missing; run make build/jyt-selfc' >&2; exit 1; }
./bin/jayotee build test/fixtures/compiler/higher_order_collections_llvm.jyt -o "$OUT/app" >"$OUT/build.out" 2>"$OUT/build.err"
"$OUT/app" >"$OUT/stdout" 2>"$OUT/stderr"
cat >"$OUT/expected" <<'EXPECTED'
[2,4,6,8,10]
[2,4]
15
4
true
false
[3,6,9]
[4,5]
EXPECTED
cmp "$OUT/expected" "$OUT/stdout"
test ! -s "$OUT/stderr"
! grep -F 'native-C compatibility' "$OUT/build.err" >/dev/null 2>&1
printf 'higher-order collections direct LLVM regression ok\n'
