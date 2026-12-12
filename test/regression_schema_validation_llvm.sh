#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-schema-validation-llvm
rm -rf "$OUT"
mkdir -p "$OUT"

cat > "$OUT/expected" <<'OUT'
true
false
schema_invalid
$.count:required
$.name:type
$.tags:minimum_items
$.mode:enum
$.value:one_of
$.metadata.owner:type
$.extra:extra_field
OUT

# stage0 lane retired: stage 0 deleted (the native-C `heyc stage0-build` lane). The interpreter and the product each
[ -x build/jyt-selfc ] || { echo 'schema_validation_llvm: build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }
FIXTURE=test/fixtures/compiler/schema_validation_llvm.jyt
./bin/jayotee "$FIXTURE" >"$OUT/interp.out" 2>"$OUT/interp.err"
cmp "$OUT/expected" "$OUT/interp.out"

./bin/jayotee build --receipt "$FIXTURE" \
  -o "$OUT/llvm" >"$OUT/llvm-build.out" 2>"$OUT/llvm-build.err"
"$OUT/llvm" >"$OUT/llvm.out" 2>"$OUT/llvm.err"
cmp "$OUT/expected" "$OUT/llvm.out"
test ! -s "$OUT/llvm.err"

grep -Fx 'selfhost_consumer=hey-llvm-text' "$OUT/llvm-build.out" >/dev/null
grep -Fx 'selfhost_output_backend=llvm' "$OUT/llvm-build.out" >/dev/null
! grep -F 'native-C compatibility' "$OUT/llvm-build.err" >/dev/null 2>&1

printf 'schema validation LLVM regression ok structured_paths=true object_array_map=true alternatives=true lanes=2\n'
