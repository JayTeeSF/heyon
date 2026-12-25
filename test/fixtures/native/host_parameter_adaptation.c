#include "hey_runtime.h"
#include "parameter_symbols.h"
#include <stdio.h>
#include <string.h>
extern HeyValue *HOST_ECHO(HeyValue *);
extern HeyValue *HOST_PAIR(HeyValue *, HeyValue *);
extern HeyValue *HOST_GUARDED(HeyValue *, HeyValue *);
extern HeyValue *HOST_CHOOSE(HeyValue *, HeyValue *);
extern HeyValue *HOST_LOOP_CHOICE(HeyValue *, HeyValue *);
extern unsigned long long parameter_test_births(void), parameter_test_retirements(void);
static HeyValue *given, *other;
static int64_t fail_second(void) {
  HeyValue *result = HOST_PAIR(given, other);
  hey_llvm_release_value_ptr(result);
  return 0;
}
static int64_t fail_body(void) {
  HeyValue *result = HOST_GUARDED(given, other);
  hey_llvm_release_value_ptr(result);
  return 0;
}
static int same(HeyValue *value, const char *bytes, size_t size) {
  size_t length = 0;
  const char *actual = hey_host_string_view(value, &length);
  return length == size && memcmp(actual, bytes, size) == 0;
}
int main(void) {
  hey_runtime_init();
  const char long_text[] = "long borrowed incoming String with\0counted suffix and UTF8 \xc3\xa9";
  const char short_text[] = "s\0t";
  for (int i = 0; i < 1000; i++) {
    const char *bytes = (i & 1) ? long_text : short_text;
    size_t length = (i & 1) ? sizeof(long_text) - 1 : sizeof(short_text) - 1;
    HeyValue *input = hey_llvm_string_range_value(bytes, length), *result = HOST_ECHO(input);
    if (!same(input, bytes, length) || !same(result, bytes, length)) return 92;
    if (i & 2) {
#ifndef WITHDRAW_ADAPTER_RESULT_RELEASE
      hey_llvm_release_value_ptr(result);
#else
      if (i == 3) { (void)result; }
      else hey_llvm_release_value_ptr(result);
#endif
      if (!same(input, bytes, length)) return 93;
      hey_llvm_release_value_ptr(input);
    } else {
      hey_llvm_release_value_ptr(input);
      if (!same(result, bytes, length)) return 94;
#ifndef WITHDRAW_ADAPTER_RESULT_RELEASE
      hey_llvm_release_value_ptr(result);
#else
      if (i == 1) { (void)result; }
      else hey_llvm_release_value_ptr(result);
#endif
    }
  }
  given = hey_llvm_string_range_value(long_text, sizeof(long_text) - 1);
  HeyValue *joined = HOST_PAIR(given, given);
  size_t joined_length = 0;
  const char *joined_bytes = hey_host_string_view(joined, &joined_length);
  size_t length = sizeof(long_text) - 1;
  if (joined_length != length * 2 || memcmp(joined_bytes, long_text, length) || memcmp(joined_bytes + length, long_text, length) || !same(given, long_text, length)) return 95;
  hey_llvm_release_value_ptr(joined);
  for (int i = 0; i < 2; i++) {
    HeyValue *flag_box = hey_llvm_bool_value(i);
    HeyValue *choice = HOST_CHOOSE(given, flag_box);
    hey_llvm_release_value_ptr(flag_box);
    size_t choice_len = 0;
    const char *choice_bytes = hey_host_string_view(choice, &choice_len);
    if (choice_len != length + (i ? 0 : 1) || memcmp(choice_bytes, long_text, length) || (i == 0 && choice_bytes[length] != '!')) return 101;
    hey_llvm_release_value_ptr(choice);
    other = hey_llvm_int_value(i);
    choice = HOST_LOOP_CHOICE(given, other);
    hey_llvm_release_value_ptr(other);
    if (!same(choice, long_text, length)) return 102;
    hey_llvm_release_value_ptr(choice);
    if (!same(given, long_text, length)) return 103;
  }
  hey_runtime_error_silence_push();
  for (int i = 0; i < 300; i++) {
    other = hey_llvm_bytes_value(given);
    if (hey_runtime_run_entry(fail_second) != 70 || !strstr(hey_runtime_last_error_message(), "cannot join")) return 96;
    hey_llvm_release_value_ptr(other);
    if (!same(given, long_text, length)) return 97;
    other = hey_llvm_int_value(0);
    if (hey_runtime_run_entry(fail_body) != 70 || hey_runtime_last_failure_kind() != HEY_FAILURE_ARITHMETIC || strcmp(hey_runtime_last_error_message(), "arithmetic: / by zero")) return 98;
    hey_llvm_release_value_ptr(other);
    if (!same(given, long_text, length)) return 99;
  }
  hey_runtime_error_silence_pop();
  other = hey_llvm_int_value(1);
  HeyValue *guarded = HOST_GUARDED(given, other);
  hey_llvm_release_value_ptr(given);
  hey_llvm_release_value_ptr(other);
  if (!same(guarded, long_text, length)) return 100;
  hey_llvm_release_value_ptr(guarded);
  hey_runtime_shutdown();
  if (!parameter_test_births() || parameter_test_births() != parameter_test_retirements()) {
    fprintf(stderr, "parameter backing census unbalanced births=%llu retired=%llu\n", parameter_test_births(), parameter_test_retirements());
    return 91;
  }
  printf("parameter PASS backings=%llu retired=%llu live=0 conversion=300 arithmetic=300\n", parameter_test_births(), parameter_test_retirements());
  return 0;
}
