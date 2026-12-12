#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-llvm-expression-closure
CACHE="${JYT_COMPILER_BUILD_DIR:-$ROOT/build/selfhost-compiler-cache}"
rm -rf "$OUT"
mkdir -p "$OUT" "$CACHE"
cat > "$OUT/expected" <<'OUT'
Hello, Hey person
42
big
5
OUT

# The native-c compiler host (the stage-0 pipeline) and its byte comparison with the llvm host are gone:
# stage0 lane retired: stage 0 deleted. The llvm host is the product.
for host in llvm; do
  JYT_COMPILER_BUILD_DIR="$CACHE" \
  ./bin/subcmds/jayotee-selfc \
    --emit-hir test/fixtures/compiler/llvm_expression_closure.jyt \
    -o "$OUT/$host.hir" >/dev/null
  JYT_COMPILER_BUILD_DIR="$CACHE" \
  ./bin/subcmds/jayotee-selfc \
    --emit-mir test/fixtures/compiler/llvm_expression_closure.jyt \
    -o "$OUT/$host.mir" >/dev/null
done

ruby -rjson -e '
  hir_raw = File.read(ARGV[0])
  mir_raw = File.read(ARGV[1])
  hir = JSON.parse(hir_raw)
  mir = JSON.parse(mir_raw)
  abort("bad hir") unless hir["format"] == "hey-hir-artifact"
  abort("bad mir") unless mir["format"] == "hey-mir-artifact"
  %w[greet double classify centered].each do |fn_name|
    abort("missing #{fn_name} in HIR") unless hir_raw.include?("\"#{fn_name}\"")
  end
  abort("missing Hello literal in HIR") unless hir_raw.include?("Hello, ")
  abort("missing big literal in HIR") unless hir_raw.include?("\"big\"")
' "$OUT/llvm.hir" "$OUT/llvm.mir"

./bin/jayotee build --keep-ir test/fixtures/compiler/llvm_expression_closure.jyt -o "$OUT/mir-llvm" >/dev/null
grep -E 'define .*@(hey_fn_u0_entry|hey_(fn|worker)_u0_f)[0-9]+\(' "$OUT/mir-llvm.ll" >/dev/null
"$OUT/mir-llvm" >"$OUT/mir-llvm.out" 2>"$OUT/mir-llvm.err"
cmp "$OUT/expected" "$OUT/mir-llvm.out"
test ! -s "$OUT/mir-llvm.err"

printf 'llvm expression closure regression ok string_parameter=true implicit_return=true parenthesized_arithmetic=true hosts=1 direct_llvm=true stage0=retired\n'
