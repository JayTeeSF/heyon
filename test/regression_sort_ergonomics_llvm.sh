#!/usr/bin/env sh
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

OUT="build/regression-sort-ergonomics-llvm"
APP="$OUT/app"
STDOUT="$OUT/stdout.txt"
STDERR="$OUT/stderr.txt"
EXPECTED="$OUT/expected.txt"

rm -rf "$OUT"
mkdir -p "$OUT"

[ -x build/jyt-selfc ] || { echo 'sort_ergonomics_llvm: build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }
./bin/jayotee build test/fixtures/compiler/sort_ergonomics_llvm.jyt -o "$APP" > "$OUT/build.stdout" 2> "$OUT/build.stderr"
"$APP" > "$STDOUT" 2> "$STDERR"

cat > "$EXPECTED" <<'EXPECTED'
["ada","alan","grace","linus"]
["linus","grace","ada","alan"]
["a","b","c"]
["c","b","a"]
["v0.2.0","v0.2.2","v0.2.10"]
["A2","a2","v2","v02"]
EXPECTED

cmp "$EXPECTED" "$STDOUT"
test ! -s "$STDERR"
! grep -F 'stdlib delegation' "$OUT/build.stderr" "$STDERR" >/dev/null 2>&1

printf 'direct LLVM sort ergonomics regression ok\n'
