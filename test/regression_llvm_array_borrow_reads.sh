#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
WORK=build/regression-llvm-array-borrow-reads
rm -rf "$WORK"
mkdir -p "$WORK"
cat > "$WORK/program.jyt" <<'HEY'
program
  let values = ['a','b','c','d','e','f','g','h','i','j']
  let reset = reset_allocations()
  let index = 0
  let total = 0
  while index < values.length
    let item = values[index]
    set total = total + item.length
    set index = index + 1
  end
  let stats = allocations()
  says total
  says get(stats, 'clones')
end
HEY
./bin/jayotee build "$WORK/program.jyt" -o "$WORK/program" >/dev/null
# The allocation counters are opt-in: JYT_ALLOC_STATS must be exported here or `clones` reads 0.
JYT_ALLOC_STATS=1 "$WORK/program" > "$WORK/stdout.txt" 2>/dev/null
printf '10\n0\n' > "$WORK/expected.txt"
cmp "$WORK/expected.txt" "$WORK/stdout.txt"
echo 'llvm array reads borrow collection regression ok'
