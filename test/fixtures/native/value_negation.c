#include "value_negation_runtime.c"
#include "value_negation_symbols.h"
extern JytValue *VN_DIRECT(JytValue *), *VN_AFTER(JytValue *);
static void check(int ok, const char *message) {
  if (!ok) { fprintf(stderr, "value negation: %s\n", message); exit(91); }
}
static JytValue integer(const char *text) {
  JytValue value = jyt_nil();
  check(jyt_bigint_parse_decimal(text, strlen(text), &value), "test integer");
  return value;
}
static void integer_case(const char *input, const char *expected) {
  JytValue value = integer(input), want = integer(expected);
  JytValue original = jyt_value_clone(value);
  unsigned long before = vn_calls;
  JytValue *result = VN_DIRECT(&value);
  check(vn_calls == before + 1, "one negation of evaluated input");
  check(result && jyt_value_is_int(*result) && jyt_int_compare_any(*result, want) == 0,
        "unbounded integer result");
  check(jyt_int_compare_any(value, original) == 0, "input preserved");
  jyt_value_release(original);
  JytValue alias = jyt_value_clone(*result);
  jyt_value_release(value); jyt_llvm_release_value_ptr(result);
  check(jyt_int_compare_any(alias, want) == 0, "independent result owner");
  jyt_value_release(alias); jyt_value_release(want);
}
static void float_case(double value) {
  JytValue input = jyt_float(value);
  unsigned long before = vn_calls;
  JytValue *result = VN_DIRECT(&input);
  check(vn_calls == before + 1 && result && result->kind == JYT_FLOAT, "Float dispatch");
  check(result->as.float_value == -value && !!signbit(result->as.float_value) == !!signbit(-value),
        "Float value and signed zero");
  jyt_llvm_release_value_ptr(result);
}
static void failure(JytValue *input, int later, const char *message) {
  JytFrameCleanup *before = jyt_thread_errors.frames;
  unsigned long calls = vn_calls;
  unsigned long long live = vn_sds_born - vn_sds_dead;
  JytRuntimeRecovery recovery;
  volatile int returned = 0;
  jyt_runtime_error_silence_push(); jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) == 0) {
    JytValue *result = later ? VN_AFTER(input) : VN_DIRECT(input);
    jyt_llvm_release_value_ptr(result); returned = 1;
  }
  jyt_runtime_recovery_pop(&recovery, returned ? 0 : 1);
  check(!returned && jyt_thread_errors.count == 1, "one managed failure");
  check(strstr(jyt_runtime_last_error_message(), message) != NULL, "first diagnostic");
  check(jyt_thread_errors.frames == before, "caller cleanup frame restored");
  check(vn_sds_born - vn_sds_dead == live, "temporary String owners retired");
  check(vn_calls == calls + 1, "failed operation evaluated once");
  jyt_runtime_error_silence_pop(); jyt_runtime_clear_error();
}
static void finish(void) {
  check(vn_sds_born == vn_sds_dead, "all String backings retired");
  check(vn_big_born == vn_big_dead, "all BigInt objects retired");
  printf("value negation PASS SDS=%llu/%llu\n", vn_sds_born, vn_sds_dead);
}
__attribute__((constructor)) static void exercise(void) {
  atexit(finish); jyt_runtime_init();
  integer_case("0", "0"); integer_case("-7", "7"); integer_case("7", "-7");
  integer_case("-9223372036854775808", "9223372036854775808");
  integer_case("9223372036854775808", "-9223372036854775808");
  integer_case("-184467440737095516160000000000", "184467440737095516160000000000");
  float_case(0.0); float_case(-0.0); float_case(2.5); float_case(-2.5);
  JytValue bad = jyt_string("owned invalid unary operand remains alive across recovery");
  JytValue nil = jyt_nil(), boolean = jyt_bool(1), number = jyt_int(7);
  JytValue secret = jyt_secret_new_builtin(jyt_string("never render unary secret"));
  JytValue array = jyt_json_empty_array();
  for (int n = 0; n < 24; n++) {
    failure(&bad, 0, "expects two integers"); failure(&nil, 0, "expects two integers");
    failure(&boolean, 0, "expects two integers"); failure(&number, 1, "/ by zero");
    failure(&secret, 0, "expects two integers"); failure(&array, 0, "expects two integers");
  }
  check(jyt_sds_refs(jyt_string_value_data(&bad)) == 1, "invalid operand credit preserved");
  jyt_value_release(bad); jyt_value_release(secret); jyt_value_release(array);
  JytValue field = jyt_int(9), owner = jyt_string("compiler numeric view owner");
  JytValue borrow = hey_compiler_node_borrow_handle_create(jyt_value_clone(owner), &field);
  unsigned long long promotions = atomic_load_explicit(&jyt_alloc_stats.node_borrow_promotions, memory_order_relaxed);
  JytValue *result = VN_DIRECT(&borrow);
  check(result && result->kind == JYT_INT && result->as.int_value == -9, "numeric borrowed scalar view");
  jyt_llvm_release_value_ptr(result);
  check(atomic_load_explicit(&jyt_alloc_stats.node_borrow_promotions, memory_order_relaxed) == promotions,
        "no implicit compiler-borrow promotion");
  check(hey_compiler_node_borrow_peek(borrow).as.int_value == 9, "borrow remains usable");
  jyt_value_release(borrow); jyt_value_release(owner);
  unsigned long long made = jyt_alloc_shard_total(JYT_SHARD_BOXES_MADE);
  unsigned long long dead = jyt_alloc_shard_total(JYT_SHARD_BOXES_RETIRED);
  check(made == dead, "pre-main boxes balanced");
  fprintf(stderr, "NEGATE_PREMAIN_BOXES %llu %llu\n", made, dead);
}
