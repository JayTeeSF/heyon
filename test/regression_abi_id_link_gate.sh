#!/usr/bin/env sh
# INV-1 stdlib-archive ABI identity gate: abi_id drift must be a LINK failure (the id is encoded in a symbol name), never a constructor/startup check inside an already-shipped binary; every negative step is paired with a positive control through the identical recipe, and two link shapes are covered because neither implies the other.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

OUT=build/regression-abi-id-link-gate
rm -rf "$OUT"
mkdir -p "$OUT"

CC="${JYT_LLVM_CC:-${CLANG:-cc}}"
HEADER=runtime/jyt_abi_id.h
CONSUMER=test/fixtures/compiler/abi_id_link_consumer.c
MAIN=test/fixtures/compiler/abi_id_link_main.c
ANCHOR=test/fixtures/compiler/abi_id_link_anchor.c
PROBE=test/fixtures/compiler/abi_id_link_probe.jyt
# Production runtime-object flags, verbatim from tc_runtime_unit_args in tools/jyt_toolchain_core.jyt (formerly heyc_runtime_object_identity in the deleted runtime/heyc.c); an -O0 fixture would prove nothing, since dead-code elimination happens before the object is emitted.
PROD_CFLAGS="-O3 -DNDEBUG -std=c11"

fail_step() {
  echo "regression_abi_id_link_gate: FAILED at $1" >&2
  exit 1
}

echo "== step 1: abi_id is generation-verified (drift fails here, not at link) =="
./bin/jayotee tools/jyt_abi_id.jyt --verify > "$OUT/verify.out" 2>&1 || {
  cat "$OUT/verify.out" >&2
  fail_step "step 1 (jyt_abi_id.jyt --verify)"
}
cat "$OUT/verify.out"
grep -q 'abi_id_ok=true' "$OUT/verify.out" || fail_step "step 1 (no abi_id_ok=true receipt)"
# The receipt must carry the runtime-registry scope statement for the active signature list.
grep -q 'signature_scope=runtime-registry' "$OUT/verify.out" \
  || fail_step "step 1 (receipt omits the runtime-registry signature-list scope statement)"
grep -q 'layout_source=compile-time-probe' "$OUT/verify.out" \
  || fail_step "step 1 (receipt omits layout_source=compile-time-probe)"

echo "== step 2: derive the ids (real from the generated header, mismatched by one flipped hex digit) =="
ABI_ID=$(grep -o '[0-9a-f]\{64\}' "$HEADER" | head -1)
[ -n "$ABI_ID" ] || fail_step "step 2 (no 64-hex abi_id in $HEADER)"
first=$(printf '%s' "$ABI_ID" | cut -c1)
case "$first" in
  0) flipped=1 ;;
  *) flipped=0 ;;
esac
BAD_ID="${flipped}$(printf '%s' "$ABI_ID" | cut -c2-)"
[ "$ABI_ID" != "$BAD_ID" ] || fail_step "step 2 (hex flip produced the same id)"
GOOD_SYM="jyt_abi_id_$ABI_ID"
BAD_SYM="jyt_abi_id_$BAD_ID"
echo "abi_id      = $ABI_ID"
echo "good symbol = $GOOD_SYM"
echo "bad symbol  = $BAD_SYM  (derived at test time -- never hardcoded)"

echo "== step 3: the isolated anchor fixture has not drifted from runtime/jyt_rt_errors.c =="
grep -qF 'JYT_ABI_ID_DEFINE_ANCHOR(JYT_ABI_ID_SYMBOL)' runtime/jyt_rt_errors.c \
  || fail_step "step 3 (runtime/jyt_rt_errors.c no longer defines the abi_id anchor)"
grep -qF 'JYT_ABI_ID_KEEP const char jyt_stdlib_archive_abi_id[] = JYT_STDLIB_ARCHIVE_ABI_ID;' runtime/jyt_rt_errors.c \
  || fail_step "step 3 (runtime/jyt_rt_errors.c no longer exports jyt_stdlib_archive_abi_id)"
grep -qF 'JYT_ABI_ID_DEFINE_ANCHOR(JYT_ABI_ID_SYMBOL)' "$ANCHOR" \
  || fail_step "step 3 ($ANCHOR does not mirror the runtime anchor definition)"
# The `^[^*/]*` prefix is required: without it, jyt_abi_assert.h's own block comment about forbidding a constructor matches this prohibition.
if grep -nE '^[^*/]*__attribute__\(\( *constructor' runtime/jyt_abi_assert.h "$ANCHOR" "$CONSUMER" >/dev/null 2>&1; then
  fail_step "step 3 (a constructor/startup abi check is FORBIDDEN: INV-1 requires a LINK failure)"
fi
echo "anchor definition mirrors runtime/jyt_rt_errors.c; no constructor check present"

echo "== step 4: shape (i) objects, compiled at the production flags ($PROD_CFLAGS) =="
$CC $PROD_CFLAGS -Iruntime -c "$ANCHOR" -o "$OUT/anchor.o" || fail_step "step 4 (anchor.o)"
$CC $PROD_CFLAGS -Iruntime -c "$CONSUMER" -o "$OUT/consumer_good.o" || fail_step "step 4 (consumer_good.o)"
$CC $PROD_CFLAGS -Iruntime -DHEY_ABI_ID_CONSUMER_SYMBOL="$BAD_SYM" \
  -c "$CONSUMER" -o "$OUT/consumer_bad.o" || fail_step "step 4 (consumer_bad.o)"
$CC $PROD_CFLAGS -c "$MAIN" -o "$OUT/main.o" || fail_step "step 4 (main.o)"

# Check the OBJECT before any link runs: the compiler, not the linker, is the likelier eliminator of an unreferenced static const pointer.
nm -u "$OUT/consumer_good.o" > "$OUT/consumer_good.undef" 2>&1 || true
grep -q "$GOOD_SYM" "$OUT/consumer_good.undef" \
  || fail_step "step 4 (-O3 eliminated the consumer's undefined reference to $GOOD_SYM)"
nm -u "$OUT/consumer_bad.o" > "$OUT/consumer_bad.undef" 2>&1 || true
grep -q "$BAD_SYM" "$OUT/consumer_bad.undef" \
  || fail_step "step 4 (-O3 eliminated the mismatched consumer's reference to $BAD_SYM)"
nm "$OUT/anchor.o" > "$OUT/anchor.nm" 2>&1 || true
grep -q "$GOOD_SYM" "$OUT/anchor.nm" \
  || fail_step "step 4 (-O3 eliminated the anchor definition $GOOD_SYM)"
echo "-O3 -DNDEBUG survival: consumer keeps the undefined ref, anchor keeps the definition"

echo "== step 5: shape (i) POSITIVE CONTROL -- identical recipe, unmodified id, MUST link =="
$CC "$OUT/main.o" "$OUT/consumer_good.o" "$OUT/anchor.o" -o "$OUT/shape1_pos" \
  > "$OUT/shape1_pos.log" 2>&1 || {
  cat "$OUT/shape1_pos.log" >&2
  fail_step "step 5 (positive control failed to link -- a negative result would be meaningless)"
}
echo "shape (i) positive control: LINKED CLEAN"

echo "== step 6: shape (i) NEGATIVE -- same recipe, one flipped hex digit, MUST fail at link =="
if $CC "$OUT/main.o" "$OUT/consumer_bad.o" "$OUT/anchor.o" -o "$OUT/shape1_neg" \
     > "$OUT/shape1_neg.log" 2>&1; then
  fail_step "step 6 (a mismatched abi_id LINKED -- the gate does not hold)"
fi
echo "---- raw linker diagnostic (shape (i), negative) ----"
cat "$OUT/shape1_neg.log"
echo "---- end diagnostic ----"
grep -q "$BAD_SYM" "$OUT/shape1_neg.log" \
  || fail_step "step 6 (link failed, but the diagnostic does not name $BAD_SYM -- wrong-reason failure)"
echo "shape (i) negative: FAILED AT LINK, diagnostic names $BAD_SYM"

echo "== step 7: shape (i) dead-strip survival (-Wl,-dead_strip / --gc-sections) =="
# ad hoc recipe: no dead-strip lane exists in the tree today.
DEAD_STRIP=""
if $CC -Wl,-dead_strip "$OUT/main.o" "$OUT/consumer_good.o" "$OUT/anchor.o" \
     -o "$OUT/shape1_pos_ds" > "$OUT/shape1_pos_ds.log" 2>&1; then
  DEAD_STRIP="-Wl,-dead_strip"
elif $CC -Wl,--gc-sections "$OUT/main.o" "$OUT/consumer_good.o" "$OUT/anchor.o" \
     -o "$OUT/shape1_pos_ds" > "$OUT/shape1_pos_ds.log" 2>&1; then
  DEAD_STRIP="-Wl,--gc-sections"
else
  cat "$OUT/shape1_pos_ds.log" >&2
  fail_step "step 7 (neither -Wl,-dead_strip nor -Wl,--gc-sections links the positive control)"
fi
echo "dead-strip flag in use: $DEAD_STRIP (positive control still LINKS CLEAN)"
nm "$OUT/shape1_pos_ds" > "$OUT/shape1_pos_ds.nm" 2>&1 || true
grep -q "$GOOD_SYM" "$OUT/shape1_pos_ds.nm" \
  || fail_step "step 7 ($DEAD_STRIP garbage-collected the anchor -- the gate would be silently dead in the mobile lanes)"
echo "anchor $GOOD_SYM survives $DEAD_STRIP in the linked image"
if $CC $DEAD_STRIP "$OUT/main.o" "$OUT/consumer_bad.o" "$OUT/anchor.o" \
     -o "$OUT/shape1_neg_ds" > "$OUT/shape1_neg_ds.log" 2>&1; then
  fail_step "step 7 (mismatched abi_id LINKED under $DEAD_STRIP -- the gate is dead under dead-stripping)"
fi
echo "---- raw linker diagnostic (shape (i), negative, $DEAD_STRIP) ----"
cat "$OUT/shape1_neg_ds.log"
echo "---- end diagnostic ----"
grep -q "$BAD_SYM" "$OUT/shape1_neg_ds.log" \
  || fail_step "step 7 (dead-strip negative failed, but not for the abi_id symbol)"
echo "shape (i) negative under $DEAD_STRIP: still FAILS AT LINK naming $BAD_SYM"

echo "== step 8: the REAL production runtime object exports the anchor =="
# The probe IR comes from the structured route (HIR -> MIR -> JytLlvm) of the product pipeline; `hey link-ll` (the
# product toolchain, tools/jyt_toolchain_core.jyt) then links the production runtime object. No caller env picks the
# pipeline: stage 0 is deleted.
PIPELINE="$ROOT/build/jyt-selfc-pipeline-product"
[ -x "$PIPELINE" ] || fail_step "step 8 (build/jyt-selfc-pipeline-product is missing; run make build/jyt-selfc-pipeline-product)"
[ -x "$ROOT/build/jyt-toolchain" ] || fail_step "step 8 (build/jyt-toolchain is missing; run make build/jyt-toolchain)"
{ "$PIPELINE" resolve-source "$PROBE" "$OUT/probe.admitted.json" &&
  "$PIPELINE" emit-hir "$OUT/probe.admitted.json" "$OUT/probe.hir" &&
  "$PIPELINE" lower-mir "$OUT/probe.hir" "$OUT/probe.ordered" &&
  "$PIPELINE" plan-mir "$OUT/probe.ordered" "$OUT/probe.planned" &&
  "$PIPELINE" own-mir "$OUT/probe.planned" "$OUT/probe.owned" &&
  "$PIPELINE" verify-mir "$OUT/probe.owned" "$OUT/probe.physical" &&
  "$PIPELINE" emit-llvm "$OUT/probe.physical" "$OUT/probe.ll"; } > "$OUT/emit.log" 2>&1 \
  || { cat "$OUT/emit.log" >&2; fail_step "step 8 (emitting probe IR)"; }
./bin/jayotee link-ll "$OUT/probe.ll" -o "$OUT/probe.app" > "$OUT/probe_link.log" 2>&1 \
  || { cat "$OUT/probe_link.log" >&2; fail_step "step 8 (baseline hey link-ll of unmodified Hey IR)"; }
grep -q 'runtime_object=linked' "$OUT/probe_link.log" \
  || fail_step "step 8 (hey link-ll elided the runtime object)"
nm "$OUT/probe.app" > "$OUT/probe.nm" 2>&1 || true
grep -q "$GOOD_SYM" "$OUT/probe.nm" \
  || fail_step "step 8 (the production runtime object does not export $GOOD_SYM)"
grep -q 'jyt_stdlib_archive_abi_id' "$OUT/probe.nm" \
  || fail_step "step 8 (the production runtime object does not export jyt_stdlib_archive_abi_id)"
echo "production runtime object exports $GOOD_SYM and jyt_stdlib_archive_abi_id"

# Appends an archive-member-style anchor reference; the @llvm.used entry is what keeps it alive through -O2 codegen and marks it no_dead_strip for the linker.
append_anchor_ref() {
  src="$1"; dst="$2"; sym="$3"
  cp "$src" "$dst"
  cat >> "$dst" <<EOF

; --- INV-1 abi_id link assert: archive-member-style reference ---
@$sym = external constant i8
@hey_abi_id_required_marker = internal constant ptr @$sym
@llvm.used = appending global [1 x ptr] [ptr @hey_abi_id_required_marker], section "llvm.metadata"
EOF
}

if [ -n "$(ruby test/support/llvm_facts.rb abi-guard "$OUT/probe.ll")" ]; then
  fail_step "step 8 (Hey-emitted IR now defines @llvm.used itself; the appended reference would be a duplicate definition -- merge it instead)"
fi

echo "== step 9: shape (ii) POSITIVE CONTROL -- hey link-ll, MUST link =="
append_anchor_ref "$OUT/probe.ll" "$OUT/shape2_pos.ll" "$GOOD_SYM"
if ! ./bin/jayotee link-ll "$OUT/shape2_pos.ll" -o "$OUT/shape2_pos.app" \
     > "$OUT/shape2_pos.log" 2>&1; then
  cat "$OUT/shape2_pos.log" >&2
  fail_step "step 9 (positive control failed to link on the hey link-ll path)"
fi
nm "$OUT/shape2_pos.app" > "$OUT/shape2_pos.nm" 2>&1 || true
grep -q "$GOOD_SYM" "$OUT/shape2_pos.nm" \
  || fail_step "step 9 ($GOOD_SYM missing from the linked image)"
echo "shape (ii) positive control: LINKED CLEAN, anchor present in the image"

echo "== step 10: shape (ii) NEGATIVE -- same recipe, flipped id, MUST fail naming the symbol =="
append_anchor_ref "$OUT/probe.ll" "$OUT/shape2_neg.ll" "$BAD_SYM"
if ./bin/jayotee link-ll "$OUT/shape2_neg.ll" -o "$OUT/shape2_neg.app" \
     > "$OUT/shape2_neg.log" 2>&1; then
  fail_step "step 10 (a mismatched abi_id LINKED through hey link-ll -- the gate does not hold on the consumer path)"
fi
echo "---- raw linker diagnostic (shape (ii), negative) ----"
cat "$OUT/shape2_neg.log"
echo "---- end diagnostic ----"
# A link failure is only evidence if it names the abi_id symbol; queued defect 27's clang flag rejection is not.
grep -q "$BAD_SYM" "$OUT/shape2_neg.log" \
  || fail_step "step 10 (link failed, but the diagnostic does not name $BAD_SYM -- likely a defect-27 flag rejection, i.e. a wrong-reason failure)"
grep -q 'symbol(s) not found\|undefined symbol\|Undefined symbols' "$OUT/shape2_neg.log" \
  || fail_step "step 10 (the diagnostic names $BAD_SYM but is not an undefined-symbol failure)"
echo "shape (ii) negative: FAILED AT LINK with an undefined-symbol diagnostic naming $BAD_SYM"


echo
printf 'abi_id link gate ok abi_id=%s symbol=%s dead_strip=%s shape1=bare-object shape2=hey-link-ll cflags="%s" signature_scope=A0-placeholder\n' \
  "$ABI_ID" "$GOOD_SYM" "$DEAD_STRIP" "$PROD_CFLAGS"
