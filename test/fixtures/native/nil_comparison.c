#include "nil_comparison_runtime.c"
#include "nil_comparison_symbols.h"
extern int64_t CALL_EQUAL_RIGHT(JytValue *), CALL_EQUAL_LEFT(JytValue *);
extern int64_t CALL_NOT_EQUAL_RIGHT(JytValue *), CALL_NOT_EQUAL_LEFT(JytValue *);
extern int64_t CALL_PAIR(void), CALL_PAIR_NOT(void), CALL_OWNED(JytValue *);
extern int64_t CALL_EFFECT_COMPARE(JytValue *), CALL_EFFECT_FAILURE(void);
extern int64_t CALL_INT(JytValue *), CALL_FLOAT(JytValue *), CALL_BOOL(int64_t), CALL_STRING(JytStr);
static int failed;
static void expect(int ok, const char *label) {
  if (!ok) { fprintf(stderr, "Nil: %s\n", label); failed = 1; }
}
static void check(JytValue *value, int expected) {
  expect(CALL_EQUAL_RIGHT(value) == expected, "right equality");
  expect(CALL_EQUAL_LEFT(value) == expected, "left equality");
  expect(CALL_NOT_EQUAL_RIGHT(value) == !expected, "right inequality");
  expect(CALL_NOT_EQUAL_LEFT(value) == !expected, "left inequality");
}
static void fault(JytValue *value, int arithmetic) {
  JytFrameCleanup *before = jyt_thread_errors.frames;
  unsigned long long live = nil_backings_created - nil_backings_retired;
  JytRuntimeRecovery recovery; volatile int continued = 0;
  jyt_runtime_error_silence_push(); jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) == 0) { if (arithmetic) (void)CALL_EFFECT_FAILURE(); else (void)CALL_OWNED(value); continued = 1; }
  jyt_runtime_recovery_pop(&recovery, continued ? 0 : 1);
  expect(!continued && jyt_thread_errors.count == 1, "Secret equality did not fail exactly once");
  expect(strstr(jyt_runtime_last_error_message(), arithmetic ? "arithmetic: / by zero" : "a Secret compares only with another Secret") != NULL, "first failure diagnostic");
  expect(jyt_thread_errors.frames == before, "Secret failure left a frame");
  expect(nil_backings_created - nil_backings_retired == live, "Secret failure leaked owned BigInt");
  jyt_runtime_error_silence_pop(); jyt_runtime_clear_error();
}
int main(void) {
  jyt_runtime_init();
  JytValue big = jyt_nil();
  expect(jyt_bigint_parse_decimal("9223372036854775808", 19, &big), "BigInt setup");
  JytValue values[] = {jyt_nil(), jyt_int(0), jyt_int(7), big, jyt_float(0.0), jyt_bool(0), jyt_bool(1), jyt_string(""), jyt_string("nil"), jyt_string("a string longer than inline storage for borrowed credit"), jyt_string_from_range("a\0b", 3), jyt_bytes_from_parts((const unsigned char *)"a\0b", 3)};
  expect(CALL_EFFECT_COMPARE(&values[0]) == 1, "effectful Nil result");
  fault(NULL, 1);
  for (unsigned round = 0; round < 40; round++) {
    for (size_t i = 0; i < sizeof values / sizeof values[0]; i++) {
      size_t refs = values[i].kind == JYT_STRING && jyt_str_class(&values[i].as.str) == JYT_STR_OWNED ? jyt_sds_refs(jyt_str_data(&values[i].as.str)) : 0;
      check(&values[i], i == 0);
      expect(jyt_value_equal_borrowed(values[i], values[i]), "comparison consumed original");
      if (refs) expect(jyt_sds_refs(jyt_str_data(&values[i].as.str)) == refs, "comparison changed borrowed String credit");
      JytValue borrowed = hey_compiler_node_borrow_handle_create(jyt_nil(), &values[i]);
      check(&borrowed, i == 0);
      expect(hey_compiler_node_borrow_handle_value(&borrowed) == &values[i], "comparison consumed borrow handle");
      jyt_value_release(borrowed);
    }
    expect(CALL_PAIR() == 1 && CALL_PAIR_NOT() == 0, "literal Nil polarity");
    expect(CALL_INT(&values[1]) == 0 && CALL_FLOAT(&values[4]) == 0 && CALL_BOOL(0) == 0 && CALL_STRING(values[7].as.str) == 0, "zero or empty coerced to Nil");
  }
  expect(jyt_llvm_value_is_nil_i64(NULL) == 0, "null C transport changed");
  JytValue secret = jyt_secret_new_builtin(jyt_string("secret"));
  fault(&secret, 0); jyt_value_release(secret);
  for (size_t i = 0; i < sizeof values / sizeof values[0]; i++) jyt_value_release(values[i]);
  jyt_runtime_shutdown();
  expect(nil_backings_created > 0 && nil_backings_created == nil_backings_retired, "BigInt backing imbalance");
  printf("Nil %s backings=%llu retired=%llu live=%llu\n", failed ? "FAIL" : "PASS", nil_backings_created, nil_backings_retired, nil_backings_created - nil_backings_retired);
  return failed ? 91 : 0;
}
