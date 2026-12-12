#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-binding-id-phase-contract
CACHE="${JYT_COMPILER_BUILD_DIR:-$ROOT/build}"
rm -rf "$OUT"
mkdir -p "$OUT" "$CACHE"
cp test/fixtures/compiler/binding_id_phase_contract.jyt "$OUT/source.jyt"

cat > "$OUT/expected.out" <<'OUT'
6
9
7
OUT

# The parse artifact must be deterministic and carry enough source identity to emit HIR without rereading the source.
./bin/jayotee phase ast "$OUT/source.jyt" -o "$OUT/one.ast.json" >/dev/null
./bin/jayotee phase ast "$OUT/source.jyt" -o "$OUT/two.ast.json" >/dev/null
cmp "$OUT/one.ast.json" "$OUT/two.ast.json"
./bin/jayotee phase hir "$OUT/one.ast.json" -o "$OUT/from-ast.hir" >/dev/null
./bin/jayotee phase mir "$OUT/from-ast.hir" -o "$OUT/from-hir.mir" >/dev/null

grep -F -x 'bindings hey-binding-v1' "$OUT/from-ast.hir" >/dev/null
grep -F -x 'bindings hey-binding-v1' "$OUT/from-hir.mir" >/dev/null
grep -E '^  binding b[0-9]+ param values:Value$' "$OUT/from-ast.hir" >/dev/null
grep -E '^  local b[0-9]+ total:Int = 0$' "$OUT/from-ast.hir" >/dev/null
grep -E '^  for b[0-9]+ value in values$' "$OUT/from-ast.hir" >/dev/null
grep -E '^  binding b[0-9]+ param values:boxed$' "$OUT/from-hir.mir" >/dev/null
grep -E '^  local b[0-9]+ total:i64 = 0$' "$OUT/from-hir.mir" >/dev/null
grep -E '^  control boxed for b[0-9]+ value in values$' "$OUT/from-hir.mir" >/dev/null
grep -E '^actor binding_id_probe\(marker:Actor\)$|^actor binding_id_probe\(marker:Value\)$' "$OUT/from-ast.hir" >/dev/null
grep -E '^  binding b[0-9]+ param marker:(Actor|Value)$' "$OUT/from-ast.hir" >/dev/null
grep -E '^actor binding_id_probe\(marker:actor\)$|^actor binding_id_probe\(marker:boxed\)$' "$OUT/from-hir.mir" >/dev/null
grep -E '^  binding b[0-9]+ param marker:(actor|boxed)$' "$OUT/from-hir.mir" >/dev/null
grep -E '^  local b[0-9]+ probe:actor = spawn binding_id_probe\(1\)$' "$OUT/from-hir.mir" >/dev/null

# Both compiler hosts must agree on the same IDs and artifacts.
for host in native-c llvm; do
  JYT_COMPILER_BUILD_DIR="$CACHE" \
  ./bin/subcmds/jayotee-selfc \
    --sidecar-dir "$OUT/$host-hir-sidecars" \
    --emit-hir "$OUT/source.jyt" -o "$OUT/$host.hir" >/dev/null
  JYT_COMPILER_BUILD_DIR="$CACHE" \
  ./bin/subcmds/jayotee-selfc \
    --sidecar-dir "$OUT/$host-mir-sidecars" \
    --emit-mir "$OUT/source.jyt" -o "$OUT/$host.mir" >/dev/null
done
cmp "$OUT/native-c.hir" "$OUT/llvm.hir"
cmp "$OUT/native-c.mir" "$OUT/llvm.mir"
cmp "$OUT/from-ast.hir" "$OUT/llvm.hir"
cmp "$OUT/from-hir.mir" "$OUT/llvm.mir"

# The MIR is a complete replay boundary: the source is deleted here on purpose, so nothing below may reread it.
rm "$OUT/source.jyt"
./bin/jayotee phase llvm "$OUT/from-hir.mir" -o "$OUT/app.ll"
./bin/jayotee phase build "$OUT/from-hir.mir" -o "$OUT/app" >/dev/null
"$OUT/app" > "$OUT/app.out" 2> "$OUT/app.err"
cmp "$OUT/expected.out" "$OUT/app.out"
test ! -s "$OUT/app.err"

grep -E '%b[0-9]+\.(addr|obj)' "$OUT/app.ll" >/dev/null
if grep -E '%[A-Za-z_][A-Za-z0-9_]*__scope[0-9]+\.(addr|obj)' "$OUT/app.ll" >/dev/null; then
  echo 'LLVM inferred local identity from a scope-suffixed source name' >&2
  exit 1
fi

printf 'binding ID phase contract regression ok ast=true hir=true mir=true actor_params=true actor_locals=true hosts=2 replay_without_source=true direct_llvm=true string_scope_inference=false\n'
