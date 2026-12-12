#!/usr/bin/env sh
# A value the compiled program allocates for one evaluation is released when that evaluation is done:
# an arithmetic temporary used as an index, the array `put` returns, the C string handed to a
# runtime reader (from_hex, parse_int), and a `for` over an inline array literal left by `return`.
# Each fixture takes its loop count from argv and runs at two sizes. Output is checked everywhere;
# on Darwin `leaks --atExit` must report no leaked block at either size, so nothing scales with the loop.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
. ./test/lib/resolved_route.sh
FIX="$ROOT/test/fixtures/ownership/box_release"
OUT="${BUILD_DIR:-$ROOT/build/gate-box-temporary-release}"
SIZES="${BOX_RELEASE_SIZES:-100 1000}"
rm -rf "$OUT"; mkdir -p "$OUT"
bounded() {
  if command -v gtimeout >/dev/null 2>&1; then gtimeout -k 3 120 "$@";
  elif command -v timeout >/dev/null 2>&1; then timeout -k 3 120 "$@";
  else "$@"; fi
}
failures=0
red() { printf 'RED: %s\n' "$*"; failures=$((failures + 1)); }

for src in "$FIX"/*.jyt; do
  name=$(basename "$src" .jyt)
  dir="$OUT/$name"
  if ! resolved_build "$src" "$dir"; then
    red "$name: build refused: $(grep -v '^selfhost_' "$dir/build.log" | head -1)"
    continue
  fi
  verdict=PASS
  counts=''
  for n in $SIZES; do
    set +e
    bounded "$dir/app" "$n" >"$dir/out.$n" 2>"$dir/err.$n"
    rc=$?
    set -e
    if [ "$rc" -ne 0 ]; then red "$name $n: exit status $rc ($(head -1 "$dir/err.$n"))"; verdict=RED; break; fi
    if ! cmp -s "$FIX/$name.expected" "$dir/out.$n"; then
      red "$name $n: output differs"; diff "$FIX/$name.expected" "$dir/out.$n" | head -8; verdict=RED; break
    fi
    if [ "$(uname -s)" = Darwin ]; then
      leaked=$(leaks --atExit -- "$dir/app" "$n" 2>/dev/null | tee "$dir/leaks.$n" | sed -n 's/^Process [0-9]*: \([0-9]*\) leaks\{0,1\} for.*/\1/p' | head -1)
      if [ -z "$leaked" ]; then red "$name $n: leaks gave no count"; verdict=RED; break; fi
      counts="$counts $n:$leaked"
      if [ "$leaked" -ne 0 ]; then
        red "$name $n: $leaked leaked blocks ($(grep -m1 'ROOT LEAK' "$dir/leaks.$n" | sed 's/^ *//'))"; verdict=RED
      fi
    fi
  done
  [ "$verdict" = PASS ] && printf 'PASS: %s%s\n' "$name" "${counts:+ leaks$counts}"
done

[ "$failures" -eq 0 ] || { printf 'gate_box_temporary_release: %s RED\n' "$failures"; exit 1; }
printf 'gate_box_temporary_release: PASS\n'
