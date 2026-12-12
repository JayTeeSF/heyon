#include "truthiness_runtime.c"
#include "truthiness_symbols.h"
extern int64_t CALL_IF(JytValue *), CALL_NOT(JytValue *), CALL_WHILE(JytValue *), CALL_UNTIL(JytValue *);
extern int64_t CALL_INT(JytValue *), CALL_FLOAT(JytValue *), CALL_STRING(JytStr), CALL_BOOL(int64_t);
extern int64_t CALL_NIL(void), CALL_EFFECT(void), CALL_FAILURE(void);
static int failed;
static void expect(int ok, const char *label) {
  if (!ok) { fprintf(stderr, "truthiness: %s\n", label); failed = 1; }
}
static void check(JytValue *value, int expected) {
  expect(CALL_IF(value) == expected, "if policy");
  expect(CALL_NOT(value) == !expected, "not policy");
  expect(CALL_WHILE(value) == expected, "while policy");
  expect(CALL_UNTIL(value) == expected, "until policy");
}
static void fault(void) {
  JytFrameCleanup *before = jyt_thread_errors.frames;
  unsigned long long live = truth_backings_created - truth_backings_retired;
  JytRuntimeRecovery recovery; volatile int continued = 0;
  jyt_runtime_error_silence_push(); jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) == 0) { (void)CALL_FAILURE(); continued = 1; }
  jyt_runtime_recovery_pop(&recovery, continued ? 0 : 1);
  expect(!continued && jyt_thread_errors.count == 1, "fault must remain first and singular");
  expect(strstr(jyt_runtime_last_error_message(), "arithmetic: / by zero") != NULL, "first failure diagnostic");
  expect(jyt_thread_errors.frames == before, "fault left a frame");
  expect(truth_backings_created - truth_backings_retired == live, "fault leaked owned BigInt");
  jyt_runtime_error_silence_pop(); jyt_runtime_clear_error();
}
int main(void) {
  jyt_runtime_init();
  JytValue big = jyt_nil();
  expect(jyt_bigint_parse_decimal("9223372036854775808", 19, &big), "BigInt setup");
  JytValue values[] = {jyt_nil(), jyt_bool(0), jyt_bool(1), jyt_int(0), jyt_int(-7), big, jyt_float(0.0), jyt_float(-0.0), jyt_float(1.5), jyt_string(""), jyt_string("long original String with borrowed ownership credit"), jyt_string_from_range("a\0b", 3), jyt_bytes_from_parts((const unsigned char *)"", 0), jyt_secret_new_builtin(jyt_string("secret"))};
  expect(CALL_EFFECT() == 1, "zero-producing effect did not run once");
  fault();
  for (unsigned round = 0; round < 40; round++) {
    for (size_t i = 0; i < sizeof values / sizeof values[0]; i++) {
      size_t refs = values[i].kind == JYT_STRING && jyt_str_class(&values[i].as.str) == JYT_STR_OWNED ? jyt_sds_refs(jyt_str_data(&values[i].as.str)) : 0;
      check(&values[i], i > 1);
      if (refs) expect(jyt_sds_refs(jyt_str_data(&values[i].as.str)) == refs, "borrowed String credit changed");
      JytValue borrowed = hey_compiler_node_borrow_handle_create(jyt_nil(), &values[i]);
      check(&borrowed, i > 1);
      expect(hey_compiler_node_borrow_handle_value(&borrowed) == &values[i], "borrow handle consumed");
      jyt_value_release(borrowed);
    }
    expect(CALL_INT(&values[3]) == 1 && CALL_INT(&values[5]) == 1, "zero and BigInt are truthy");
    expect(CALL_FLOAT(&values[6]) == 0 && CALL_FLOAT(&values[7]) == 0, "Float zeros are truthy");
    expect(CALL_STRING(values[9].as.str) == 1 && CALL_BOOL(0) == 1 && CALL_NIL() == 0, "typed scalar/Nil policy");
    expect(jyt_thread_errors.count == 0, "Secret truthiness must not raise equality error");
  }
  expect(jyt_llvm_truthy_i64(NULL) == 0, "null C transport changed");
  for (size_t i = 0; i < sizeof values / sizeof values[0]; i++) jyt_value_release(values[i]);
  jyt_runtime_shutdown();
  expect(truth_backings_created > 0 && truth_backings_created == truth_backings_retired, "BigInt backing imbalance");
  printf("truthiness %s backings=%llu retired=%llu live=%llu\n", failed ? "FAIL" : "PASS", truth_backings_created, truth_backings_retired, truth_backings_created - truth_backings_retired);
  return failed ? 91 : 0;
}
