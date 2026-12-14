/* White-box verification of JYT_ARRAY_REPR_RECORD (Flat Unboxed Record Arrays / AoS Value Types). */
#include "../../../runtime/jyt_runtime_bundle.c"
#include <math.h>
#include <pthread.h>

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
  JytValue out = jyt_json_stringify(jyt_value_clone(*c->arr));
  jyt_value_release(out);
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
    JytValue rec_s = canon ? jyt_json_stringify_canonical(jyt_value_clone(*rarr))
                           : jyt_json_stringify(jyt_value_clone(*rarr));
    check(rec_s.kind == JYT_STRING, "record array stringify produces string");
    JytValue boxed_s = canon ? jyt_json_stringify_canonical(jyt_value_clone(*barr))
                             : jyt_json_stringify(jyt_value_clone(*barr));
    check(boxed_s.kind == JYT_STRING, "boxed encode produces string");
    int same = (jyt_str_length(&rec_s.as.str) == jyt_str_length(&boxed_s.as.str) &&
                memcmp(jyt_str_data(&rec_s.as.str), jyt_str_data(&boxed_s.as.str), jyt_str_length(&rec_s.as.str)) == 0);
    if (!same) {
      fprintf(stderr, "DIFF canon=%d:\n  REC  (%zu): %.*s\n  BOXED(%zu): %.*s\n",
              canon, jyt_str_length(&rec_s.as.str), (int)jyt_str_length(&rec_s.as.str), jyt_str_data(&rec_s.as.str),
              jyt_str_length(&boxed_s.as.str), (int)jyt_str_length(&boxed_s.as.str), jyt_str_data(&boxed_s.as.str));
    }
    check(same, canon ? "canonical JSON byte-exact parity" : "standard JSON byte-exact parity");
    jyt_value_release(rec_s);
    jyt_value_release(boxed_s);
  }

  /* Test unwind safety when a record array slot holds an unencodable Secret value! */
  JytValue *bad = jyt_llvm_json_array_literal_seed_value(0);
  bad = push_mix_row(bad, 1, jyt_string("ok-before-secret"), 1.0, 1, 1);
  bad = push_mix_row(bad, 2, jyt_secret_new_builtin(jyt_string("top-secret-token")), 2.0, 0, 1);
  check(jyt_json_array_repr(bad->as.array_value) == JYT_ARRAY_REPR_RECORD, "bad array is RECORD");
  TrapCtx sc = {bad, 0, 0};
  check(expect_runtime_trap(trap_json_secret, &sc), "jyt_json_stringify on Secret field traps cleanly without leaking");
  jyt_llvm_release_value_ptr(bad);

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

typedef struct {
  JytValue *flat_rec_arr;
  JytValue *shaped_rec_arr;
  JytValue *i64_arr;
  JytValue *f64_arr;
  JytValue *bool_arr;
  int tid;
  int errs;
} SharedReadWorkerCtx;

static void *shared_read_worker(void *arg) {
  SharedReadWorkerCtx *c = (SharedReadWorkerCtx *)arg;
  int errs = 0;
  for (int iter = 0; iter < 500; iter++) {
    for (long i = 0; i < 8; i++) {
      JytValue *fr = jyt_llvm_json_get_index_borrowed_value(c->flat_rec_arr, i);
      if (!fr || fr->kind != JYT_JSON) { errs++; continue; }
      JytValue idv = jyt_json_get_key_borrowed(fr, "z_id");
      if (idv.kind != JYT_INT || idv.as.int_value != i + 100) errs++;
      jyt_value_release(idv);

      JytValue *sr = jyt_llvm_index_read_index_borrowed_value(c->shaped_rec_arr, i);
      if (!sr || sr->kind != JYT_JSON) errs++;

      JytValue *iv = jyt_llvm_json_get_index_borrowed_value(c->i64_arr, i);
      if (!iv || iv->kind != JYT_INT || iv->as.int_value != 1000000L + i) errs++;

      JytValue *fv = jyt_llvm_json_get_index_borrowed_value(c->f64_arr, i);
      if (!fv || fv->kind != JYT_FLOAT || fabs(fv->as.float_value - ((double)i * 1.5)) > 1e-9) errs++;

      JytValue *bv = jyt_llvm_json_get_index_borrowed_value(c->bool_arr, i);
      if (!bv || bv->kind != JYT_BOOL || bv->as.bool_value != ((i & 1) == 0 ? 1 : 0)) errs++;
    }
  }
  c->errs = errs;
  return NULL;
}

/* P0-B1 regression: concurrent multi-thread borrowed-index reads on shared flat record / I64 / F64 / BOOL arrays. */
static void test_p0_b1_shared_concurrent_reads(void) {
  JytValue *flat_arr = jyt_llvm_json_array_literal_seed_value(0);
  JytValue *shaped_arr = jyt_llvm_json_array_literal_seed_value(0);
  JytValue *i64_arr = jyt_llvm_json_array_literal_seed_value(0);
  JytValue *f64_arr = jyt_llvm_json_array_literal_seed_value(0);
  JytValue *bool_arr = jyt_llvm_json_array_literal_seed_value(0);
  static const char *const sk[2] = {"a", "b"};

  for (int i = 0; i < 8; i++) {
    char name_buf[64];
    snprintf(name_buf, sizeof(name_buf), "shared-concurrent-heap-string-%d-pad", i);
    flat_arr = push_mix_row(flat_arr, i + 100, jyt_string(name_buf), (double)i * 2.5, (i & 1) == 0, 1);

    JytJsonObject *so = jyt_json_shaped_new(sk, 2);
    JytValue *sv = jyt_json_shaped_values(so);
    sv[0] = jyt_int(i + 200);
    sv[1] = jyt_string(name_buf);
    JytValue sval = jyt_json_value_take(so);
    jyt_json_array_append_take(shaped_arr->as.array_value, sval);

    jyt_json_array_append_take(i64_arr->as.array_value, jyt_int(1000000L + i));
    jyt_json_array_append_take(f64_arr->as.array_value, jyt_float((double)i * 1.5));
    jyt_json_array_append_take(bool_arr->as.array_value, jyt_bool((i & 1) == 0));
  }
  check(jyt_json_array_repr(flat_arr->as.array_value) == JYT_ARRAY_REPR_RECORD, "P0-B1 flat_arr starts RECORD");
  check(jyt_json_array_repr(shaped_arr->as.array_value) == JYT_ARRAY_REPR_RECORD, "P0-B1 shaped_arr starts RECORD");
  check(jyt_json_array_repr(i64_arr->as.array_value) == JYT_ARRAY_REPR_I64, "P0-B1 i64_arr starts I64");
  check(jyt_json_array_repr(f64_arr->as.array_value) == JYT_ARRAY_REPR_F64, "P0-B1 f64_arr starts F64");
  check(jyt_json_array_repr(bool_arr->as.array_value) == JYT_ARRAY_REPR_BOOL, "P0-B1 bool_arr starts BOOL");

  /* Freeze via jyt_value_freeze_shared_value (flat/i64/f64/bool) and jyt_value_prepare_global_share (shaped). */
  *flat_arr = jyt_value_freeze_shared_value(*flat_arr, 0);
  *i64_arr = jyt_value_freeze_shared_value(*i64_arr, 0);
  *f64_arr = jyt_value_freeze_shared_value(*f64_arr, 0);
  *bool_arr = jyt_value_freeze_shared_value(*bool_arr, 0);
  jyt_value_prepare_global_share(shaped_arr);

  check(jyt_json_array_repr(flat_arr->as.array_value) == JYT_ARRAY_REPR_BOXED, "P0-B1 frozen flat_arr materialized to BOXED");
  check(jyt_json_array_repr(shaped_arr->as.array_value) == JYT_ARRAY_REPR_BOXED, "P0-B1 global-shared shaped_arr materialized to BOXED");
  check((flat_arr->as.array_value->storage.items[0].as.json_value->refs & JYT_RC_SHARED_ATOMIC_BIT32) != 0u,
        "P0-B1 frozen element obj has SHARED_ATOMIC bit");
  check((shaped_arr->as.array_value->storage.items[0].as.json_value->refs & JYT_RC_SHARED_ATOMIC_BIT32) != 0u,
        "P0-B1 global-shared element obj has SHARED_ATOMIC bit");

  pthread_t threads[4];
  SharedReadWorkerCtx ctx[4];
  for (int t = 0; t < 4; t++) {
    ctx[t] = (SharedReadWorkerCtx){flat_arr, shaped_arr, i64_arr, f64_arr, bool_arr, t, 0};
    pthread_create(&threads[t], NULL, shared_read_worker, &ctx[t]);
  }
  for (int t = 0; t < 4; t++) {
    pthread_join(threads[t], NULL);
    check(ctx[t].errs == 0, "P0-B1 concurrent reader thread saw zero errors");
  }
  /* Scalar arrays remain unboxed after borrowed reads! */
  check(jyt_json_array_repr(i64_arr->as.array_value) == JYT_ARRAY_REPR_I64, "P0-B1 i64_arr stays I64 after borrowed reads");
  check(jyt_json_array_repr(f64_arr->as.array_value) == JYT_ARRAY_REPR_F64, "P0-B1 f64_arr stays F64 after borrowed reads");
  check(jyt_json_array_repr(bool_arr->as.array_value) == JYT_ARRAY_REPR_BOOL, "P0-B1 bool_arr stays BOOL after borrowed reads");

  jyt_llvm_release_value_ptr(flat_arr);
  jyt_llvm_release_value_ptr(shaped_arr);
  jyt_llvm_release_value_ptr(i64_arr);
  jyt_llvm_release_value_ptr(f64_arr);
  jyt_llvm_release_value_ptr(bool_arr);
}

/* P0-B2 regression: heap flat & shaped record arrays widened inside a nested @region must NOT dangle after pop! */
static void test_p0_b2_region_escape_widen(void) {
  JytValue *flat_arr = jyt_llvm_json_array_literal_seed_value(0);
  JytValue *shaped_arr = jyt_llvm_json_array_literal_seed_value(0);
  static const char *const sk[2] = {"x", "tag"};
  for (int i = 0; i < 16; i++) {
    char sbuf[64];
    snprintf(sbuf, sizeof(sbuf), "region-escape-test-heap-string-%02d-xxxx", i);
    flat_arr = push_mix_row(flat_arr, i * 10, jyt_string(sbuf), (double)i + 0.25, i & 1, 1);
    JytJsonObject *so = jyt_json_shaped_new(sk, 2);
    JytValue *sv = jyt_json_shaped_values(so);
    sv[0] = jyt_int(i * 100);
    sv[1] = jyt_string(sbuf);
    jyt_json_array_append_take(shaped_arr->as.array_value, jyt_json_value_take(so));
  }
  check(!jyt_json_array_in_region(flat_arr->as.array_value), "P0-B2 flat_arr is heap-owned");
  check(!jyt_json_array_in_region(shaped_arr->as.array_value), "P0-B2 shaped_arr is heap-owned");
  check(jyt_json_array_repr(flat_arr->as.array_value) == JYT_ARRAY_REPR_RECORD, "P0-B2 flat_arr starts RECORD");
  check(jyt_json_array_repr(shaped_arr->as.array_value) == JYT_ARRAY_REPR_RECORD, "P0-B2 shaped_arr starts RECORD");

  /* Enter an inner lexical @region and widen BOTH outer heap arrays inside it! */
  void *inner_reg = jyt_region_push();
  (void)jyt_llvm_json_get_index_borrowed_value(flat_arr, 0);
  jyt_json_array_append_take(shaped_arr->as.array_value, jyt_int(9999));
  check(jyt_json_array_repr(flat_arr->as.array_value) == JYT_ARRAY_REPR_BOXED, "P0-B2 flat_arr widened inside inner region");
  check(jyt_json_array_repr(shaped_arr->as.array_value) == JYT_ARRAY_REPR_BOXED, "P0-B2 shaped_arr widened inside inner region");
  /* Pop the inner region -- previously this freed every materialized JytJsonObject* (instant UAF)! */
  jyt_region_pop(inner_reg);

  /* Touch every element AFTER inner_reg is freed/scribbled! */
  for (int i = 0; i < 16; i++) {
    JytValue *fo = &flat_arr->as.array_value->storage.items[i];
    check(fo->kind == JYT_JSON && (fo->as.json_value->capacity & JYT_JSON_SHAPED_REGION_FLAG) == 0u,
          "P0-B2 widened flat element is heap-owned (no REGION_FLAG)");
    JytValue idv = jyt_json_get_key_borrowed(fo, "z_id");
    check(idv.kind == JYT_INT && idv.as.int_value == i * 10, "P0-B2 flat element id survives region pop");
    jyt_value_release(idv);

    JytValue *so = &shaped_arr->as.array_value->storage.items[i];
    check(so->kind == JYT_JSON && (so->as.json_value->capacity & JYT_JSON_SHAPED_REGION_FLAG) == 0u,
          "P0-B2 widened shaped element is heap-owned (no REGION_FLAG)");
    JytValue xv = jyt_json_get_key_borrowed(so, "x");
    check(xv.kind == JYT_INT && xv.as.int_value == i * 100, "P0-B2 shaped element x survives region pop");
    jyt_value_release(xv);
  }
  jyt_llvm_release_value_ptr(flat_arr);
  jyt_llvm_release_value_ptr(shaped_arr);
}

int main(void) {
  jyt_runtime_init();
  test_primitive_aos_and_zero_alloc_scan();
  test_managed_cow_materialization_and_widening();
  test_shaped_record_and_equality();
  test_json_parity_and_error_unwind();
  test_p0_b1_shared_concurrent_reads();
  test_p0_b2_region_escape_widen();
  test_slab_and_string_balance();
  if (failed) return 1;
  printf("FLAT_RECORD_ARRAY_REPR PASS checks=%d\n", checks);
  return 0;
}
