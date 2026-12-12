#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-llvm-stdlib-facade-fast-path
CACHE="${JYT_COMPILER_BUILD_DIR:-$ROOT/build/selfhost-compiler-cache}"
FALSE_BIN="$(command -v false)"
rm -rf "$OUT"
mkdir -p "$OUT" "$CACHE"
rm -f build/llvm-stdlib-facade-fast-path.txt

cat > "$OUT/expected.out" <<'OUT'
["/tmp/a|pre|pre_a|a","/tmp/b|pre|pre_b|b"]
["packages"]
OUT

cat > "$OUT/expected-file.txt" <<'OUT'
/tmp/a|pre|pre_a|a
/tmp/b|pre|pre_b|b
OUT

SOURCE=test/fixtures/compiler/llvm_stdlib_facade_fast_path.jyt

./bin/jayotee "$SOURCE" > "$OUT/source.out" 2> "$OUT/source.err"
cmp "$OUT/expected.out" "$OUT/source.out"
test ! -s "$OUT/source.err"
cmp "$OUT/expected-file.txt" build/llvm-stdlib-facade-fast-path.txt

# The stage-0 compiler host and its HIR/MIR byte comparison with the llvm host are gone:
# stage0 lane retired: stage 0 deleted. The llvm host is the product.
for host in llvm; do
  JYT_COMPILER_BUILD_DIR="$CACHE" \
  ./bin/subcmds/jayotee-selfc \
    --emit-hir "$SOURCE" \
    -o "$OUT/$host.hir" >/dev/null

  JYT_COMPILER_BUILD_DIR="$CACHE" \
  ./bin/subcmds/jayotee-selfc \
    --emit-mir "$SOURCE" \
    -o "$OUT/$host.mir" >/dev/null
done
grep -F '"format":"hey-hir-artifact"' "$OUT/llvm.hir" >/dev/null
grep -F '"format":"hey-mir-artifact"' "$OUT/llvm.mir" >/dev/null
if grep -F 'Collections.empty?(!tasks)' "$OUT/llvm.hir" "$OUT/llvm.mir" >/dev/null; then
  echo 'receiver negation was applied to the collection before empty? dispatch' >&2
  exit 1
fi

# Public compilation lowers stdlib modules directly into native LLVM functions without subprocess delegation.
./bin/jayotee build --keep-ir "$SOURCE" -o "$OUT/from-source" >/dev/null
rm -f build/llvm-stdlib-facade-fast-path.txt
HEY_STDLIB_HEYC="$FALSE_BIN" "$OUT/from-source" > "$OUT/from-source.out" 2> "$OUT/from-source.err"
cmp "$OUT/expected.out" "$OUT/from-source.out"
test ! -s "$OUT/from-source.err"
cmp "$OUT/expected-file.txt" build/llvm-stdlib-facade-fast-path.txt

grep -E 'call .*@hey_(fn|worker)_u[1-9][0-9]*_f[0-9]+\(' "$OUT/from-source.ll" >/dev/null
if grep -E 'call .*@hey_llvm_stdlib_(json_call|direct_facade_call)' "$OUT/from-source.ll"; then
  echo 'retired stdlib service call reappeared' >&2
  exit 1
fi

printf 'LLVM stdlib facade fast path regression ok source=true hosts=1 stage0=retired hir=true mir=true direct_llvm=true worker_safe=true no_compiler_subprocess=true receiver_negation=true\n'
