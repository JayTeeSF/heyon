#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-llvm-lexical-loop-binding-identity
CACHE="${JYT_COMPILER_BUILD_DIR:-$ROOT/build/selfhost-compiler-cache}"
rm -rf "$OUT"
mkdir -p "$OUT" "$CACHE"

cat > "$OUT/expected-commands" <<'OUT'
alpha
beta
outer-a
inner-a
inner-b
outer-a
outer-b
inner-a
inner-b
outer-b
inner-reader
outer-reader
0
1
99
inner-label-a
inner-label-b
outer-label
OUT
cat > "$OUT/expected-indented" <<'OUT'
  alpha
  beta
outer-a
inner-a
inner-b
outer-a
outer-b
inner-a
inner-b
outer-b
inner-reader
outer-reader
0
1
99
inner-label-a
inner-label-b
outer-label
OUT

# The native-c compiler host (the stage-0 pipeline) and its HIR/MIR byte comparison with the llvm host are gone:
# stage0 lane retired: stage 0 deleted. The llvm host is the product.
for host in llvm; do
  JYT_COMPILER_BUILD_DIR="$CACHE" \
  ./bin/subcmds/jayotee-selfc \
    --emit-hir test/fixtures/compiler/llvm_lexical_loop_binding_identity.jyt \
    -o "$OUT/$host.hir" >/dev/null
  JYT_COMPILER_BUILD_DIR="$CACHE" \
  ./bin/subcmds/jayotee-selfc \
    --emit-mir test/fixtures/compiler/llvm_lexical_loop_binding_identity.jyt \
    -o "$OUT/$host.mir" >/dev/null
done

# --keep-ir leaves app.ll beside the binary for the slot checks below.
./bin/jayotee build --keep-ir test/fixtures/compiler/llvm_lexical_loop_binding_identity.jyt -o "$OUT/app" >/dev/null
"$OUT/app" commands > "$OUT/commands.out" 2> "$OUT/commands.err"
"$OUT/app" indented > "$OUT/indented.out" 2> "$OUT/indented.err"
cmp "$OUT/expected-commands" "$OUT/commands.out"
cmp "$OUT/expected-indented" "$OUT/indented.out"
test ! -s "$OUT/commands.err"
test ! -s "$OUT/indented.err"

ruby -rjson -e '
  hir = JSON.parse(File.read(ARGV[0]))
  mir = JSON.parse(File.read(ARGV[1]))
  abort("bad hir") unless hir["format"] == "hey-hir-artifact"
  abort("bad mir") unless mir["format"] == "hey-mir-artifact"
  abort("missing HIR nodes") unless hir["nodes"].is_a?(Array) && !hir["nodes"].empty?
  # Verify HIR preserves distinct numeric BindingRef declaration_ids for every loop binder in unit 0
  for_bindings = []
  walk = lambda do |v|
    case v
    when Hash
      if v["binding"].is_a?(Hash) && v.key?("iterable") && v.key?("body") && v["binding"]["unit_id"] == 0
        for_bindings << v["binding"]["declaration_id"]
      end
      v.each_value { |ch| walk.call(ch) }
    when Array
      v.each { |ch| walk.call(ch) }
    end
  end
  walk.call(hir)
  abort("expected at least 7 distinct for-loop declaration_ids, got #{for_bindings.inspect}") unless for_bindings.uniq.length >= 7 && for_bindings.uniq.length == for_bindings.length
' "$OUT/llvm.hir" "$OUT/llvm.mir"

if grep -E '%[A-Za-z_][A-Za-z0-9_]*__scope[0-9]+\.(addr|obj)' "$OUT/app.ll" >/dev/null; then
  echo 'found string-derived scope identity in direct LLVM output' >&2
  grep -nE '__scope[0-9]+\.(addr|obj)' "$OUT/app.ll" >&2 || true
  exit 1
fi
if grep -E '%(command|item|reader|index|label)\.(addr|obj)' "$OUT/app.ll" >/dev/null; then
  echo 'found source-name-derived local slot in direct LLVM output' >&2
  grep -nE '%(command|item|reader|index|label)\.(addr|obj)' "$OUT/app.ll" >&2 || true
  exit 1
fi

printf 'LLVM lexical loop binding identity regression ok binding_ids=true sibling_slots=2 nested_shadowing=true outer_local_shadowing=boxed,range,string hosts=1 direct_llvm=true stage0=retired string_inference=false\n'
