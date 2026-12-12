#!/usr/bin/env sh
# Resolver-owned delete/del identities lower through one declared dynamic-key ABI.
# The shim borrows both boxes, so the original collection and key remain valid.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT="${BUILD_DIR:-$ROOT/build/regression-delete-runtime-abi}"
rm -rf "$OUT"; mkdir -p "$OUT"
# Built with the product compiler and pipeline (stage 0, build/heyc and build/jyt-selfc-pipeline-stage0, is deleted).
for tool in build/jyt-selfc build/jyt-selfc-pipeline-product; do
  [ -x "$ROOT/$tool" ] || { echo "delete_runtime_abi: $tool is missing; run make $tool" >&2; exit 1; }
done
cat > "$OUT/main.jyt" <<'HEY'
program
  let original = {keep: 7, drop: 9}
  let key = "drop"
  let cleaned = delete(original, key)
  says has?(cleaned, "drop")
  says original.drop
  let array = [10, 20, 30]
  let index = 1
  let shortened = del(array, index)
  says len(shortened)
  says array[1]
end
HEY
JYT_ROOT="$ROOT" JYT_STDLIB_PATH="$ROOT/stdlib" JYT_COMPILER_BUILD_DIR="$ROOT/build" \
  JYT_SELFC_BOOTSTRAP_PIPELINE="$ROOT/build/jyt-selfc-pipeline-product" \
  "$ROOT/bin/jayotee" build "$OUT/main.jyt" -o "$OUT/main" >"$OUT/build.log" 2>&1 || {
    cat "$OUT/build.log" >&2; exit 1;
  }
"$OUT/main" >"$OUT/out" 2>"$OUT/err"
printf 'false\n9\n2\n20\n' >"$OUT/expected"
cmp "$OUT/expected" "$OUT/out"
printf '%s\n' 'delete_runtime_abi=PASS dynamic-key resolver-owned borrow-borrow owned-result original-survives'
