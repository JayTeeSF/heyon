#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-iteration-collection-ergonomics
rm -rf "$OUT"
mkdir -p "$OUT"

cat > "$OUT/expected" <<'EXPECTED'
time=0
time=1
time=2
each=1
each=2
each=3
indexed=0:1
indexed=1:2
indexed=2:3
[2,4,6]
6
EXPECTED

./bin/jayotee test/fixtures/compiler/iteration_collection_ergonomics.jyt >"$OUT/interpreter.out"
cmp "$OUT/expected" "$OUT/interpreter.out"

# The native-C lane is gone: stage0 lane retired: stage 0 deleted.
./bin/jayotee build test/fixtures/compiler/iteration_collection_ergonomics.jyt -o "$OUT/llvm" >"$OUT/llvm-build.out" 2>"$OUT/llvm-build.err"
"$OUT/llvm" >"$OUT/llvm.out"
cmp "$OUT/expected" "$OUT/llvm.out"
test ! -s "$OUT/llvm-build.err"

cat > "$OUT/stream.jyt" <<'HEY'
import 'stdlib:Streams'
fn double(value)
  return value * 2
end
program
  let results = [1, 2, 3].map(double, workers: 2).collect()
  says results.to_json
end
HEY
./bin/jayotee build "$OUT/stream.jyt" -o "$OUT/stream" >/dev/null
[ "$("$OUT/stream")" = '[2,4,6]' ]

printf '%s\n' 'iteration collection ergonomics regression ok times=true each=true each_with_index=true eager_map=true reduce=true explicit_parallel_stream=true lanes=2 stage0=retired'
