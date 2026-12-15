#include "truthiness_runtime.c"
#include "truthiness_symbols.h"
extern int64_t CALL_IF(HeyValue *), CALL_NOT(HeyValue *), CALL_WHILE(HeyValue *), CALL_UNTIL(HeyValue *);
extern int64_t CALL_INT(HeyValue *), CALL_FLOAT(HeyValue *), CALL_STRING(HeyStr), CALL_BOOL(int64_t);
extern int64_t CALL_NIL(void), CALL_EFFECT(void), CALL_FAILURE(void);
static int failed;
static void expect(int ok, const char *label) {
  if (!ok) { fprintf(stderr, "truthiness: %s\n", label); failed = 1; }
}
static void check(HeyValue *value, int expected) {
  expect(CALL_IF(value) == expected, "if policy");
  expect(CALL_NOT(value) == !expected, "not policy");
  expect(CALL_WHILE(value) == expected, "while policy");
  expect(CALL_UNTIL(value) == expected, "until policy");
}
static void fault(void) {
  HeyFrameCleanup *before = hey_thread_errors.frames;
  unsigned long long live = truth_backings_created - truth_backings_retired;
  HeyRuntimeRecovery recovery; volatile int continued = 0;
  hey_runtime_error_silence_push(); hey_runtime_recovery_push(&recovery);
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery) == 0) { (void)CALL_FAILURE(); continued = 1; }
  hey_runtime_recovery_pop(&recovery, continued ? 0 : 1);
  expect(!continued && hey_thread_errors.count == 1, "fault must remain first and singular");
  expect(strstr(hey_runtime_last_error_message(), "arithmetic: / by zero") != NULL, "first failure diagnostic");
  expect(hey_thread_errors.frames == before, "fault left a frame");
  expect(truth_backings_created - truth_backings_retired == live, "fault leaked owned BigInt");
  hey_runtime_error_silence_pop(); hey_runtime_clear_error();
}
int main(void) {
  hey_runtime_init();
  HeyValue big = hey_nil();
  expect(hey_bigint_parse_decimal("9223372036854775808", 19, &big), "BigInt setup");
  HeyValue values[] = {hey_nil(), hey_bool(0), hey_bool(1), hey_int(0), hey_int(-7), big, hey_float(0.0), hey_float(-0.0), hey_float(1.5), hey_string(""), hey_string("long original String with borrowed ownership credit"), hey_string_from_range("a\0b", 3), hey_bytes_from_parts((const unsigned char *)"", 0), hey_secret_new_builtin(hey_string("secret"))};
  expect(CALL_EFFECT() == 1, "zero-producing effect did not run once");
  fault();
  for (unsigned round = 0; round < 40; round++) {
    for (size_t i = 0; i < sizeof values / sizeof values[0]; i++) {
      size_t refs = values[i].kind == HEY_STRING && hey_str_class(&values[i].as.str) == HEY_STR_OWNED ? hey_sds_refs(hey_str_data(&values[i].as.str)) : 0;
      check(&values[i], i > 1);
      if (refs) expect(hey_sds_refs(hey_str_data(&values[i].as.str)) == refs, "borrowed String credit changed");
      HeyValue borrowed = hey_compiler_node_borrow_handle_create(hey_nil(), &values[i]);
      check(&borrowed, i > 1);
      expect(hey_compiler_node_borrow_handle_value(&borrowed) == &values[i], "borrow handle consumed");
      hey_value_release(borrowed);
    }
    expect(CALL_INT(&values[3]) == 1 && CALL_INT(&values[5]) == 1, "zero and BigInt are truthy");
    expect(CALL_FLOAT(&values[6]) == 0 && CALL_FLOAT(&values[7]) == 0, "Float zeros are truthy");
    expect(CALL_STRING(values[9].as.str) == 1 && CALL_BOOL(0) == 1 && CALL_NIL() == 0, "typed scalar/Nil policy");
    expect(hey_thread_errors.count == 0, "Secret truthiness must not raise equality error");
  }
  expect(hey_llvm_truthy_i64(NULL) == 0, "null C transport changed");
  for (size_t i = 0; i < sizeof values / sizeof values[0]; i++) hey_value_release(values[i]);
  hey_runtime_shutdown();
  expect(truth_backings_created > 0 && truth_backings_created == truth_backings_retired, "BigInt backing imbalance");
  printf("truthiness %s backings=%llu retired=%llu live=%llu\n", failed ? "FAIL" : "PASS", truth_backings_created, truth_backings_retired, truth_backings_created - truth_backings_retired);
  return failed ? 91 : 0;
}
