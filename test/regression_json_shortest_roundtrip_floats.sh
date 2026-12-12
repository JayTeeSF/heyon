#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
tmp=$(mktemp -d)
cleanup() { rm -rf "$tmp"; }
trap cleanup EXIT HUP INT TERM

cat > "$tmp/expected" <<'OUT'
[0.1,1.0,-0.0,1.2345678901234567,1e5,1e-7,0.30000000000000004]
[0.1,1.0,-0.0,1.2345678901234567,1e5,1e-7,0.30000000000000004]
0.1
1.0
-0.0
OUT

./bin/jayotee test/fixtures/compiler/json_shortest_roundtrip_floats.jyt > "$tmp/interpreter"
cmp "$tmp/expected" "$tmp/interpreter"

# The native-C lane is gone: stage0 lane retired: stage 0 deleted.
./bin/jayotee build test/fixtures/compiler/json_shortest_roundtrip_floats.jyt -o "$tmp/llvm" >/dev/null
"$tmp/llvm" > "$tmp/llvm.out"
cmp "$tmp/expected" "$tmp/llvm.out"

expect_nonfinite_rejected() {
  label=$1
  shift
  set +e
  "$@" > "$tmp/$label.out" 2> "$tmp/$label.err"
  status=$?
  set -e
  # Uncaught runtime failures exit 1 under Maintainer Ruling B3 with empty stdout.
  if [ "$status" -ne 1 ] || [ -s "$tmp/$label.out" ]; then
    echo "nonfinite-not-rejected lane=$label status=$status stdout_bytes=$(wc -c < "$tmp/$label.out" | tr -d ' ') (expected: exit 1, empty stdout, non-finite refusal)" >&2
  fi
  test "$status" -eq 1
  test ! -s "$tmp/$label.out"
  grep -E 'JSON cannot encode a non-finite float|JSON float out of range' "$tmp/$label.err" >/dev/null
}

expect_nonfinite_rejected interpreter ./bin/jayotee test/fixtures/compiler/json_nonfinite_rejected.jyt
./bin/jayotee build test/fixtures/compiler/json_nonfinite_rejected.jyt -o "$tmp/nonfinite-llvm" >/dev/null
expect_nonfinite_rejected llvm "$tmp/nonfinite-llvm"

printf 'json shortest-roundtrip float regression ok finite=true exact_roundtrip=true float_kind=true negative_zero=true nonfinite_rejected=true interpreter=true llvm=true stage0=retired\n'
