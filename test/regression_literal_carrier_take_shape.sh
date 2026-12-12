#!/usr/bin/env sh
# Assert the DISCRIMINATION, in both directions: `_take` everywhere is a use-after-free that never moves maxRSS, `_take` nowhere is the leak specs/language/1238 already catches.
# The native lane (`heyc build --emit-ll`) and its cross-emitter count comparison are gone: stage0 lane retired: stage 0 deleted. The Hey lane is the product.
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/hey-take-shape.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT INT TERM

fail() {
  echo "regression_literal_carrier_take_shape: FAIL: $1" >&2
  exit 1
}

SRC="$WORK/carrier_shape.jyt"
cat > "$SRC" <<'HEY'
program
  let borrowed_source = {n: 1}
  let fresh_nested = {status: 200, headers: {ct: 'text/plain'}, body: 'ok'}
  let borrowing = {inner: borrowed_source}
  let fresh_array = [{a: 'b'}]
  says fresh_nested.status
  says borrowing.inner.n
  says borrowed_source.n
  says fresh_array[0].a
end
HEY

# ---- step 1: emit the IR on the product lane ---------------------------
HEY_LL="$WORK/hey_lane.ll"
JYT_CACHE_HOME="$WORK/cache" ./bin/jayotee build --keep-ir "$SRC" -o "$WORK/hey_lane" >"$WORK/hey.log" 2>&1 || true
# A link failure is not fatal here: hey-selfc writes <out>.ll either way and the IR is all this gate reads.
[ -f "$HEY_LL" ] || fail "step 1 (Hey lane left no textual IR; see $WORK/hey.log)"

for lane in hey; do
  LL="$HEY_LL"

  # Step 2: uniquely owned dead-after-put nested record carrier routes to put_key_value_owned_take (or _take_ic) or flat_slot_store_value(..., i64 1).
  grep -Eq 'call ptr @jyt_llvm_json_put_key_value_owned_take(_ic)?\(|call void @jyt_llvm_flat_slot_store_value\([^)]*, i64 1\)' "$LL" \
    || fail "step 2/$lane (no take store: the fresh nested carrier is being cloned and abandoned again)"

  # Step 3: `{inner: borrowed_source}` keeps borrowed_source live afterwards, so it must keep a cloning shim (take=0).
  grep -Eq 'call ptr @jyt_llvm_json_put_key_value_owned_ic\(|call void @jyt_llvm_flat_slot_store_value\([^)]*, i64 0\)' "$LL" \
    || fail "step 3/$lane (the cloning store is GONE: the live carrier is being consumed -- this is a double free, not a leak fix)"
done

if [ -x "$WORK/hey_lane" ]; then
  OUT_TXT="$(JYT_RC_ASSERT=1 "$WORK/hey_lane")"
  [ "$OUT_TXT" = "$(printf '200\n1\n1\nb')" ] || fail "step 4 (unexpected runtime output: $OUT_TXT)"
fi

# Step 4 (the native-versus-Hey take/no-take count comparison) went with the native emitter: stage 0 deleted.

echo "regression_literal_carrier_take_shape: PASS (fresh carriers taken, borrowed carrier cloned; stage0=retired)"
