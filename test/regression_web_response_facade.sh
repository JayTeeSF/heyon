#!/usr/bin/env sh
# Web.* response helpers: the compiled program answers byte-for-byte what the interpreter answers. The in-process facade table, its call counters and the delegation lanes were removed with the runtime stdlib interpreter service (4efb51276), so only the behavior remains to check.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

OUT=build/regression-web-response-facade
rm -rf "$OUT"
mkdir -p "$OUT"

PARITY_SRC=test/fixtures/compiler/web_response_facade_parity.jyt

fail=0
note_fail() { fail=1; echo "WEBFACADE FAIL $*" >&2; }

echo "== receipt: which toolchain =="
echo "driver=./bin/jayotee build"
echo "JYT_COMPILER_BUILD_DIR=${JYT_COMPILER_BUILD_DIR:-<unset, defaults to ./build>}"
echo "JYT_STDLIB_PATH=${JYT_STDLIB_PATH:-<unset>}"
echo "JYT_ROOT=${JYT_ROOT:-<unset>}"

echo "== 1/2 build the parity fixture (the product, hey build; formerly heyc build --backend llvm) =="
[ -x build/jyt-selfc ] || { echo 'WEBFACADE FAIL build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }
./bin/jayotee build "$PARITY_SRC" -o "$OUT/parity" > "$OUT/parity.build.log" 2>&1

echo "== 2/2 byte-identity: interpreted vs compiled =="
./bin/jayotee "$PARITY_SRC" > "$OUT/interpreted.out" 2> "$OUT/interpreted.err"
if [ -s "$OUT/interpreted.err" ]; then
  note_fail "interpreted lane wrote to stderr:"
  cat "$OUT/interpreted.err" >&2
fi
set +e
"$OUT/parity" > "$OUT/compiled.out" 2> "$OUT/compiled.err"
rc=$?
set -e
if [ "$rc" != 0 ]; then note_fail "compiled lane exited $rc"; fi
if [ -s "$OUT/compiled.err" ]; then
  note_fail "compiled lane wrote to stderr:"
  cat "$OUT/compiled.err" >&2
fi

lines=$(wc -l < "$OUT/interpreted.out" | tr -d ' ')
if [ "$lines" -lt 50 ]; then
  note_fail "parity fixture produced only $lines lines; it is meant to cover every helper"
fi
if diff -u "$OUT/interpreted.out" "$OUT/compiled.out" > "$OUT/compiled.diff"; then
  printf 'WEBFACADE OK   byte-identical  interpreted == compiled  (%s lines)\n' "$lines"
else
  note_fail "response bodies differ between interpreted and compiled:"
  cat "$OUT/compiled.diff" >&2
fi
for lane in interpreted compiled; do
  grep -qF 'CANARY Web.content_type:text/html' "$OUT/$lane.out" || \
    note_fail "canary Web.content_type wrong or missing in lane $lane"
done

if [ "$fail" != 0 ]; then
  echo "regression_web_response_facade: FAILED" >&2
  exit 1
fi

printf 'web response facade ok lines=%s lanes=interpreted,compiled canary=Web.content_type\n' "$lines"
