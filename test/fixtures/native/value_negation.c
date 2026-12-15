#include "value_negation_runtime.c"
#include "value_negation_symbols.h"
extern HeyValue *VN_DIRECT(HeyValue *), *VN_AFTER(HeyValue *);
static void check(int ok, const char *message) {
  if (!ok) { fprintf(stderr, "value negation: %s\n", message); exit(91); }
}
static HeyValue integer(const char *text) {
  HeyValue value = hey_nil();
  check(hey_bigint_parse_decimal(text, strlen(text), &value), "test integer");
  return value;
}
static void integer_case(const char *input, const char *expected) {
  HeyValue value = integer(input), want = integer(expected);
  HeyValue original = hey_value_clone(value);
  unsigned long before = vn_calls;
  HeyValue *result = VN_DIRECT(&value);
  check(vn_calls == before + 1, "one negation of evaluated input");
  check(result && hey_value_is_int(*result) && hey_int_compare_any(*result, want) == 0,
        "unbounded integer result");
  check(hey_int_compare_any(value, original) == 0, "input preserved");
  hey_value_release(original);
  HeyValue alias = hey_value_clone(*result);
  hey_value_release(value); hey_llvm_release_value_ptr(result);
  check(hey_int_compare_any(alias, want) == 0, "independent result owner");
  hey_value_release(alias); hey_value_release(want);
}
static void float_case(double value) {
  HeyValue input = hey_float(value);
  unsigned long before = vn_calls;
  HeyValue *result = VN_DIRECT(&input);
  check(vn_calls == before + 1 && result && result->kind == HEY_FLOAT, "Float dispatch");
  check(result->as.float_value == -value && !!signbit(result->as.float_value) == !!signbit(-value),
        "Float value and signed zero");
  hey_llvm_release_value_ptr(result);
}
static void failure(HeyValue *input, int later, const char *message) {
  HeyFrameCleanup *before = hey_thread_errors.frames;
  unsigned long calls = vn_calls;
  unsigned long long live = vn_sds_born - vn_sds_dead;
  HeyRuntimeRecovery recovery;
  volatile int returned = 0;
  hey_runtime_error_silence_push(); hey_runtime_recovery_push(&recovery);
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery) == 0) {
    HeyValue *result = later ? VN_AFTER(input) : VN_DIRECT(input);
    hey_llvm_release_value_ptr(result); returned = 1;
  }
  hey_runtime_recovery_pop(&recovery, returned ? 0 : 1);
  check(!returned && hey_thread_errors.count == 1, "one managed failure");
  check(strstr(hey_runtime_last_error_message(), message) != NULL, "first diagnostic");
  check(hey_thread_errors.frames == before, "caller cleanup frame restored");
  check(vn_sds_born - vn_sds_dead == live, "temporary String owners retired");
  check(vn_calls == calls + 1, "failed operation evaluated once");
  hey_runtime_error_silence_pop(); hey_runtime_clear_error();
}
static void finish(void) {
  check(vn_sds_born == vn_sds_dead, "all String backings retired");
  check(vn_big_born == vn_big_dead, "all BigInt objects retired");
  printf("value negation PASS SDS=%llu/%llu\n", vn_sds_born, vn_sds_dead);
}
__attribute__((constructor)) static void exercise(void) {
  atexit(finish); hey_runtime_init();
  integer_case("0", "0"); integer_case("-7", "7"); integer_case("7", "-7");
  integer_case("-9223372036854775808", "9223372036854775808");
  integer_case("9223372036854775808", "-9223372036854775808");
  integer_case("-184467440737095516160000000000", "184467440737095516160000000000");
  float_case(0.0); float_case(-0.0); float_case(2.5); float_case(-2.5);
  HeyValue bad = hey_string("owned invalid unary operand remains alive across recovery");
  HeyValue nil = hey_nil(), boolean = hey_bool(1), number = hey_int(7);
  HeyValue secret = hey_secret_new_builtin(hey_string("never render unary secret"));
  HeyValue array = hey_json_empty_array();
  for (int n = 0; n < 24; n++) {
    failure(&bad, 0, "expects two integers"); failure(&nil, 0, "expects two integers");
    failure(&boolean, 0, "expects two integers"); failure(&number, 1, "/ by zero");
    failure(&secret, 0, "expects two integers"); failure(&array, 0, "expects two integers");
  }
  check(hey_sds_refs(hey_string_value_data(&bad)) == 1, "invalid operand credit preserved");
  hey_value_release(bad); hey_value_release(secret); hey_value_release(array);
  HeyValue field = hey_int(9), owner = hey_string("compiler numeric view owner");
  HeyValue borrow = hey_compiler_node_borrow_handle_create(hey_value_clone(owner), &field);
  unsigned long long promotions = atomic_load_explicit(&hey_alloc_stats.node_borrow_promotions, memory_order_relaxed);
  HeyValue *result = VN_DIRECT(&borrow);
  check(result && result->kind == HEY_INT && result->as.int_value == -9, "numeric borrowed scalar view");
  hey_llvm_release_value_ptr(result);
  check(atomic_load_explicit(&hey_alloc_stats.node_borrow_promotions, memory_order_relaxed) == promotions,
        "no implicit compiler-borrow promotion");
  check(hey_compiler_node_borrow_peek(borrow).as.int_value == 9, "borrow remains usable");
  hey_value_release(borrow); hey_value_release(owner);
  unsigned long long made = hey_alloc_shard_total(HEY_SHARD_BOXES_MADE);
  unsigned long long dead = hey_alloc_shard_total(HEY_SHARD_BOXES_RETIRED);
  check(made == dead, "pre-main boxes balanced");
  fprintf(stderr, "NEGATE_PREMAIN_BOXES %llu %llu\n", made, dead);
}
