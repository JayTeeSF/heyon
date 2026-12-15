#include "hey_runtime.h"
#include "host_symbols.h"
#include <stdio.h>
#include <string.h>
extern HeyValue *HOST_MANIFEST(void);
extern HeyValue *HOST_CODE(HeyValue *);
extern HeyValue *HOST_ECHO(HeyValue *);
extern unsigned long long host_test_births(void), host_test_retirements(void);
static int same_box(HeyValue *value, const char *bytes, size_t size) {
  size_t length = 0;
  const char *actual = hey_host_string_view(value, &length);
  return length == size && memcmp(actual, bytes, size) == 0;
}
static HeyValue *integer(const char *text) {
  HeyValue *string = hey_llvm_string_range_value(text, strlen(text));
  HeyValue *result = hey_llvm_text_parse_int_value(string);
  hey_llvm_release_value_ptr(string);
  return result;
}
int main(void) {
  hey_runtime_init();
  HeyValue *manifest = HOST_MANIFEST();
  size_t length = 0;
  const char *bytes = hey_host_string_view(manifest, &length);
  if (length != 13 || memcmp(bytes, "{\"title\":\"x\"}", 13) != 0) return 92;
  hey_llvm_release_value_ptr(manifest);
  const char long_text[] = "long borrowed host String with\0counted suffix and UTF8 \xc3\xa9";
  const char short_text[] = "s\0t";
  for (int i = 0; i < 1000; i++) {
    const char *input = (i & 1) ? long_text : short_text;
    size_t size = (i & 1) ? sizeof(long_text) - 1 : sizeof(short_text) - 1;
    HeyValue *original = hey_llvm_string_range_value(input, size);
    HeyValue *result = HOST_ECHO(original);
    if (!same_box(original, input, size) || !same_box(result, input, size)) return 93;
    if (i & 2) {
#ifndef WITHDRAW_HOST_RESULT_RELEASE
      hey_llvm_release_value_ptr(result);
#else
      if (i == 2) { /* leak one counted long_text result backing intentionally */ (void)result; }
      else hey_llvm_release_value_ptr(result);
#endif
      if (!same_box(original, input, size)) return 94;
      hey_llvm_release_value_ptr(original);
    } else {
      hey_llvm_release_value_ptr(original);
      if (!same_box(result, input, size)) return 95;
#ifndef WITHDRAW_HOST_RESULT_RELEASE
      hey_llvm_release_value_ptr(result);
#else
      if (i == 1) { /* leak one counted long_text result backing intentionally */ (void)result; }
      else hey_llvm_release_value_ptr(result);
#endif
    }
  }
  const char *inputs[] = {"9007199254740993", "18446744073709551617000"};
  const char *expected[] = {"9007199254741993", "18446744073709551618000"};
  for (int i = 0; i < 2; i++) {
    HeyValue *input = integer(inputs[i]), *copy = integer(inputs[i]);
    HeyValue *result = HOST_CODE(input), *answer = integer(expected[i]);
    if (!hey_value_equal_borrowed(*input, *copy) || !hey_value_equal_borrowed(*result, *answer)) return 96;
    hey_llvm_release_value_ptr(input); hey_llvm_release_value_ptr(copy);
    if (!hey_value_equal_borrowed(*result, *answer)) return 97;
    hey_llvm_release_value_ptr(result); hey_llvm_release_value_ptr(answer);
  }
  hey_runtime_shutdown();
  if (!host_test_births() || host_test_births() != host_test_retirements()) {
    fprintf(stderr, "host backing census not balanced births=%llu retired=%llu\n", host_test_births(), host_test_retirements());
    return 91;
  }
  printf("host PASS backings=%llu retired=%llu live=0\n", host_test_births(), host_test_retirements());
  return 0;
}
