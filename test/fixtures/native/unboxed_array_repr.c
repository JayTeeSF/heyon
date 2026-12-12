/* White-box verification of JytJsonArray tagged unboxed storage & all 12 LLVM fast-path entrypoints. */
#include "../../../runtime/jyt_runtime_bundle.c"
#include <math.h>

static int failed, checks;
static void check(int yes, const char *why) {
  checks++;
  if (!yes) {
    failed = 1;
    fprintf(stderr, "unboxed_array_repr FAIL: %s\n", why);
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

static void test_i64_transitions_and_entrypoints(void) {
  check(sizeof(JytJsonArray) == 32, "JytJsonArray header stays 32 bytes");
  JytValue *arr = jyt_llvm_json_array_literal_seed_value(0);
  check(jyt_json_array_repr(arr->as.array_value) == JYT_ARRAY_REPR_EMPTY, "seed(0) starts EMPTY");

  arr = jyt_llvm_array_push_i64_owned(arr, INT64_MIN);
  check(jyt_json_array_repr(arr->as.array_value) == JYT_ARRAY_REPR_I64, "EMPTY -> I64 on push_i64_owned");
  arr = jyt_llvm_array_push_i64_take_receiver(arr, 42);
  JytValue *borrowed_push = jyt_llvm_array_push_i64(arr, INT64_MAX);
  check(borrowed_push != arr, "borrowing push_i64 leaves borrowed receiver intact");
  check(arr->as.array_value->count == 2 && borrowed_push->as.array_value->count == 3, "borrowed push_i64 counts");
  jyt_llvm_release_value_ptr(arr);
  arr = borrowed_push;

  check(jyt_llvm_array_get_i64(arr, 0) == INT64_MIN, "get_i64 INT64_MIN");
  check(jyt_llvm_array_get_i64(arr, 1) == 42, "get_i64 middle");
  check(jyt_llvm_array_get_i64(arr, 2) == INT64_MAX, "get_i64 INT64_MAX");

  /* In-place set_i64_take_receiver vs COW set_i64 */
  int64_t *raw_before = arr->as.array_value->storage.i64_items;
  arr = jyt_llvm_array_set_i64_take_receiver(arr, 1, -777);
  check(arr->as.array_value->storage.i64_items == raw_before, "unique set_i64_take_receiver mutates in place");
  check(jyt_llvm_array_get_i64(arr, 1) == -777, "set_i64_take_receiver updated element");

  JytValue *set_borrowed = jyt_llvm_array_set_i64(arr, 1, 999);
  check(jyt_llvm_array_get_i64(arr, 1) == -777 && jyt_llvm_array_get_i64(set_borrowed, 1) == 999, "borrowing set_i64 preserves source");
  jyt_llvm_release_value_ptr(set_borrowed);

  /* Shared box (box_refs > 0) COW on _take_receiver + shared payload (array->refs > 1, sole box) COW on _owned */
  JytValue *alias = jyt_llvm_box_retain(arr);
  JytValue *cow_pushed = jyt_llvm_array_push_i64_take_receiver(arr, 12345);
  check(alias->as.array_value->count == 3 && cow_pushed->as.array_value->count == 4, "COW on shared box push_i64_take_receiver");
  JytValue *cow_set = jyt_llvm_array_set_i64_take_receiver(alias, 0, 555);
  check(jyt_llvm_array_get_i64(cow_pushed, 0) == INT64_MIN && jyt_llvm_array_get_i64(cow_set, 0) == 555, "COW on shared box set_i64_take_receiver");
  jyt_llvm_release_value_ptr(cow_set);

  JytValue payload_share = jyt_value_clone(*cow_pushed);
  cow_pushed = jyt_llvm_array_push_i64_owned(cow_pushed, 67890);
  check(payload_share.as.array_value->count == 4 && cow_pushed->as.array_value->count == 5, "COW on sole box with shared JytJsonArray push_i64_owned");
  jyt_value_release(payload_share);

  /* Widen I64 -> BOXED via string push, verify get_i64 still reads int elements */
  JytValue *str_box = jyt_llvm_box_value(jyt_string("widened"));
  JytValue *widened = jyt_llvm_json_push_value_take_receiver(cow_pushed, str_box);
  jyt_llvm_release_value_ptr(str_box);
  check(jyt_json_array_repr(widened->as.array_value) == JYT_ARRAY_REPR_BOXED, "I64 -> BOXED on string push");
  check(jyt_llvm_array_get_i64(widened, 0) == INT64_MIN && jyt_llvm_array_get_i64(widened, 4) == 67890, "get_i64 works transparently after BOXED widening");

  JytValue iso = jyt_value_copy_isolated(*widened);
  check(iso.kind == JYT_ARRAY && iso.as.array_value->count == 6, "isolated copy of widened array");
  jyt_value_release(iso);
  jyt_llvm_release_value_ptr(widened);
}

static void test_f64_transitions_and_entrypoints(void) {
  JytValue *arr = jyt_llvm_json_array_literal_seed_value(4);
  check(jyt_json_array_repr(arr->as.array_value) == JYT_ARRAY_REPR_EMPTY, "preallocated seed(4) starts EMPTY");

  arr = jyt_llvm_array_push_f64_owned(arr, 1.5);
  check(jyt_json_array_repr(arr->as.array_value) == JYT_ARRAY_REPR_F64, "EMPTY -> F64 on push_f64_owned");
  arr = jyt_llvm_array_push_f64_take_receiver(arr, -0.0);
  JytValue *bpush = jyt_llvm_array_push_f64(arr, 3.25);
  jyt_llvm_release_value_ptr(arr);
  arr = bpush;

  check(jyt_llvm_array_get_f64(arr, 0) == 1.5, "get_f64[0]");
  check(signbit(jyt_llvm_array_get_f64(arr, 1)) != 0, "get_f64 preserves -0.0 signbit");
  check(jyt_llvm_array_get_f64(arr, 2) == 3.25, "get_f64[2]");

  double *raw_before = arr->as.array_value->storage.f64_items;
  arr = jyt_llvm_array_set_f64_take_receiver(arr, 0, 8.75);
  check(arr->as.array_value->storage.f64_items == raw_before, "unique set_f64_take_receiver mutates in place");
  check(jyt_llvm_array_get_f64(arr, 0) == 8.75, "set_f64_take_receiver value");

  JytValue *bset = jyt_llvm_array_set_f64(arr, 2, -9.5);
  check(jyt_llvm_array_get_f64(arr, 2) == 3.25 && jyt_llvm_array_get_f64(bset, 2) == -9.5, "borrowing set_f64 preserves source");
  jyt_llvm_release_value_ptr(bset);

  /* Widen F64 -> BOXED by pushing an integer! */
  JytValue *widened = jyt_llvm_array_push_i64_take_receiver(arr, 77);
  check(jyt_json_array_repr(widened->as.array_value) == JYT_ARRAY_REPR_BOXED, "F64 + i64 widens to BOXED");
  check(jyt_llvm_array_get_f64(widened, 0) == 8.75, "get_f64 works after BOXED widening");
  check(jyt_llvm_array_get_i64(widened, 3) == 77, "get_i64 reads widened int slot");
  check(jyt_json_array_get_elem(widened->as.array_value, 0).kind == JYT_FLOAT, "float tag preserved on F64->BOXED");
  check(jyt_json_array_get_elem(widened->as.array_value, 3).kind == JYT_INT, "int tag preserved on F64->BOXED");
  jyt_llvm_release_value_ptr(widened);
}

typedef struct {
  JytValue *arr;
  int64_t idx;
  double fval;
} TrapCtx;

static void trap_get_i64(void *p) { TrapCtx *c = p; (void)jyt_llvm_array_get_i64(c->arr, c->idx); }
static void trap_get_f64(void *p) { TrapCtx *c = p; (void)jyt_llvm_array_get_f64(c->arr, c->idx); }
static void trap_set_i64(void *p) { TrapCtx *c = p; (void)jyt_llvm_array_set_i64(c->arr, c->idx, 1); }
static void trap_set_f64(void *p) { TrapCtx *c = p; (void)jyt_llvm_array_set_f64(c->arr, c->idx, c->fval); }
static void trap_push_f64(void *p) { TrapCtx *c = p; (void)jyt_llvm_array_push_f64(c->arr, c->fval); }

static void test_traps_and_balance(void) {
  JytValue *ia = jyt_llvm_array_push_i64_owned(jyt_llvm_json_array_literal_seed_value(2), 10);
  ia = jyt_llvm_array_push_i64_owned(ia, 20);
  JytValue *fa = jyt_llvm_array_push_f64_owned(jyt_llvm_json_array_literal_seed_value(2), 1.5);

  TrapCtx c1 = {ia, -1, 0.0};
  TrapCtx c2 = {ia, 2, 0.0};
  check(expect_runtime_trap(trap_get_i64, &c1), "get_i64 negative traps");
  check(expect_runtime_trap(trap_get_i64, &c2), "get_i64 OOB traps");
  check(expect_runtime_trap(trap_set_i64, &c1), "set_i64 negative traps");
  check(expect_runtime_trap(trap_set_i64, &c2), "set_i64 OOB traps");

  TrapCtx c3 = {fa, -1, 1.0};
  TrapCtx c4 = {fa, 1, 1.0};
  TrapCtx c_nan = {fa, 0, NAN};
  TrapCtx c_inf = {fa, 0, INFINITY};
  check(expect_runtime_trap(trap_get_f64, &c3), "get_f64 negative traps");
  check(expect_runtime_trap(trap_get_f64, &c4), "get_f64 OOB traps");
  check(expect_runtime_trap(trap_set_f64, &c3), "set_f64 negative traps");
  check(expect_runtime_trap(trap_set_f64, &c_nan), "set_f64 NaN traps");
  check(expect_runtime_trap(trap_push_f64, &c_nan), "push_f64 NaN traps");
  check(expect_runtime_trap(trap_push_f64, &c_inf), "push_f64 Inf traps");

  jyt_llvm_release_value_ptr(ia);
  jyt_llvm_release_value_ptr(fa);

  size_t before[JYT_SMALL_CLASSES], after[JYT_SMALL_CLASSES];
  jyt_small_debug_live(before);
  for (int r = 0; r < 200; r++) {
    JytValue *xs = jyt_llvm_json_array_literal_seed_value(0);
    for (int64_t k = 0; k < 64; k++) xs = jyt_llvm_array_push_i64_owned(xs, k - 10);
    JytValue *borrowed_ptrs[32];
    for (int64_t k = 0; k < 32; k++) borrowed_ptrs[k] = jyt_llvm_json_get_index_borrowed_value(xs, (long)k);
    check(jyt_json_array_repr(xs->as.array_value) == JYT_ARRAY_REPR_I64, "32 simultaneous small-int borrows keep I64 repr");
    for (int64_t k = 0; k < 32; k++) check(borrowed_ptrs[k]->kind == JYT_INT && borrowed_ptrs[k]->as.int_value == (long)(k - 10), "simultaneous small-int borrows never alias/clobber");
    JytValue *large = jyt_llvm_array_push_i64_owned(jyt_llvm_json_array_literal_seed_value(0), 1000000LL);
    large = jyt_llvm_array_push_i64_owned(large, 2000000LL);
    JytValue *lp0 = jyt_llvm_json_get_index_borrowed_value(large, 0);
    JytValue *lp1 = jyt_llvm_json_get_index_borrowed_value(large, 1);
    check(lp0->as.int_value == 1000000L && lp1->as.int_value == 2000000L, "simultaneous large-int borrows never clobber");
    jyt_llvm_release_value_ptr(large);
    JytValue copy = jyt_value_copy_isolated(*xs);
    jyt_value_release(copy);
    jyt_llvm_release_value_ptr(xs);
  }
  jyt_small_debug_live(after);
  for (unsigned int i = 0; i < JYT_SMALL_CLASSES; i++) {
    check(before[i] == after[i], "small-slab live count balanced across 200 cycles");
  }
}

static void test_native_call_arg_elem_lifetime_once(const char *lib_path) {
  JytValue opened = jyt_native_open_builtin(
    jyt_string(lib_path),
    jyt_string("hey_native_echo_extension_v1")
  );
  JytValue open_ok = jyt_json_get_key_borrowed(&opened, "ok");
  check(open_ok.kind == JYT_BOOL && open_ok.as.bool_value != 0, "Native.open echo extension succeeds");
  JytValue status_obj = jyt_json_get_key_borrowed(&opened, "value");
  JytValue handle_val = jyt_json_get_key_borrowed(&status_obj, "handle");
  check(handle_val.kind == JYT_INT, "Native.open returns integer handle");
  long handle_id = handle_val.kind == JYT_INT ? handle_val.as.int_value : 0;
  jyt_value_release(handle_val);
  jyt_value_release(status_obj);

  JytValue *args_box = jyt_llvm_json_array_literal_seed_value(0);
  args_box = jyt_llvm_array_push_i64_owned(args_box, 42);
  const char *strs[4] = {"hola", "hello", "127.0.0.1", "longer-heap-string-payload"};
  for (int i = 0; i < 4; i++) {
    JytValue *sb = jyt_llvm_box_value(jyt_string(strs[i]));
    args_box = jyt_llvm_json_push_value_take_receiver(args_box, sb);
    jyt_llvm_release_value_ptr(sb);
  }

  JytValue args_val = jyt_value_clone(*args_box);
  jyt_llvm_release_value_ptr(args_box);

  JytValue call_res = jyt_native_call_builtin(
    jyt_int(handle_id),
    jyt_string("echo_mix"),
    args_val,
    jyt_bool(0)
  );
  JytValue call_ok = jyt_json_get_key_borrowed(&call_res, "ok");
  check(call_ok.kind == JYT_BOOL && call_ok.as.bool_value != 0, "Native.call echo_mix succeeds");
  JytValue payload = jyt_json_get_key_borrowed(&call_res, "value");
  const char *expected = "42|hola|hello|127.0.0.1|longer-heap-string-payload";
  check(payload.kind == JYT_STRING &&
        jyt_str_length(&payload.as.str) == strlen(expected) &&
        memcmp(jyt_str_data(&payload.as.str), expected, strlen(expected)) == 0,
        "Native.call preserves inline <=12B JytStr and heap string arguments without dangling stack pointer");
  jyt_value_release(payload);
  jyt_value_release(call_res);

  JytValue closed = jyt_native_close_builtin(jyt_int(handle_id));
  JytValue close_ok = jyt_json_get_key_borrowed(&closed, "ok");
  check(close_ok.kind == JYT_BOOL && close_ok.as.bool_value != 0, "Native.close echo extension succeeds");
  jyt_value_release(closed);
  jyt_value_release(opened);
}

static void test_native_call_arg_elem_lifetime(const char *lib_path) {
  test_native_call_arg_elem_lifetime_once(lib_path);
  unsigned long long live_after_warmup =
    jyt_alloc_shard_total(JYT_SHARD_STRING_BACKINGS_MADE) - jyt_alloc_shard_total(JYT_SHARD_STRING_BACKINGS_RETIRED);
  for (int iter = 0; iter < 50; iter++) {
    test_native_call_arg_elem_lifetime_once(lib_path);
  }
  unsigned long long live_after_loop =
    jyt_alloc_shard_total(JYT_SHARD_STRING_BACKINGS_MADE) - jyt_alloc_shard_total(JYT_SHARD_STRING_BACKINGS_RETIRED);
  check(live_after_loop == live_after_warmup, "Native.call echo_mix leaks zero string backings across 50 iterations");
}

int main(int argc, char **argv) {
  jyt_runtime_init();
  test_i64_transitions_and_entrypoints();
  test_f64_transitions_and_entrypoints();
  test_traps_and_balance();
  if (argc > 1 && argv[1] && argv[1][0]) {
    test_native_call_arg_elem_lifetime(argv[1]);
  }
  jyt_runtime_shutdown();
  printf("UNBOXED_ARRAY_REPR %s checks=%d\n", failed ? "FAIL" : "PASS", checks);
  return failed ? 91 : 0;
}
