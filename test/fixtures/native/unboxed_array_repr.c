/* White-box verification of HeyJsonArray tagged unboxed storage & all 12 LLVM fast-path entrypoints. */
#include "../../../runtime/hey_runtime_bundle.c"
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
  HeyRuntimeRecovery recovery;
  HeyFrameCleanup *before = hey_thread_errors.frames;
  volatile int returned = 0;
  hey_runtime_error_silence_push();
  hey_runtime_recovery_push(&recovery);
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery) == 0) {
    fn(ctx);
    returned = 1;
  }
  hey_runtime_recovery_pop(&recovery, returned ? 0 : 1);
  int trapped = (!returned && hey_thread_errors.count == 1 && hey_thread_errors.frames == before);
  hey_runtime_error_silence_pop();
  hey_runtime_clear_error();
  return trapped;
}

static void test_i64_transitions_and_entrypoints(void) {
  check(sizeof(HeyJsonArray) == 32, "HeyJsonArray header stays 32 bytes");
  HeyValue *arr = hey_llvm_json_array_literal_seed_value(0);
  check(hey_json_array_repr(arr->as.array_value) == HEY_ARRAY_REPR_EMPTY, "seed(0) starts EMPTY");

  arr = hey_llvm_array_push_i64_owned(arr, INT64_MIN);
  check(hey_json_array_repr(arr->as.array_value) == HEY_ARRAY_REPR_I64, "EMPTY -> I64 on push_i64_owned");
  arr = hey_llvm_array_push_i64_take_receiver(arr, 42);
  HeyValue *borrowed_push = hey_llvm_array_push_i64(arr, INT64_MAX);
  check(borrowed_push != arr, "borrowing push_i64 leaves borrowed receiver intact");
  check(arr->as.array_value->count == 2 && borrowed_push->as.array_value->count == 3, "borrowed push_i64 counts");
  hey_llvm_release_value_ptr(arr);
  arr = borrowed_push;

  check(hey_llvm_array_get_i64(arr, 0) == INT64_MIN, "get_i64 INT64_MIN");
  check(hey_llvm_array_get_i64(arr, 1) == 42, "get_i64 middle");
  check(hey_llvm_array_get_i64(arr, 2) == INT64_MAX, "get_i64 INT64_MAX");

  /* In-place set_i64_take_receiver vs COW set_i64 */
  int64_t *raw_before = arr->as.array_value->storage.i64_items;
  arr = hey_llvm_array_set_i64_take_receiver(arr, 1, -777);
  check(arr->as.array_value->storage.i64_items == raw_before, "unique set_i64_take_receiver mutates in place");
  check(hey_llvm_array_get_i64(arr, 1) == -777, "set_i64_take_receiver updated element");

  HeyValue *set_borrowed = hey_llvm_array_set_i64(arr, 1, 999);
  check(hey_llvm_array_get_i64(arr, 1) == -777 && hey_llvm_array_get_i64(set_borrowed, 1) == 999, "borrowing set_i64 preserves source");
  hey_llvm_release_value_ptr(set_borrowed);

  /* Shared box (box_refs > 0) COW on _take_receiver + shared payload (array->refs > 1, sole box) COW on _owned */
  HeyValue *alias = hey_llvm_box_retain(arr);
  HeyValue *cow_pushed = hey_llvm_array_push_i64_take_receiver(arr, 12345);
  check(alias->as.array_value->count == 3 && cow_pushed->as.array_value->count == 4, "COW on shared box push_i64_take_receiver");
  HeyValue *cow_set = hey_llvm_array_set_i64_take_receiver(alias, 0, 555);
  check(hey_llvm_array_get_i64(cow_pushed, 0) == INT64_MIN && hey_llvm_array_get_i64(cow_set, 0) == 555, "COW on shared box set_i64_take_receiver");
  hey_llvm_release_value_ptr(cow_set);

  HeyValue payload_share = hey_value_clone(*cow_pushed);
  cow_pushed = hey_llvm_array_push_i64_owned(cow_pushed, 67890);
  check(payload_share.as.array_value->count == 4 && cow_pushed->as.array_value->count == 5, "COW on sole box with shared HeyJsonArray push_i64_owned");
  hey_value_release(payload_share);

  /* Widen I64 -> BOXED via string push, verify get_i64 still reads int elements */
  HeyValue *str_box = hey_llvm_box_value(hey_string("widened"));
  HeyValue *widened = hey_llvm_json_push_value_take_receiver(cow_pushed, str_box);
  hey_llvm_release_value_ptr(str_box);
  check(hey_json_array_repr(widened->as.array_value) == HEY_ARRAY_REPR_BOXED, "I64 -> BOXED on string push");
  check(hey_llvm_array_get_i64(widened, 0) == INT64_MIN && hey_llvm_array_get_i64(widened, 4) == 67890, "get_i64 works transparently after BOXED widening");

  HeyValue iso = hey_value_copy_isolated(*widened);
  check(iso.kind == HEY_ARRAY && iso.as.array_value->count == 6, "isolated copy of widened array");
  hey_value_release(iso);
  hey_llvm_release_value_ptr(widened);
}

static void test_f64_transitions_and_entrypoints(void) {
  HeyValue *arr = hey_llvm_json_array_literal_seed_value(4);
  check(hey_json_array_repr(arr->as.array_value) == HEY_ARRAY_REPR_EMPTY, "preallocated seed(4) starts EMPTY");

  arr = hey_llvm_array_push_f64_owned(arr, 1.5);
  check(hey_json_array_repr(arr->as.array_value) == HEY_ARRAY_REPR_F64, "EMPTY -> F64 on push_f64_owned");
  arr = hey_llvm_array_push_f64_take_receiver(arr, -0.0);
  HeyValue *bpush = hey_llvm_array_push_f64(arr, 3.25);
  hey_llvm_release_value_ptr(arr);
  arr = bpush;

  check(hey_llvm_array_get_f64(arr, 0) == 1.5, "get_f64[0]");
  check(signbit(hey_llvm_array_get_f64(arr, 1)) != 0, "get_f64 preserves -0.0 signbit");
  check(hey_llvm_array_get_f64(arr, 2) == 3.25, "get_f64[2]");

  double *raw_before = arr->as.array_value->storage.f64_items;
  arr = hey_llvm_array_set_f64_take_receiver(arr, 0, 8.75);
  check(arr->as.array_value->storage.f64_items == raw_before, "unique set_f64_take_receiver mutates in place");
  check(hey_llvm_array_get_f64(arr, 0) == 8.75, "set_f64_take_receiver value");

  HeyValue *bset = hey_llvm_array_set_f64(arr, 2, -9.5);
  check(hey_llvm_array_get_f64(arr, 2) == 3.25 && hey_llvm_array_get_f64(bset, 2) == -9.5, "borrowing set_f64 preserves source");
  hey_llvm_release_value_ptr(bset);

  /* Widen F64 -> BOXED by pushing an integer! */
  HeyValue *widened = hey_llvm_array_push_i64_take_receiver(arr, 77);
  check(hey_json_array_repr(widened->as.array_value) == HEY_ARRAY_REPR_BOXED, "F64 + i64 widens to BOXED");
  check(hey_llvm_array_get_f64(widened, 0) == 8.75, "get_f64 works after BOXED widening");
  check(hey_llvm_array_get_i64(widened, 3) == 77, "get_i64 reads widened int slot");
  check(hey_json_array_get_elem(widened->as.array_value, 0).kind == HEY_FLOAT, "float tag preserved on F64->BOXED");
  check(hey_json_array_get_elem(widened->as.array_value, 3).kind == HEY_INT, "int tag preserved on F64->BOXED");
  hey_llvm_release_value_ptr(widened);
}

typedef struct {
  HeyValue *arr;
  int64_t idx;
  double fval;
} TrapCtx;

static void trap_get_i64(void *p) { TrapCtx *c = p; (void)hey_llvm_array_get_i64(c->arr, c->idx); }
static void trap_get_f64(void *p) { TrapCtx *c = p; (void)hey_llvm_array_get_f64(c->arr, c->idx); }
static void trap_set_i64(void *p) { TrapCtx *c = p; (void)hey_llvm_array_set_i64(c->arr, c->idx, 1); }
static void trap_set_f64(void *p) { TrapCtx *c = p; (void)hey_llvm_array_set_f64(c->arr, c->idx, c->fval); }
static void trap_push_f64(void *p) { TrapCtx *c = p; (void)hey_llvm_array_push_f64(c->arr, c->fval); }

static void test_traps_and_balance(void) {
  HeyValue *ia = hey_llvm_array_push_i64_owned(hey_llvm_json_array_literal_seed_value(2), 10);
  ia = hey_llvm_array_push_i64_owned(ia, 20);
  HeyValue *fa = hey_llvm_array_push_f64_owned(hey_llvm_json_array_literal_seed_value(2), 1.5);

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

  hey_llvm_release_value_ptr(ia);
  hey_llvm_release_value_ptr(fa);

  size_t before[HEY_SMALL_CLASSES], after[HEY_SMALL_CLASSES];
  hey_small_debug_live(before);
  for (int r = 0; r < 200; r++) {
    HeyValue *xs = hey_llvm_json_array_literal_seed_value(0);
    for (int64_t k = 0; k < 64; k++) xs = hey_llvm_array_push_i64_owned(xs, k - 10);
    HeyValue *borrowed_ptrs[32];
    for (int64_t k = 0; k < 32; k++) borrowed_ptrs[k] = hey_llvm_json_get_index_borrowed_value(xs, (long)k);
    check(hey_json_array_repr(xs->as.array_value) == HEY_ARRAY_REPR_I64, "32 simultaneous small-int borrows keep I64 repr");
    for (int64_t k = 0; k < 32; k++) check(borrowed_ptrs[k]->kind == HEY_INT && borrowed_ptrs[k]->as.int_value == (long)(k - 10), "simultaneous small-int borrows never alias/clobber");
    HeyValue *large = hey_llvm_array_push_i64_owned(hey_llvm_json_array_literal_seed_value(0), 1000000LL);
    large = hey_llvm_array_push_i64_owned(large, 2000000LL);
    HeyValue *lp0 = hey_llvm_json_get_index_borrowed_value(large, 0);
    HeyValue *lp1 = hey_llvm_json_get_index_borrowed_value(large, 1);
    check(lp0->as.int_value == 1000000L && lp1->as.int_value == 2000000L, "simultaneous large-int borrows never clobber");
    hey_llvm_release_value_ptr(large);
    HeyValue copy = hey_value_copy_isolated(*xs);
    hey_value_release(copy);
    hey_llvm_release_value_ptr(xs);
  }
  hey_small_debug_live(after);
  for (unsigned int i = 0; i < HEY_SMALL_CLASSES; i++) {
    check(before[i] == after[i], "small-slab live count balanced across 200 cycles");
  }
}

static void test_native_call_arg_elem_lifetime_once(const char *lib_path) {
  HeyValue opened = hey_native_open_builtin(
    hey_string(lib_path),
    hey_string("hey_native_echo_extension_v1")
  );
  HeyValue open_ok = hey_json_get_key_borrowed(&opened, "ok");
  check(open_ok.kind == HEY_BOOL && open_ok.as.bool_value != 0, "Native.open echo extension succeeds");
  HeyValue status_obj = hey_json_get_key_borrowed(&opened, "value");
  HeyValue handle_val = hey_json_get_key_borrowed(&status_obj, "handle");
  check(handle_val.kind == HEY_INT, "Native.open returns integer handle");
  long handle_id = handle_val.kind == HEY_INT ? handle_val.as.int_value : 0;
  hey_value_release(handle_val);
  hey_value_release(status_obj);

  HeyValue *args_box = hey_llvm_json_array_literal_seed_value(0);
  args_box = hey_llvm_array_push_i64_owned(args_box, 42);
  const char *strs[4] = {"hola", "hello", "127.0.0.1", "longer-heap-string-payload"};
  for (int i = 0; i < 4; i++) {
    HeyValue *sb = hey_llvm_box_value(hey_string(strs[i]));
    args_box = hey_llvm_json_push_value_take_receiver(args_box, sb);
    hey_llvm_release_value_ptr(sb);
  }

  HeyValue args_val = hey_value_clone(*args_box);
  hey_llvm_release_value_ptr(args_box);

  HeyValue call_res = hey_native_call_builtin(
    hey_int(handle_id),
    hey_string("echo_mix"),
    args_val,
    hey_bool(0)
  );
  HeyValue call_ok = hey_json_get_key_borrowed(&call_res, "ok");
  check(call_ok.kind == HEY_BOOL && call_ok.as.bool_value != 0, "Native.call echo_mix succeeds");
  HeyValue payload = hey_json_get_key_borrowed(&call_res, "value");
  const char *expected = "42|hola|hello|127.0.0.1|longer-heap-string-payload";
  check(payload.kind == HEY_STRING &&
        hey_str_length(&payload.as.str) == strlen(expected) &&
        memcmp(hey_str_data(&payload.as.str), expected, strlen(expected)) == 0,
        "Native.call preserves inline <=12B HeyStr and heap string arguments without dangling stack pointer");
  hey_value_release(payload);
  hey_value_release(call_res);

  HeyValue closed = hey_native_close_builtin(hey_int(handle_id));
  HeyValue close_ok = hey_json_get_key_borrowed(&closed, "ok");
  check(close_ok.kind == HEY_BOOL && close_ok.as.bool_value != 0, "Native.close echo extension succeeds");
  hey_value_release(closed);
  hey_value_release(opened);
}

static void test_native_call_arg_elem_lifetime(const char *lib_path) {
  test_native_call_arg_elem_lifetime_once(lib_path);
  unsigned long long live_after_warmup =
    hey_alloc_shard_total(HEY_SHARD_STRING_BACKINGS_MADE) - hey_alloc_shard_total(HEY_SHARD_STRING_BACKINGS_RETIRED);
  for (int iter = 0; iter < 50; iter++) {
    test_native_call_arg_elem_lifetime_once(lib_path);
  }
  unsigned long long live_after_loop =
    hey_alloc_shard_total(HEY_SHARD_STRING_BACKINGS_MADE) - hey_alloc_shard_total(HEY_SHARD_STRING_BACKINGS_RETIRED);
  check(live_after_loop == live_after_warmup, "Native.call echo_mix leaks zero string backings across 50 iterations");
}

int main(int argc, char **argv) {
  hey_runtime_init();
  test_i64_transitions_and_entrypoints();
  test_f64_transitions_and_entrypoints();
  test_traps_and_balance();
  if (argc > 1 && argv[1] && argv[1][0]) {
    test_native_call_arg_elem_lifetime(argv[1]);
  }
  hey_runtime_shutdown();
  printf("UNBOXED_ARRAY_REPR %s checks=%d\n", failed ? "FAIL" : "PASS", checks);
  return failed ? 91 : 0;
}
