#!/usr/bin/env bash
# Track B (Pos 991.3): Flat Unboxed Record Arrays (JYT_ARRAY_REPR_RECORD) regression suite.
# Zero Python. Verifies C white-box invariants (plain + ASAN/UBSAN + JYT_RC_ASSERT=1 + MallocScribble=1),
# compiled JAyoTee end-to-end semantics, zero-alloc scan via JYT_ALLOC_STATS=1, COW independence,
# heterogeneous widening, and byte-exact to_json / Json.encode_canonical parity.
set -euo pipefail

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

OUT="build/regression-flat-record-arrays"
rm -rf "$OUT"
mkdir -p "$OUT"

CC="${JYT_LLVM_CC:-${CLANG:-cc}}"
TLS_CFLAGS="$(./bin/subcmds/jayotee-openssl-flags cflags 2>/dev/null || echo -I/opt/homebrew/opt/openssl@3/include)"
TLS_LIBS="$(./bin/subcmds/jayotee-openssl-flags libs 2>/dev/null || echo '-L/opt/homebrew/opt/openssl@3/lib -lssl -lcrypto')"
case "$(uname -s)" in
  Linux) EXTRA_LIBS="-ldl -lm" ;;
  *)     EXTRA_LIBS="-lm" ;;
esac

echo "== Part 1a: C white-box flat_record_array_repr (plain + JYT_RC_ASSERT=1 + MallocScribble=1) =="
$CC -O2 -g -Wall -Wextra -Werror -std=c11 -pthread -DJYT_RUNTIME_TEST_HOOKS=1 \
  $TLS_CFLAGS -DJYT_VERSION=\"0.1.7\" -Iruntime \
  test/fixtures/native/flat_record_array_repr.c $TLS_LIBS $EXTRA_LIBS \
  -o "$OUT/flat_record_array_repr_plain"
JYT_RC_ASSERT=1 MallocScribble=1 "$OUT/flat_record_array_repr_plain"

echo "== Part 1b: C white-box flat_record_array_repr (ASAN+UBSAN + JYT_RC_ASSERT=1 + MallocScribble=1) =="
$CC -O2 -g -fsanitize=address,undefined -Wall -Wextra -Werror -std=c11 -pthread -DJYT_RUNTIME_TEST_HOOKS=1 \
  $TLS_CFLAGS -DJYT_VERSION=\"0.1.7\" -Iruntime \
  test/fixtures/native/flat_record_array_repr.c $TLS_LIBS $EXTRA_LIBS \
  -o "$OUT/flat_record_array_repr_asan"
JYT_RC_ASSERT=1 MallocScribble=1 "$OUT/flat_record_array_repr_asan"

echo "== Part 1c: C white-box unboxed_array_repr regression check (ASAN + JYT_RC_ASSERT=1) =="
$CC -O2 -g -fsanitize=address,undefined -Wall -Wextra -Werror -std=c11 -pthread -DJYT_RUNTIME_TEST_HOOKS=1 \
  $TLS_CFLAGS -DJYT_VERSION=\"0.1.7\" -Iruntime \
  test/fixtures/native/unboxed_array_repr.c $TLS_LIBS $EXTRA_LIBS \
  -o "$OUT/unboxed_array_repr_asan"
JYT_RC_ASSERT=1 MallocScribble=1 "$OUT/unboxed_array_repr_asan"

echo "== Part 1d: C white-box flat_record_array_repr (TSAN multi-thread shared read check, P0-B1) =="
$CC -O2 -g -fsanitize=thread -Wall -Wextra -Werror -std=c11 -pthread -DJYT_RUNTIME_TEST_HOOKS=1 \
  $TLS_CFLAGS -DJYT_VERSION=\"0.1.7\" -Iruntime \
  test/fixtures/native/flat_record_array_repr.c $TLS_LIBS $EXTRA_LIBS \
  -o "$OUT/flat_record_array_repr_tsan"
"$OUT/flat_record_array_repr_tsan"

echo "== Part 2: Compiled JAyoTee end-to-end flat record array battery =="
cat > "$OUT/e2e_flat_records.jyt" <<'EOF'
import 'stdlib:Json'

fn build_prim_rows(n)
  let rows = []
  let i = 0
  while i < n
    let v = to_f(i % 100) * 0.5
    set rows = push(rows, {id: i, min: v, max: v + 10.0, sum: v * 2.0, count: 1})
    set i = i + 1
  end
  return rows
end

fn scan_prim_rows(rows)
  let n = len(rows)
  let sum_id = 0
  let sum_cnt = 0
  let sum_f = 0.0
  let i = 0
  while i < n
    set sum_id = sum_id + rows[i].id
    set sum_f = sum_f + rows[i].sum
    set sum_cnt = sum_cnt + rows[i].count
    set i = i + 1
  end
  return {sum_id: sum_id, sum_cnt: sum_cnt, sum_f: sum_f}
end

fn build_mixed_rows(n)
  let items = []
  let i = 0
  while i < n
    let nm = 'short' + to_s(i)
    if i % 2 == 1
      set nm = 'heap-allocated-product-description-' + to_s(i)
    end
    set items = push(items, {id: i, name: nm, price: to_f(i) * 1.25, in_stock: (i % 2) == 0})
    set i = i + 1
  end
  return items
end

fn make_boxed_from_json(items)
  # Decode produces a BOXED array of general JytJsonObjects (not JYT_ARRAY_REPR_RECORD).
  return Json.decode(to_json(items))
end

program
  # 1) 100,000 primitive flat records: push + direct field scan
  let prim = build_prim_rows(100000)
  let sc = scan_prim_rows(prim)
  says 'prim len=' + to_s(len(prim)) + ' id=' + to_s(sc.sum_id) + ' cnt=' + to_s(sc.sum_cnt) + ' sum=' + to_s(to_i(sc.sum_f))

  # 2) Mixed records with i64, f64, bool, inline+heap Text
  let mix = build_mixed_rows(500)
  let name_hits = 0
  let stock_hits = 0
  let k = 0
  while k < len(mix)
    if len(mix[k].name) > 12
      set name_hits = name_hits + 1
    end
    if mix[k].in_stock
      set stock_hits = stock_hits + 1
    end
    set k = k + 1
  end
  says 'mix len=' + to_s(len(mix)) + ' heap_names=' + to_s(name_hits) + ' in_stock=' + to_s(stock_hits)

  # 3) COW sharing + mutation independence
  let a = build_mixed_rows(5)
  let b = a
  set b = push(b, {id: 99, name: 'added-on-b-heap-string-xyz', price: 99.5, in_stock: true})
  let rec1 = a[1]
  set rec1 = {...rec1, name: 'changed-only-in-rec1-heap-str'}
  set a = put(a, 1, {...a[1], name: 'updated-only-in-a-heap-str'})
  says 'cow a_len=' + to_s(len(a)) + ' b_len=' + to_s(len(b))
  says 'cow a1=' + a[1].name + ' b1=' + b[1].name + ' rec1=' + rec1.name

  # 4) Heterogeneous widening: different record shape & Int
  let w_shape = push(b, {x: 10, y: 20})
  let w_int = push(b, 777)
  says 'widen shape_len=' + to_s(len(w_shape)) + ' last_x=' + to_s(w_shape[6].x) + ' keep0=' + w_shape[0].name
  says 'widen int_len=' + to_s(len(w_int)) + ' last_i=' + to_s(w_int[6]) + ' keep1=' + w_int[1].name

  # 5) Byte-exact to_json & Json.encode_canonical parity vs boxed array
  let j_flat = [
    {z_id: 1, a_name: 'plain', m_price: 12.5, b_ok: true},
    {z_id: -42, a_name: "esc\"\\\n\tline", m_price: 0.25, b_ok: false},
    {z_id: 123456, a_name: 'long-heap-json-string-value-99', m_price: 3.5, b_ok: true}
  ]
  let j_rec = []
  set j_rec = push(j_rec, {z_id: 1, a_name: 'plain', m_price: 12.5, b_ok: true})
  set j_rec = push(j_rec, {z_id: -42, a_name: "esc\"\\\n\tline", m_price: 0.25, b_ok: false})
  set j_rec = push(j_rec, {z_id: 123456, a_name: 'long-heap-json-string-value-99', m_price: 3.5, b_ok: true})
  let j_box = make_boxed_from_json(j_rec)
  let eq_std = to_json(j_rec) == to_json(j_box)
  let eq_can = Json.encode_canonical(j_rec) == Json.encode_canonical(j_box)
  let eq_lit = to_json(j_rec) == to_json(j_flat)
  let eq_arr = j_rec == j_box
  says 'json parity std=' + to_s(eq_std) + ' can=' + to_s(eq_can) + ' lit=' + to_s(eq_lit) + ' eq=' + to_s(eq_arr)
  says 'json can=' + Json.encode_canonical(j_rec)
end
EOF

./bin/jayotee build --keep-ir "$OUT/e2e_flat_records.jyt" -o "$OUT/e2e_flat_records"
JYT_RC_ASSERT=1 MallocScribble=1 "$OUT/e2e_flat_records" > "$OUT/e2e_compiled.out"
cat "$OUT/e2e_compiled.out"

grep -q '^prim len=100000 id=4999950000 cnt=100000 sum=4950000$' "$OUT/e2e_compiled.out"
grep -q '^mix len=500 heap_names=250 in_stock=250$' "$OUT/e2e_compiled.out"
grep -q '^cow a_len=5 b_len=6$' "$OUT/e2e_compiled.out"
grep -q '^cow a1=updated-only-in-a-heap-str b1=heap-allocated-product-description-1 rec1=changed-only-in-rec1-heap-str$' "$OUT/e2e_compiled.out"
grep -q '^widen shape_len=7 last_x=10 keep0=short0$' "$OUT/e2e_compiled.out"
grep -q '^widen int_len=7 last_i=777 keep1=heap-allocated-product-description-1$' "$OUT/e2e_compiled.out"
grep -q '^json parity std=true can=true lit=true eq=true$' "$OUT/e2e_compiled.out"

echo "== Part 3: Zero-alloc scan verification via JYT_ALLOC_STATS=1 =="
cat > "$OUT/scan_alloc_probe.jyt" <<'EOF'
import 'stdlib:Env'

program
  let reps = to_i(Env.default('SCAN_REPS', '1'))
  let rows = []
  let i = 0
  while i < 10000
    let v = to_f(i % 100) * 0.5
    set rows = push(rows, {id: i, min: v, max: v + 10.0, sum: v * 2.0, count: 1})
    set i = i + 1
  end
  let total = 0
  let fsum = 0.0
  let r = 0
  while r < reps
    let j = 0
    while j < len(rows)
      set total = total + rows[j].id
      set fsum = fsum + rows[j].min
      set fsum = fsum + rows[j].max
      set fsum = fsum + rows[j].sum
      set j = j + 1
    end
    set r = r + 1
  end
  says 'scan_ok total=' + to_s(total) + ' fsum=' + to_s(to_i(fsum))
end
EOF

./bin/jayotee build --keep-ir "$OUT/scan_alloc_probe.jyt" -o "$OUT/scan_alloc_probe"
SCAN_REPS=1 JYT_ALLOC_STATS=1 JYT_RC_ASSERT=1 "$OUT/scan_alloc_probe" > "$OUT/probe1.out" 2> "$OUT/probe1.err"
SCAN_REPS=10 JYT_ALLOC_STATS=1 JYT_RC_ASSERT=1 "$OUT/scan_alloc_probe" > "$OUT/probe10.out" 2> "$OUT/probe10.err"
cat "$OUT/probe1.err"
cat "$OUT/probe10.err"

extract_stat() {
  grep -oE "\"$1\":[0-9]+" "$2" | head -n 1 | cut -d: -f2 || echo "0"
}
XM1="$(extract_stat xmalloc_calls "$OUT/probe1.err")"
XM10="$(extract_stat xmalloc_calls "$OUT/probe10.err")"
BX1="$(extract_stat boxes_made "$OUT/probe1.err")"
BX10="$(extract_stat boxes_made "$OUT/probe10.err")"
OBJ1="$(extract_stat json_objects "$OUT/probe1.err")"
OBJ10="$(extract_stat json_objects "$OUT/probe10.err")"
echo "scan alloc delta (90,000 extra record field reads): xmalloc_calls ${XM1}->${XM10}, boxes_made ${BX1}->${BX10}, json_objects ${OBJ1}->${OBJ10}"
if [ -z "$XM1" ] || [ "$XM1" != "$XM10" ] || [ "$BX1" != "$BX10" ] || [ "$OBJ1" != "$OBJ10" ]; then
  echo "FAIL: scan loop performed heap allocations! xmalloc: $XM1->$XM10, boxes: $BX1->$BX10, objects: $OBJ1->$OBJ10" >&2
  exit 1
fi

echo "== Part 4: Verify emitted LLVM IR uses Track B fast paths =="
IR_E2E="$OUT/e2e_flat_records.ll"
if [ -f "$IR_E2E" ]; then
  grep -q 'jyt_llvm_array_push_flat_record_begin' "$IR_E2E" || { echo "FAIL: missing push_flat_record_begin in IR" >&2; exit 1; }
  grep -q 'jyt_llvm_array_push_flat_record_finish' "$IR_E2E" || { echo "FAIL: missing push_flat_record_finish in IR" >&2; exit 1; }
  grep -q 'jyt_llvm_array_get_record_field_i64_ic\|jyt_llvm_array_borrow_record_field_ic_into' "$IR_E2E" || { echo "FAIL: missing array record field IC in IR" >&2; exit 1; }
  echo "IR check PASS: all Track B fast-path helpers emitted"
fi

echo "REGRESSION_FLAT_RECORD_ARRAYS PASS"
