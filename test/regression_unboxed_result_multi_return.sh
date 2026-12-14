#!/usr/bin/env bash
set -euo pipefail

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

JAYOTEE="${JAYOTEE_BIN:-$ROOT/build/jayotee}"
if [ ! -x "$JAYOTEE" ]; then
  JAYOTEE="$ROOT/bin/jayotee"
fi

WORK="$(mktemp -d "${TMPDIR:-/tmp}/jyt-unboxed-result.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

# ---------------------------------------------------------------------------
# 1. Zero-allocation 1,000,000-iteration loop + LLVM IR proof
# ---------------------------------------------------------------------------
cat > "$WORK/zero_alloc.jyt" <<'EOF'
import 'stdlib:Result'

private fn step_i64(x)
  if x < 0
    return Result.error_with('neg_i64', 'negative i64')
  end
  return Result.ok(x + 1)
end

private fn step_f64(x)
  if x < 0.0
    return Result.error('negative f64')
  end
  return Result.ok(x + 0.5)
end

private fn step_bool(x)
  if x < 0
    return Result.error('negative bool')
  end
  return Result.ok((x & 1) == 0)
end

private fn step_lit(x)
  if x < 0
    return {ok: false, value: 0, error: 'neg_lit'}
  end
  return {ok: true, value: x + 2, error: ''}
end

private fn chain_prop(x)
  let r1 = step_i64(x)
  if !r1.ok
    return r1
  end
  let r2 = step_i64(r1.value)
  if !r2.ok
    return r2
  end
  return Result.ok(r2.value + 1)
end

program
  let si = 0
  let sf = 0.0
  let sb = 0
  let sl = 0
  let sc = 0
  for i in 0..<1000000
    let ri = step_i64(i)
    if ri.ok
      set si = si + ri.value
    end
    let rf = step_f64(i * 1.0)
    if rf.ok
      set sf = sf + rf.value
    end
    let rb = step_bool(i)
    if rb.ok and rb.value
      set sb = sb + 1
    end
    let rl = step_lit(i)
    if rl.ok
      set sl = sl + rl.value
    end
    let rc = chain_prop(i)
    if rc.ok
      set sc = sc + rc.value
    end
  end
  says to_s(si) + ' ' + to_s(sf) + ' ' + to_s(sb) + ' ' + to_s(sl) + ' ' + to_s(sc)
end
EOF

"$JAYOTEE" build --keep-ir "$WORK/zero_alloc.jyt" -o "$WORK/zero_alloc"
OUT_ZA="$(JYT_ALLOC_STATS=1 JYT_RC_ASSERT=1 MallocScribble=1 "$WORK/zero_alloc" 2>&1)"
printf '%s\n' "$OUT_ZA" | grep -q '500000500000 500000000000.0 500000 500001500000 500002500000'
STATS_ZA="$(printf '%s\n' "$OUT_ZA" | grep 'JYT_ALLOC_STATS' | tail -n 1)"
if [ -z "$STATS_ZA" ]; then
  echo "FAIL: missing JYT_ALLOC_STATS output" >&2
  exit 1
fi
XMALLOC_ZA="$(printf '%s\n' "$STATS_ZA" | sed -n 's/.*"xmalloc_calls":\([0-9]*\).*/\1/p')"
BOXES_ZA="$(printf '%s\n' "$STATS_ZA" | sed -n 's/.*"boxes_made":\([0-9]*\).*/\1/p')"
LIVE_B_ZA="$(printf '%s\n' "$STATS_ZA" | sed -E -n 's/.*"boxes_live":(-?[0-9]+).*/\1/p')"
LIVE_S_ZA="$(printf '%s\n' "$STATS_ZA" | sed -E -n 's/.*"string_backings_live":(-?[0-9]+).*/\1/p')"
if [ "${XMALLOC_ZA:-999999}" -gt 20 ] || [ "${BOXES_ZA:-999999}" -gt 20 ]; then
  echo "FAIL: expected 0 loop allocations in 1M-iter loop, got xmalloc_calls=$XMALLOC_ZA boxes_made=$BOXES_ZA ($STATS_ZA)" >&2
  exit 1
fi
if [ "${LIVE_B_ZA:-1}" != "0" ] || [ "${LIVE_S_ZA:-1}" != "0" ]; then
  echo "FAIL: leaks detected in zero_alloc: boxes_live=$LIVE_B_ZA string_backings_live=$LIVE_S_ZA" >&2
  exit 1
fi

# Verify LLVM IR register multi-return signatures & extractvalue
grep -q 'define private { i1, i64 } @.*__mret(' "$WORK/zero_alloc.ll"
grep -q 'define private { i1, double } @.*__mret(' "$WORK/zero_alloc.ll"
grep -q 'define private { i1, ptr } @.*__mret(' "$WORK/zero_alloc.ll"
grep -q 'extractvalue { i1, i64 }' "$WORK/zero_alloc.ll"
grep -q 'extractvalue { i1, double }' "$WORK/zero_alloc.ll"
grep -q 'extractvalue { i1, ptr }' "$WORK/zero_alloc.ll"
echo "PASS zero_alloc (xmalloc_calls=$XMALLOC_ZA boxes_made=$BOXES_ZA boxes_live=0 string_backings_live=0)"

# ---------------------------------------------------------------------------
# 2. Managed payloads, dynamic errors, cross-type propagation, escaping, borrows
# ---------------------------------------------------------------------------
cat > "$WORK/soundness.jyt" <<'EOF'
import 'stdlib:Result'

private fn make_dyn_i64(x)
  if x < 0
    return Result.error_with('dyn_code_' + to_s(x), 'dynamic error payload for ' + to_s(x))
  end
  return Result.ok(x * 3)
end

private fn cross_type_f64(x)
  let r = make_dyn_i64(x)
  if !r.ok
    return r
  end
  return Result.ok(r.value * 0.5)
end

private fn make_text(x)
  if x < 0
    return Result.error('text_err_' + to_s(x) + '_long_heap_message_padding')
  elsif x == 0
    return Result.ok('short')
  end
  return Result.ok('long_heap_sds_string_payload_' + to_s(x))
end

private fn make_borrowed_text(s, ok_flag)
  if !ok_flag
    return Result.error('borrowed_text_err')
  end
  return Result.ok(s)
end

private fn make_arr(x)
  if x < 0
    return Result.error('arr_err_' + to_s(x))
  end
  return Result.ok([x, x + 1, x + 2])
end

private fn make_borrowed_arr(a, ok_flag)
  if !ok_flag
    return Result.error('borrowed_arr_err')
  end
  return Result.ok(a)
end

private fn make_rec(x)
  if x < 0
    return Result.error_with('rec_neg', 'rec_err_' + to_s(x))
  end
  return Result.ok({id: x, label: 'record_label_long_' + to_s(x)})
end

private fn make_const_ok(x)
  if x < 0
    return Result.error('const_err')
  end
  return Result.ok('const_long_static_string_payload')
end

private fn make_bigint(x)
  if x < 0
    return Result.error('big_err')
  end
  return Result.ok(9223372036854775807 + x)
end

private fn make_asym_lit(x)
  if x < 0
    return {ok: false, error: 'asym_neg_' + to_s(x)}
  end
  return {ok: true, value: x + 10}
end

private fn take_escaped(r)
  return Result.code(r) + ':' + to_s(Result.value_or(r, -99))
end

program
  let ok_sum = 0.0
  let err_cnt = 0
  let text_len = 0
  let arr_sum = 0
  let rec_sum = 0
  let big_cnt = 0
  let escaped = []

  for i in -5..5
    let rf = cross_type_f64(i)
    if rf.ok
      set ok_sum = ok_sum + rf.value
    else
      set err_cnt = err_cnt + 1
      if rf.code != 'dyn_code_' + to_s(i)
        fail 'bad propagated code'
      end
      if rf.error != 'dynamic error payload for ' + to_s(i)
        fail 'bad propagated error'
      end
    end

    let rt = make_text(i)
    if rt.ok
      set text_len = text_len + len(rt.value)
    else
      if len(rt.error) < 20
        fail 'bad text err'
      end
    end

    let ra = make_arr(i)
    if ra.ok
      set arr_sum = arr_sum + len(ra.value) + ra.value[0]
    end

    let rr = make_rec(i)
    if rr.ok
      set rec_sum = rec_sum + rr.value.id + len(rr.value.label)
    else
      if rr.code != 'rec_neg'
        fail 'bad rec code'
      end
    end

    let rc = make_const_ok(i)
    if rc.ok
      set text_len = text_len + len(rc.value)
    end

    let rbig = make_bigint(i)
    if rbig.ok and rbig.value >= 9223372036854775807
      set big_cnt = big_cnt + 1
    end

    # Escaping Result into array and generic helper
    set escaped = push(escaped, make_dyn_i64(i))
  end

  # Borrowed parameter returned through Result.ok
  let s_owner = 'borrowed_long_heap_string_value_123456'
  let rbt = make_borrowed_text(s_owner, true)
  if !rbt.ok or rbt.value != s_owner
    fail 'bad borrowed text'
  end
  let a_owner = [10, 20, 30]
  let rba = make_borrowed_arr(a_owner, true)
  if !rba.ok or len(rba.value) != 3
    fail 'bad borrowed arr'
  end

  # Asymmetric-key record literal {ok: true, value: ...} / {ok: false, error: ...}
  let al_ok = make_asym_lit(5)
  if !al_ok.ok or al_ok.value != 15
    fail 'bad asym lit ok'
  end
  let al_err = make_asym_lit(-3)
  if al_err.ok or al_err.error != 'asym_neg_-3'
    fail 'bad asym lit err'
  end

  # Unguarded .value read on error result must stay nil (boxed fallback)
  let unguarded = make_dyn_i64(-7)
  if unguarded.value != nil
    fail 'unguarded error .value must be nil'
  end

  let esc_summary = take_escaped(escaped[0]) + '|' + take_escaped(escaped[10])
  says to_s(ok_sum) + ' ' + to_s(err_cnt) + ' ' + to_s(text_len) + ' ' + to_s(arr_sum) + ' ' + to_s(rec_sum) + ' ' + to_s(big_cnt) + ' ' + esc_summary
end
EOF

"$JAYOTEE" build --keep-ir "$WORK/soundness.jyt" -o "$WORK/soundness"
OUT_SN="$(JYT_ALLOC_STATS=1 JYT_RC_ASSERT=1 MallocScribble=1 "$WORK/soundness" 2>&1)"
printf '%s\n' "$OUT_SN" | grep -q '22.5 5 347 33 129 6 dyn_code_-5:-99|ok:15'
STATS_SN="$(printf '%s\n' "$OUT_SN" | grep 'JYT_ALLOC_STATS' | tail -n 1)"
LIVE_B_SN="$(printf '%s\n' "$STATS_SN" | sed -E -n 's/.*"boxes_live":(-?[0-9]+).*/\1/p')"
LIVE_S_SN="$(printf '%s\n' "$STATS_SN" | sed -E -n 's/.*"string_backings_live":(-?[0-9]+).*/\1/p')"
if [ "${LIVE_B_SN:-1}" != "0" ] || [ "${LIVE_S_SN:-1}" != "0" ]; then
  echo "FAIL: leaks detected in soundness: boxes_live=$LIVE_B_SN string_backings_live=$LIVE_S_SN ($STATS_SN)" >&2
  exit 1
fi
grep -q 'define private { i1, \[2 x i64\] } @.*__mret(' "$WORK/soundness.ll"
echo "PASS soundness (managed payloads, dynamic errors, borrows, escaping, BigInt, boxes_live=0 string_backings_live=0)"

# ---------------------------------------------------------------------------
# 3. Unwind / fail cleanup under JYT_RC_ASSERT=1 MallocScribble=1
# ---------------------------------------------------------------------------
cat > "$WORK/unwind.jyt" <<'EOF'
import 'stdlib:Result'

private fn dyn_err(x)
  if x < 0
    return Result.error_with('e_' + to_s(x), 'unwind_dynamic_error_message_' + to_s(x))
  end
  return Result.ok(x + 1)
end

private fn dyn_text(x)
  if x < 0
    return Result.error('unwind_text_err_' + to_s(x) + '_padding_long')
  end
  return Result.ok('unwind_long_owned_text_payload_' + to_s(x))
end

private fn dyn_arr(x)
  if x < 0
    return Result.error('unwind_arr_err')
  end
  return Result.ok([x, x + 1, x + 2])
end

program
  let r1 = dyn_err(-42)
  let r2 = dyn_text(7)
  let r3 = dyn_text(-9)
  let r4 = dyn_arr(11)
  if !r1.ok and r2.ok and !r3.ok and r4.ok
    fail 'intentional_mret_unwind'
  end
  says 'unreachable'
end
EOF

"$JAYOTEE" build "$WORK/unwind.jyt" -o "$WORK/unwind"
set +e
OUT_UW="$(JYT_ALLOC_STATS=1 JYT_RC_ASSERT=1 MallocScribble=1 "$WORK/unwind" 2>&1)"
RC_UW=$?
set -e
if [ "$RC_UW" -eq 0 ]; then
  echo "FAIL: unwind test unexpectedly exited 0" >&2
  exit 1
fi
printf '%s\n' "$OUT_UW" | grep -q 'intentional_mret_unwind'
STATS_UW="$(printf '%s\n' "$OUT_UW" | grep 'JYT_ALLOC_STATS' | tail -n 1)"
LIVE_B_UW="$(printf '%s\n' "$STATS_UW" | sed -E -n 's/.*"boxes_live":(-?[0-9]+).*/\1/p')"
LIVE_S_UW="$(printf '%s\n' "$STATS_UW" | sed -E -n 's/.*"string_backings_live":(-?[0-9]+).*/\1/p')"
if [ "${LIVE_B_UW:-1}" != "0" ] || [ "${LIVE_S_UW:-1}" != "0" ]; then
  echo "FAIL: leaks detected on unwind: boxes_live=$LIVE_B_UW string_backings_live=$LIVE_S_UW ($STATS_UW)" >&2
  exit 1
fi
echo "PASS unwind (boxes_live=0 string_backings_live=0 under JYT_RC_ASSERT=1 MallocScribble=1)"
echo "regression_unboxed_result_multi_return=PASS"
