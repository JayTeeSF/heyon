#!/usr/bin/env sh
# A closing delimiter with nothing to close, or of the wrong kind, is refused at its line and column by both
# front ends (the interpreter's C front end, which heyc shared before stage 0 was deleted, and the self-hosted
# parser) before anything runs or is emitted; balanced code is unaffected. RED: an accepted fixture, a wrong
# line/column, a wrong balanced transcript.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
FIX=test/fixtures/unbalanced_delimiters
OUT=build/regression-unbalanced-delimiters
rm -rf "$OUT"
mkdir -p "$OUT"
fail() { echo "unbalanced delimiters: $*" >&2; exit 1; }
for tool in build/jyt-selfc; do
  [ -x "$tool" ] || fail "$tool is missing (run make $tool)"
done

refused() { # name line:col
  expected="$1.jyt:$2: parse error"
  if ./bin/jayotee "$FIX/$1.jyt" >"$OUT/$1.check" 2>&1; then fail "$1: the interpreter accepted it"; fi
  grep -F "$expected" "$OUT/$1.check" >/dev/null || fail "$1: the interpreter said $(head -1 "$OUT/$1.check")"
  if ./bin/jayotee build "$FIX/$1.jyt" -o "$OUT/$1" >"$OUT/$1.build" 2>&1; then fail "$1: the product build accepted it"; fi
  grep -F "$expected" "$OUT/$1.build" >/dev/null || fail "$1: the product build said $(grep -i error "$OUT/$1.build" | head -1)"
}

refused extra_close "6:23"
refused wrong_kind "2:11"

./bin/jayotee "$FIX/balanced.jyt" >"$OUT/balanced.interp.out" 2>&1 || fail 'balanced: the interpreter refused it'
./bin/jayotee build "$FIX/balanced.jyt" -o "$OUT/balanced" >"$OUT/balanced.build" 2>&1 || fail 'balanced: the product build refused it'
printf '{"a":1,"b":[2,3]}\n)\n(\n' > "$OUT/balanced.expected"
"$OUT/balanced" > "$OUT/balanced.out"
cmp "$OUT/balanced.expected" "$OUT/balanced.out" || fail 'balanced: wrong output'
cmp "$OUT/balanced.expected" "$OUT/balanced.interp.out" || fail 'balanced: wrong interpreter output'
printf 'unbalanced delimiters regression ok refused=2 balanced=1\n'
