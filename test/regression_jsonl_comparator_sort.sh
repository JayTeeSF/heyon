#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
tmp=$(mktemp -d)
cleanup() { rm -rf "$tmp"; }
trap cleanup EXIT HUP INT TERM

cat > "$tmp/expected.out" <<'EXPECTED'
2
3
4
1
{"id":2,"pro":true,"duration":1,"db_time":1,"allocations":1}
{"id":3,"pro":false,"duration":10,"db_time":9,"allocations":2}
{"id":4,"pro":false,"duration":10,"db_time":9,"allocations":2}
{"id":1,"pro":false,"duration":10,"db_time":8,"allocations":5}
EXPECTED

./bin/jayotee test/fixtures/compiler/jsonl_comparator_sort.jyt > "$tmp/interpreter.out"
cmp "$tmp/expected.out" "$tmp/interpreter.out"

# The native-C lane is gone: stage0 lane retired: stage 0 deleted.
./bin/jayotee build test/fixtures/compiler/jsonl_comparator_sort.jyt -o "$tmp/llvm" >/dev/null
"$tmp/llvm" > "$tmp/llvm.out"
cmp "$tmp/expected.out" "$tmp/llvm.out"

cp "$tmp/expected.out" "$tmp/input-and-output"
cat > "$tmp/input.jsonl" <<'JSONL'
{"id":1,"pro":false,"duration":10,"db_time":8,"allocations":5}
{"id":2,"pro":true,"duration":1,"db_time":1,"allocations":1}
{"id":3,"pro":false,"duration":10,"db_time":9,"allocations":2}
{"id":4,"pro":false,"duration":10,"db_time":9,"allocations":2}
JSONL


cat > "$tmp/io.expected" <<EXPECTED
$tmp/primary.jsonl
$tmp/primary.jsonl
3
3
atomic
EXPECTED

./bin/jayotee test/fixtures/compiler/jsonl_file_io.jyt "$tmp/primary.jsonl" "$tmp/atomic.jsonl" > "$tmp/io.interpreter"
cmp "$tmp/io.expected" "$tmp/io.interpreter"

./bin/jayotee build test/fixtures/compiler/jsonl_file_io.jyt -o "$tmp/io-llvm" >/dev/null
"$tmp/io-llvm" "$tmp/primary-llvm.jsonl" "$tmp/atomic-llvm.jsonl" > "$tmp/io.llvm"
sed "s|$tmp/primary-llvm.jsonl|$tmp/primary.jsonl|g" "$tmp/io.llvm" > "$tmp/io.llvm.normalized"
cmp "$tmp/io.expected" "$tmp/io.llvm.normalized"

printf 'jsonl comparator sort regression ok stable=true file_io=true interpreter=true llvm=true stage0=retired\n'
