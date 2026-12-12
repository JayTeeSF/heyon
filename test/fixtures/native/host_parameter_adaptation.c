#include "jyt_runtime.h"
#include "parameter_symbols.h"
#include <stdio.h>
#include <string.h>
extern JytValue *HOST_ECHO(JytValue *);
extern JytValue *HOST_PAIR(JytValue *, JytValue *);
extern JytValue *HOST_GUARDED(JytValue *, JytValue *);
extern JytValue *HOST_CHOOSE(JytValue *, JytValue *);
extern JytValue *HOST_LOOP_CHOICE(JytValue *, JytValue *);
extern unsigned long long parameter_test_births(void), parameter_test_retirements(void);
static JytValue *given, *other;
static int64_t fail_second(void) {
  JytValue *result = HOST_PAIR(given, other);
  jyt_llvm_release_value_ptr(result);
  return 0;
}
static int64_t fail_body(void) {
  JytValue *result = HOST_GUARDED(given, other);
  jyt_llvm_release_value_ptr(result);
  return 0;
}
static int same(JytValue *value, const char *bytes, size_t size) {
  size_t length = 0;
  const char *actual = jyt_host_string_view(value, &length);
  return length == size && memcmp(actual, bytes, size) == 0;
}
int main(void) {
  jyt_runtime_init();
  const char long_text[] = "long borrowed incoming String with\0counted suffix and UTF8 \xc3\xa9";
  const char short_text[] = "s\0t";
  for (int i = 0; i < 1000; i++) {
    const char *bytes = (i & 1) ? long_text : short_text;
    size_t length = (i & 1) ? sizeof(long_text) - 1 : sizeof(short_text) - 1;
    JytValue *input = jyt_llvm_string_range_value(bytes, length), *result = HOST_ECHO(input);
    if (!same(input, bytes, length) || !same(result, bytes, length)) return 92;
    if (i & 2) {
#ifndef WITHDRAW_ADAPTER_RESULT_RELEASE
      jyt_llvm_release_value_ptr(result);
#else
      if (i == 3) { (void)result; }
      else jyt_llvm_release_value_ptr(result);
#endif
      if (!same(input, bytes, length)) return 93;
      jyt_llvm_release_value_ptr(input);
    } else {
      jyt_llvm_release_value_ptr(input);
      if (!same(result, bytes, length)) return 94;
#ifndef WITHDRAW_ADAPTER_RESULT_RELEASE
      jyt_llvm_release_value_ptr(result);
#else
      if (i == 1) { (void)result; }
      else jyt_llvm_release_value_ptr(result);
#endif
    }
  }
  given = jyt_llvm_string_range_value(long_text, sizeof(long_text) - 1);
  JytValue *joined = HOST_PAIR(given, given);
  size_t joined_length = 0;
  const char *joined_bytes = jyt_host_string_view(joined, &joined_length);
  size_t length = sizeof(long_text) - 1;
  if (joined_length != length * 2 || memcmp(joined_bytes, long_text, length) || memcmp(joined_bytes + length, long_text, length) || !same(given, long_text, length)) return 95;
  jyt_llvm_release_value_ptr(joined);
  for (int i = 0; i < 2; i++) {
    JytValue *flag_box = jyt_llvm_bool_value(i);
    JytValue *choice = HOST_CHOOSE(given, flag_box);
    jyt_llvm_release_value_ptr(flag_box);
    size_t choice_len = 0;
    const char *choice_bytes = jyt_host_string_view(choice, &choice_len);
    if (choice_len != length + (i ? 0 : 1) || memcmp(choice_bytes, long_text, length) || (i == 0 && choice_bytes[length] != '!')) return 101;
    jyt_llvm_release_value_ptr(choice);
    other = jyt_llvm_int_value(i);
    choice = HOST_LOOP_CHOICE(given, other);
    jyt_llvm_release_value_ptr(other);
    if (!same(choice, long_text, length)) return 102;
    jyt_llvm_release_value_ptr(choice);
    if (!same(given, long_text, length)) return 103;
  }
  jyt_runtime_error_silence_push();
  for (int i = 0; i < 300; i++) {
    other = jyt_llvm_bytes_value(given);
    if (jyt_runtime_run_entry(fail_second) != 70 || !strstr(jyt_runtime_last_error_message(), "cannot join")) return 96;
    jyt_llvm_release_value_ptr(other);
    if (!same(given, long_text, length)) return 97;
    other = jyt_llvm_int_value(0);
    if (jyt_runtime_run_entry(fail_body) != 70 || jyt_runtime_last_failure_kind() != JYT_FAILURE_ARITHMETIC || strcmp(jyt_runtime_last_error_message(), "arithmetic: / by zero")) return 98;
    jyt_llvm_release_value_ptr(other);
    if (!same(given, long_text, length)) return 99;
  }
  jyt_runtime_error_silence_pop();
  other = jyt_llvm_int_value(1);
  JytValue *guarded = HOST_GUARDED(given, other);
  jyt_llvm_release_value_ptr(given);
  jyt_llvm_release_value_ptr(other);
  if (!same(guarded, long_text, length)) return 100;
  jyt_llvm_release_value_ptr(guarded);
  jyt_runtime_shutdown();
  if (!parameter_test_births() || parameter_test_births() != parameter_test_retirements()) {
    fprintf(stderr, "parameter backing census unbalanced births=%llu retired=%llu\n", parameter_test_births(), parameter_test_retirements());
    return 91;
  }
  printf("parameter PASS backings=%llu retired=%llu live=0 conversion=300 arithmetic=300\n", parameter_test_births(), parameter_test_retirements());
  return 0;
}
