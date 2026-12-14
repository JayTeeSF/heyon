/* White-box verification of JYT_ARRAY_REPR_RECORD (Flat Unboxed Record Arrays / AoS Value Types). */
#include "../../../runtime/jyt_runtime_bundle.c"
#include <math.h>

static int failed, checks;
static void check(int yes, const char *why) {
  checks++;
  if (!yes) {
    failed = 1;
    fprintf(stderr, "flat_record_array_repr FAIL: %s\n", why);
  }
}

static int expect_runtime_trap(void (*fn)(void *), void *ctx) {
  JytRuntimeRecovery recovery;
  JytFrameCleanup *before = jyt_thread_errors.frames;
  volatile int returned = 0;
  jyt_runtime_error_silence_push();
  jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) == 0) {
    fn(ctx);
    returned = 1;
  }
  jyt_runtime_recovery_pop(&recovery, returned ? 0 : 1);
  int trapped = (!returned && jyt_thread_errors.count == 1 && jyt_thread_errors.frames == before);
  jyt_runtime_error_silence_pop();
  jyt_runtime_clear_error();
  return trapped;
}

/* Descriptor 1: all-primitive 5-field flat record {id: i64, min: f64, max: f64, sum: f64, count: i64} (40B AoS) */
static const char *const k_prim_keys[5] = {"id", "min", "max", "sum", "count"};
static const uint8_t k_prim_kinds[5] = {
    JYT_FLAT_SLOT_I64, JYT_FLAT_SLOT_F64, JYT_FLAT_SLOT_F64, JYT_FLAT_SLOT_F64, JYT_FLAT_SLOT_I64};
static const uint16_t k_prim_offs[5] = {24, 32, 40, 48, 56};
static JytFlatRecordDesc g_prim_desc = {
    .count = 5,
    .total_bytes = 64,
    .shape_id = 0,
    .layout_id = 0,
    .flags = 0,
    .keys = k_prim_keys,
    .slot_kinds = k_prim_kinds,
    .offsets = k_prim_offs,
};

/* Descriptor 2: mixed-field flat record {z_id: i64, a_name: Value(str), m_price: f64, b_ok: bool} (has_rc=1) */
enum {
  MIX_OFF_ID = 24,
  MIX_OFF_NAME = 32,
  MIX_OFF_PRICE = 32 + (int)sizeof(JytValue),
  MIX_OFF_OK = 32 + (int)sizeof(JytValue) + 8,
  MIX_TOTAL_BYTES = 32 + (int)sizeof(JytValue) + 16
};
static const char *const k_mix_keys[4] = {"z_id", "a_name", "m_price", "b_ok"};
static const uint8_t k_mix_kinds[4] = {
    JYT_FLAT_SLOT_I64, JYT_FLAT_SLOT_VALUE, JYT_FLAT_SLOT_F64, JYT_FLAT_SLOT_BOOL};
static const uint16_t k_mix_offs[4] = {MIX_OFF_ID, MIX_OFF_NAME, MIX_OFF_PRICE, MIX_OFF_OK};
static JytFlatRecordDesc g_mix_desc = {
    .count = 4,
    .total_bytes = MIX_TOTAL_BYTES,
    .shape_id = 0,
    .layout_id = 0,
    .flags = 1,
    .keys = k_mix_keys,
    .slot_kinds = k_mix_kinds,
    .offsets = k_mix_offs,
};

/* Descriptor 3: second shape {x: i64, y: i64} to test heterogeneous shape widening */
static const char *const k_xy_keys[2] = {"x", "y"};
static const uint8_t k_xy_kinds[2] = {JYT_FLAT_SLOT_I64, JYT_FLAT_SLOT_I64};
static const uint16_t k_xy_offs[2] = {24, 32};
static JytFlatRecordDesc g_xy_desc = {
    .count = 2,
    .total_bytes = 40,
    .shape_id = 0,
    .layout_id = 0,
    .flags = 0,
    .keys = k_xy_keys,
    .slot_kinds = k_xy_kinds,
    .offsets = k_xy_offs,
};

static JytValue *push_prim_row(JytValue *arr, int64_t id, double mn, double mx, double sm, int64_t cnt, int64_t take_recv) {
  JytJsonObject *fb = NULL;
  unsigned char *slot = jyt_llvm_array_push_flat_record_begin(arr, &g_prim_desc, &fb, take_recv);
  *(int64_t *)(void *)(slot + 0) = id;
  *(double *)(void *)(slot + 8) = mn;
  *(double *)(void *)(slot + 16) = mx;
  *(double *)(void *)(slot + 24) = sm;
  *(int64_t *)(void *)(slot + 32) = cnt;
  return jyt_llvm_array_push_flat_record_finish(arr, fb, take_recv);
}

static JytValue *push_mix_row(JytValue *arr, int64_t id, JytValue name_owned, double price, int ok, int64_t take_recv) {
  JytJsonObject *fb = NULL;
  unsigned char *slot = jyt_llvm_array_push_flat_record_begin(arr, &g_mix_desc, &fb, take_recv);
  *(int64_t *)(void *)(slot + (MIX_OFF_ID - 24)) = id;
  JytValue *nb = jyt_llvm_box_value(name_owned);
  jyt_llvm_flat_slot_store_value((JytValue *)(void *)(slot + (MIX_OFF_NAME - 24)), nb, 1);
  *(double *)(void *)(slot + (MIX_OFF_PRICE - 24)) = price;
  *(uint8_t *)(void *)(slot + (MIX_OFF_OK - 24)) = ok ? 1u : 0u;
  return jyt_llvm_array_push_flat_record_finish(arr, fb, take_recv);
}

static JytValue make_flat_xy_record(int64_t x, int64_t y) {
  JytJsonObject *obj = NULL;
  JytValue *box = jyt_llvm_flat_record_new_box(&g_xy_desc, &obj);
  *(int64_t *)(void *)((unsigned char *)obj + 24) = x;
  *(int64_t *)(void *)((unsigned char *)obj + 32) = y;
  JytValue out = *box;
  jyt_box_store(box, jyt_nil());
  jyt_llvm_release_value_ptr(box);
  return out;
}

static JytValue make_shaped_record(const char *a_str, int64_t b_int) {
  static const char *const keys[2] = {"a", "b"};
  JytJsonObject *obj = jyt_json_shaped_new(keys, 2);
  JytValue *vals = jyt_json_shaped_values(obj);
  vals[0] = jyt_string(a_str);
  vals[1] = jyt_int(b_int);
  return jyt_json_value_take(obj);
}

typedef struct {
  JytValue *arr;
  int64_t idx;
  int64_t consume;
} TrapCtx;

static void trap_get_i64_oob(void *p) {
  TrapCtx *c = p;
  static _Atomic uint64_t ic = 0;
  static _Atomic uint64_t ric = 0;
  (void)jyt_llvm_array_get_record_field_i64_ic(c->arr, c->idx, "id", 2, &ic, &ric, 1);
}

static void trap_borrow_oob(void *p) {
  TrapCtx *c = p;
  static _Atomic uint64_t ic = 0;
  static _Atomic uint64_t ric = 0;
  JytValue tmp;
  (void)jyt_llvm_array_borrow_record_field_ic_into(c->arr, c->idx, "id", 2, &ic, &ric, &tmp, 1);
}

static void trap_json_secret(void *p) {
  TrapCtx *c = p;
  JytStr out;
  (void)jyt_llvm_json_try_encode_record_array_str(c->arr, 0, &out, c->consume);
}

static void test_primitive_aos_and_zero_alloc_scan(void) {
  check(sizeof(JytJsonArray) == 32, "JytJsonArray remains 32 bytes");
  check(sizeof(JytRecordArrayBuf) == 48, "JytRecordArrayBuf header is 48 bytes");

  JytValue *arr = jyt_llvm_json_array_literal_seed_value(0);
  check(jyt_json_array_repr(arr->as.array_value) == JYT_ARRAY_REPR_EMPTY, "starts EMPTY");

  const int64_t N = 10000;
  for (int64_t i = 0; i < N; i++) {
    double v = (double)(i % 100) * 0.5;
    arr = push_prim_row(arr, i, v, v + 10.0, v * 2.0, 1, 1);
  }
  check(jyt_json_array_repr(arr->as.array_value) == JYT_ARRAY_REPR_RECORD, "EMPTY -> RECORD on flat push");
  check(arr->as.array_value->count == (size_t)N, "count == 10000");
  check(arr->as.array_value->storage.rec_buf->elem_bytes == 40, "5-field AoS stride == 40 bytes");
  check(arr->as.array_value->storage.rec_buf->has_managed == 0, "primitive record has_managed == 0");

  /* Warm ICs once, then verify ZERO small-slab allocations during full 10k scan */
  _Atomic uint64_t ic_id = 0, ic_sum = 0, ic_cnt = 0;
  _Atomic uint64_t ric_id = 0, ric_sum = 0, ric_cnt = 0;
  JytValue tmp_sum;
  (void)jyt_llvm_array_get_record_field_i64_ic(arr, 0, "id", 2, &ic_id, &ric_id, 1);
  (void)jyt_llvm_array_borrow_record_field_ic_into(arr, 0, "sum", 3, &ic_sum, &ric_sum, &tmp_sum, 1);
  (void)jyt_llvm_array_get_record_field_i64_ic(arr, 0, "count", 5, &ic_cnt, &ric_cnt, 1);

  size_t before[JYT_SMALL_CLASSES], after[JYT_SMALL_CLASSES];
  jyt_small_debug_live(before);
  unsigned long long xm_before = jyt_alloc_shard_total(JYT_SHARD_XMALLOC_CALLS);

  int64_t sum_id = 0, sum_cnt = 0;
  double sum_f = 0.0;
  for (int64_t i = 0; i < N; i++) {
    sum_id += jyt_llvm_array_get_record_field_i64_ic(arr, i, "id", 2, &ic_id, &ric_id, 1);
    JytValue *sp = jyt_llvm_array_borrow_record_field_ic_into(arr, i, "sum", 3, &ic_sum, &ric_sum, &tmp_sum, 1);
    sum_f += sp->as.float_value;
    sum_cnt += jyt_llvm_array_get_record_field_i64_ic(arr, i, "count", 5, &ic_cnt, &ric_cnt, 1);
  }
  unsigned long long xm_after = jyt_alloc_shard_total(JYT_SHARD_XMALLOC_CALLS);
  jyt_small_debug_live(after);

  check(sum_id == (N * (N - 1)) / 2, "sum_id exact");
  check(sum_cnt == N, "sum_cnt exact");
  check(fabs(sum_f - 495000.0) < 1e-6, "sum_f exact");
  check(xm_after == xm_before, "ZERO xmalloc calls during 10k AoS field scan");
  for (unsigned int c = 0; c < JYT_SMALL_CLASSES; c++) {
    check(before[c] == after[c], "ZERO live small-slab delta during AoS field scan");
  }
  check(jyt_json_array_repr(arr->as.array_value) == JYT_ARRAY_REPR_RECORD, "repr stays RECORD after scan");

  /* Bounds traps (OOB on List traps in JAyoTee under both check_bounds=1 and 0) */
  TrapCtx oob1 = {arr, -1, 0}, oob2 = {arr, N, 0};
  check(expect_runtime_trap(trap_get_i64_oob, &oob1), "negative index traps with check_bounds=1");
  check(expect_runtime_trap(trap_get_i64_oob, &oob2), "OOB index traps with check_bounds=1");
  check(expect_runtime_trap(trap_borrow_oob, &oob2), "borrow OOB traps with check_bounds=1");
  /* Missing field on valid record returns nil without widening */
  _Atomic uint64_t ic_miss = 0, ric_miss = 0;
  JytValue *miss_nil = jyt_llvm_array_borrow_record_field_ic_into(arr, 0, "no_such_field", 13, &ic_miss, &ric_miss, &tmp_sum, 1);
  check(miss_nil->kind == JYT_NIL, "missing field returns nil");
  check(jyt_json_array_repr(arr->as.array_value) == JYT_ARRAY_REPR_RECORD, "missing field keeps RECORD repr");

  jyt_llvm_release_value_ptr(arr);
}

static void test_managed_cow_materialization_and_widening(void) {
  JytValue *a = jyt_llvm_json_array_literal_seed_value(0);
  a = push_mix_row(a, 1, jyt_string("short"), 9.5, 1, 1);
  a = push_mix_row(a, 2, jyt_string("a-long-heap-allocated-product-name-01"), 19.25, 0, 1);
  a = push_mix_row(a, 3, jyt_string("escape-\"quote\"\\slash\nline"), 0.0, 1, 1);
  check(jyt_json_array_repr(a->as.array_value) == JYT_ARRAY_REPR_RECORD, "mixed flat record -> RECORD");
  check(a->as.array_value->storage.rec_buf->has_managed == 1, "mixed flat record has_managed == 1");

  /* Borrowed push (take_receiver=0) COW-clones cleanly, original untouched */
  JytValue *b = push_mix_row(a, 4, jyt_string("extra-heap-string-on-cow-branch"), 42.0, 1, 0);
  check(a != b, "take_receiver=0 returns distinct box");
  check(a->as.array_value->count == 3 && b->as.array_value->count == 4, "COW push counts independent");
  check(jyt_json_array_repr(b->as.array_value) == JYT_ARRAY_REPR_RECORD, "COW clone preserves RECORD repr");

  /* Shared box COW with take_receiver=1 */
  JytValue *alias = jyt_llvm_box_retain(a);
  JytValue *c = push_mix_row(a, 5, jyt_string("shared-box-cow-heap-string"), 7.75, 0, 1);
  check(alias->as.array_value->count == 3 && c->as.array_value->count == 4, "shared-box COW preserves alias");

  /* Materialized record independence: extract rec = c[1], then overwrite c[1] in place */
  JytValue rec1 = jyt_json_array_clone_elem(c->as.array_value, 1);
  check(rec1.kind == JYT_JSON, "materialized element is JYT_JSON");
  JytValue *rec_box = jyt_llvm_box_value(jyt_value_clone(rec1));
  JytValue *upd_name = jyt_llvm_box_value(jyt_string("mutated-in-place-heap-name-99"));
  JytValue *rec_upd = jyt_llvm_json_put_key_value_owned(rec_box, "a_name", upd_name);
  jyt_llvm_release_value_ptr(upd_name);

  JytRecordArrayBuf *buf_before = c->as.array_value->storage.rec_buf;
  JytValue *idx1 = jyt_llvm_box_value(jyt_int(1));
  c = jyt_llvm_json_put_value_take_receiver(c, idx1, rec_upd);
  jyt_llvm_release_value_ptr(idx1);
  jyt_llvm_release_value_ptr(rec_upd);
  check(jyt_json_array_repr(c->as.array_value) == JYT_ARRAY_REPR_RECORD, "in-place same-shape set keeps RECORD repr");
  check(c->as.array_value->storage.rec_buf == buf_before, "unique same-shape set mutates rec_buf in place");

  /* Original materialized rec1 MUST still have original a_name! */
  JytValue orig_name = jyt_json_get_key_borrowed(&rec1, "a_name");
  check(orig_name.kind == JYT_STRING && strcmp(jyt_str_data(&orig_name.as.str), "a-long-heap-allocated-product-name-01") == 0,
        "materialized rec1 unaffected by array overwrite");
  jyt_value_release(orig_name);
  jyt_value_release(rec1);

  /* Verify direct val_ic read sees updated heap string on c[1] */
  _Atomic uint64_t ic_nm = 0;
  _Atomic uint64_t ric_nm = 0;
  JytValue *got_nm = jyt_llvm_array_get_record_field_val_ic(c, 1, "a_name", 6, &ic_nm, &ric_nm, 1);
  check(got_nm->kind == JYT_STRING && strcmp(jyt_str_data(&got_nm->as.str), "mutated-in-place-heap-name-99") == 0,
        "val_ic reads updated managed field");
  jyt_llvm_release_value_ptr(got_nm);

  /* Heterogeneous widening: push different shape {x, y} into b -> BOXED */
  JytValue *xy_box = jyt_llvm_box_value(make_flat_xy_record(10, 20));
  b = jyt_llvm_json_push_value_take_receiver(b, xy_box);
  jyt_llvm_release_value_ptr(xy_box);
  check(jyt_json_array_repr(b->as.array_value) == JYT_ARRAY_REPR_BOXED, "different shape widens RECORD -> BOXED");
  check(b->as.array_value->count == 5, "widened count == 5");
  JytValue *got_w = jyt_llvm_array_get_record_field_val_ic(b, 1, "a_name", 6, &ic_nm, &ric_nm, 1);
  check(got_w->kind == JYT_STRING && strcmp(jyt_str_data(&got_w->as.str), "a-long-heap-allocated-product-name-01") == 0,
        "val_ic still works transparently after BOXED widening");
  jyt_llvm_release_value_ptr(got_w);

  /* Heterogeneous widening: push Int into c -> BOXED */
  c = jyt_llvm_array_push_i64_take_receiver(c, 999);
  check(jyt_json_array_repr(c->as.array_value) == JYT_ARRAY_REPR_BOXED, "push i64 widens RECORD -> BOXED");
  check(jyt_llvm_array_get_i64(c, 4) == 999, "widened int slot readable");

  jyt_llvm_release_value_ptr(alias);
  jyt_llvm_release_value_ptr(b);
  jyt_llvm_release_value_ptr(c);
}

static void test_shaped_record_and_equality(void) {
  JytValue *sarr = jyt_llvm_json_array_literal_seed_value(0);
  for (int i = 0; i < 8; i++) {
    char buf[48];
    snprintf(buf, sizeof(buf), "shaped-heap-val-%d-padding", i);
    JytValue *rb = jyt_llvm_box_value(make_shaped_record(buf, i * 10));
    sarr = jyt_llvm_json_push_value_take_receiver(sarr, rb);
    jyt_llvm_release_value_ptr(rb);
  }
  check(jyt_json_array_repr(sarr->as.array_value) == JYT_ARRAY_REPR_RECORD, "shaped records -> RECORD repr");
  check(sarr->as.array_value->storage.rec_buf->desc == NULL, "shaped record array has desc == NULL");

  /* Build an identical BOXED array to test cross-repr equality and JSON parity */
  JytValue *barr = jyt_llvm_json_array_literal_seed_value(0);
  jyt_json_array_ensure_boxed(barr->as.array_value);
  for (int i = 0; i < 8; i++) {
    char buf[48];
    snprintf(buf, sizeof(buf), "shaped-heap-val-%d-padding", i);
    JytValue *rb = jyt_llvm_box_value(make_shaped_record(buf, i * 10));
    barr = jyt_llvm_json_push_value_take_receiver(barr, rb);
    jyt_llvm_release_value_ptr(rb);
  }
  check(jyt_json_array_repr(barr->as.array_value) == JYT_ARRAY_REPR_BOXED, "control array stays BOXED");
  check(jyt_value_equal_raw(*sarr, *barr) == 1, "RECORD == BOXED equality true");
  check(jyt_value_equal_raw(*barr, *sarr) == 1, "BOXED == RECORD equality symmetric");

  /* Isolated copy + global share */
  JytValue iso = jyt_value_copy_isolated(*sarr);
  check(jyt_value_equal_raw(iso, *sarr) == 1, "isolated copy equals original RECORD array");
  jyt_value_prepare_global_share(&iso);
  check(jyt_value_equal_raw(iso, *sarr) == 1, "global-shared RECORD array stays equal");
  jyt_value_release(iso);

  jyt_llvm_release_value_ptr(sarr);
  jyt_llvm_release_value_ptr(barr);
}

static void test_json_parity_and_error_unwind(void) {
  JytValue *rarr = jyt_llvm_json_array_literal_seed_value(0);
  rarr = push_mix_row(rarr, 1, jyt_string("plain"), 12.5, 1, 1);
  rarr = push_mix_row(rarr, -42, jyt_string("esc\"\\\n\t\x01"), -0.0, 0, 1);
  rarr = push_mix_row(rarr, 9999999999LL, jyt_nil(), 3.14159, 1, 1);
  check(jyt_json_array_repr(rarr->as.array_value) == JYT_ARRAY_REPR_RECORD, "json test array is RECORD");

  /* Clone and force boxed copy for byte-exact comparison */
  JytValue *barr = jyt_llvm_box_value(jyt_value_copy_isolated(*rarr));
  jyt_json_array_ensure_boxed(barr->as.array_value);
  check(jyt_json_array_repr(barr->as.array_value) == JYT_ARRAY_REPR_BOXED, "control json array is BOXED");

  for (int canon = 0; canon <= 1; canon++) {
    JytStr fast_s;
    int64_t ok = jyt_llvm_json_try_encode_record_array_str(rarr, canon, &fast_s, 0);
    check(ok == 1, "try_encode_record_array_str hits fast path");
    JytValue boxed_s = canon ? jyt_json_stringify_canonical(jyt_value_clone(*barr))
                             : jyt_json_stringify(jyt_value_clone(*barr));
    check(boxed_s.kind == JYT_STRING, "boxed encode produces string");
    int same = (jyt_str_length(&fast_s) == jyt_str_length(&boxed_s.as.str) &&
                memcmp(jyt_str_data(&fast_s), jyt_str_data(&boxed_s.as.str), jyt_str_length(&fast_s)) == 0);
    if (!same) {
      fprintf(stderr, "DIFF canon=%d:\n  FAST (%zu): %.*s\n  BOXED(%zu): %.*s\n",
              canon, jyt_str_length(&fast_s), (int)jyt_str_length(&fast_s), jyt_str_data(&fast_s),
              jyt_str_length(&boxed_s.as.str), (int)jyt_str_length(&boxed_s.as.str), jyt_str_data(&boxed_s.as.str));
    }
    check(same, canon ? "canonical JSON byte-exact parity" : "standard JSON byte-exact parity");
    jyt_str_release(&fast_s);
    jyt_value_release(boxed_s);
  }

  /* Test consume_root=1 unwind safety when a slot holds an unencodable Secret value! */
  JytValue *bad = jyt_llvm_json_array_literal_seed_value(0);
  bad = push_mix_row(bad, 1, jyt_string("ok-before-secret"), 1.0, 1, 1);
  bad = push_mix_row(bad, 2, jyt_secret_new_builtin(jyt_string("top-secret-token")), 2.0, 0, 1);
  check(jyt_json_array_repr(bad->as.array_value) == JYT_ARRAY_REPR_RECORD, "bad array is RECORD");
  TrapCtx sc = {bad, 0, 1};
  check(expect_runtime_trap(trap_json_secret, &sc), "to_json on Secret field traps cleanly with consume_root=1");
  /* Note: bad was consumed and released by cleanup frame during trap! */

  jyt_llvm_release_value_ptr(rarr);
  jyt_llvm_release_value_ptr(barr);
}

static void test_slab_and_string_balance(void) {
  /* Warm up caches before snapshotting */
  test_managed_cow_materialization_and_widening();
  test_shaped_record_and_equality();
  test_json_parity_and_error_unwind();

  size_t before[JYT_SMALL_CLASSES], after[JYT_SMALL_CLASSES];
  jyt_small_debug_live(before);
  unsigned long long sb_before =
      jyt_alloc_shard_total(JYT_SHARD_STRING_BACKINGS_MADE) - jyt_alloc_shard_total(JYT_SHARD_STRING_BACKINGS_RETIRED);

  for (int iter = 0; iter < 100; iter++) {
    test_managed_cow_materialization_and_widening();
    test_shaped_record_and_equality();
    test_json_parity_and_error_unwind();
  }

  jyt_small_debug_live(after);
  unsigned long long sb_after =
      jyt_alloc_shard_total(JYT_SHARD_STRING_BACKINGS_MADE) - jyt_alloc_shard_total(JYT_SHARD_STRING_BACKINGS_RETIRED);

  check(sb_after == sb_before, "ZERO leaked string backings across 100 full cycles");
  for (unsigned int c = 0; c < JYT_SMALL_CLASSES; c++) {
    check(before[c] == after[c], "ZERO leaked small-slab allocations across 100 full cycles");
  }
}

int main(void) {
  jyt_runtime_init();
  test_primitive_aos_and_zero_alloc_scan();
  test_managed_cow_materialization_and_widening();
  test_shaped_record_and_equality();
  test_json_parity_and_error_unwind();
  test_slab_and_string_balance();
  if (failed) return 1;
  printf("FLAT_RECORD_ARRAY_REPR PASS checks=%d\n", checks);
  return 0;
}
