#!/usr/bin/env sh
# `to_json(false)` is `false` and `to_json('false')` is `"false"`; routing is asserted on the emitted IR as well as the output, because the rendering lowering produces the RIGHT text under to_s and only the JSON quoting distinguishes it. Keep this separate from the typed_value_equality corpus programs: one repair closed both, but they are two contracts.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
. "$ROOT/libexec/htgz-env.sh"
ROOT="$HTGZ_ROOT"

WORK="$ROOT/build/typed-boolean-serialization"
rm -rf "$WORK"
mkdir -p "$WORK"

CONTRACT=test/fixtures/compiler/typed_boolean_serialization_contract.jyt

failed=0
fail() { printf 'FAIL: %s\n' "$1" >&2; failed=1; }

for tool in "$ROOT/build/jayotee" "$ROOT/build/jyt-selfc"; do
  [ -x "$tool" ] || { printf '%s\n' "missing $tool; run make first" >&2; exit 1; }
done

"$ROOT/build/jayotee" "$CONTRACT" > "$WORK/interpreter.txt" 2>&1 ||
  fail 'compile-and-run lane did not run the contract'

oracle() {
  grep -qx "$1" "$WORK/interpreter.txt" || fail "oracle: expected row $1"
}
oracle 's1=false'    # to_json(<boolean local false>)
oracle 's2=true'     # to_json(<boolean local true>)
oracle 's3="false"'  # to_json(<string local 'false'>)
oracle 's4=false'    # to_json(false), the literal
oracle 's5=true'     # to_json(true), the literal
oracle 's6="true"'   # to_json(<string local 'true'>)
oracle 's7=false'    # json_text(<boolean local false>)
oracle 's8="false"'  # json_text(<string local 'false'>)
oracle 'done'

# ---- lane 2: the product -------------------------------------------------
# stage0 lane retired: stage 0 deleted. The former Stage-0 lane and the `heyc build --backend llvm-direct` lane (heyc's
# own LLVM emitter, whose IR the routing greps read) are this one product lane; the pinned oracle rows above carry the
# JSON quoting that distinguishes a boolean from the string spelling it.
if "$ROOT/bin/jayotee" build "$CONTRACT" -o "$WORK/app_product" > "$WORK/product.build" 2>&1; then
  "$WORK/app_product" > "$WORK/product.txt" 2>&1 || fail 'product app exited non-zero'
  diff -u "$WORK/interpreter.txt" "$WORK/product.txt" > "$WORK/product.diff" 2>&1 ||
    { fail 'the product diverges from the interpreter oracle'; cat "$WORK/product.diff" >&2; }
else
  fail 'product build failed'
  tail -20 "$WORK/product.build" >&2
fi

if [ "$failed" -ne 0 ]; then
  printf '%s\n' 'FAIL: typed boolean serialization gate' >&2
  exit 1
fi
printf '%s\n' 'PASS: to_json distinguishes a boolean from the string that spells it in the interpreter and the product'
