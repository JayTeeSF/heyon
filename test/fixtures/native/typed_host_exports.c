#include "jyt_runtime.h"
#include "host_symbols.h"
#include <stdio.h>
#include <string.h>
extern JytValue *HOST_MANIFEST(void);
extern JytValue *HOST_CODE(JytValue *);
extern JytValue *HOST_ECHO(JytValue *);
extern unsigned long long host_test_births(void), host_test_retirements(void);
static int same_box(JytValue *value, const char *bytes, size_t size) {
  size_t length = 0;
  const char *actual = jyt_host_string_view(value, &length);
  return length == size && memcmp(actual, bytes, size) == 0;
}
static JytValue *integer(const char *text) {
  JytValue *string = jyt_llvm_string_range_value(text, strlen(text));
  JytValue *result = jyt_llvm_text_parse_int_value(string);
  jyt_llvm_release_value_ptr(string);
  return result;
}
int main(void) {
  jyt_runtime_init();
  JytValue *manifest = HOST_MANIFEST();
  size_t length = 0;
  const char *bytes = jyt_host_string_view(manifest, &length);
  if (length != 13 || memcmp(bytes, "{\"title\":\"x\"}", 13) != 0) return 92;
  jyt_llvm_release_value_ptr(manifest);
  const char long_text[] = "long borrowed host String with\0counted suffix and UTF8 \xc3\xa9";
  const char short_text[] = "s\0t";
  for (int i = 0; i < 1000; i++) {
    const char *input = (i & 1) ? long_text : short_text;
    size_t size = (i & 1) ? sizeof(long_text) - 1 : sizeof(short_text) - 1;
    JytValue *original = jyt_llvm_string_range_value(input, size);
    JytValue *result = HOST_ECHO(original);
    if (!same_box(original, input, size) || !same_box(result, input, size)) return 93;
    if (i & 2) {
#ifndef WITHDRAW_HOST_RESULT_RELEASE
      jyt_llvm_release_value_ptr(result);
#else
      if (i == 2) { /* leak one counted long_text result backing intentionally */ (void)result; }
      else jyt_llvm_release_value_ptr(result);
#endif
      if (!same_box(original, input, size)) return 94;
      jyt_llvm_release_value_ptr(original);
    } else {
      jyt_llvm_release_value_ptr(original);
      if (!same_box(result, input, size)) return 95;
#ifndef WITHDRAW_HOST_RESULT_RELEASE
      jyt_llvm_release_value_ptr(result);
#else
      if (i == 1) { /* leak one counted long_text result backing intentionally */ (void)result; }
      else jyt_llvm_release_value_ptr(result);
#endif
    }
  }
  const char *inputs[] = {"9007199254740993", "18446744073709551617000"};
  const char *expected[] = {"9007199254741993", "18446744073709551618000"};
  for (int i = 0; i < 2; i++) {
    JytValue *input = integer(inputs[i]), *copy = integer(inputs[i]);
    JytValue *result = HOST_CODE(input), *answer = integer(expected[i]);
    if (!jyt_value_equal_borrowed(*input, *copy) || !jyt_value_equal_borrowed(*result, *answer)) return 96;
    jyt_llvm_release_value_ptr(input); jyt_llvm_release_value_ptr(copy);
    if (!jyt_value_equal_borrowed(*result, *answer)) return 97;
    jyt_llvm_release_value_ptr(result); jyt_llvm_release_value_ptr(answer);
  }
  jyt_runtime_shutdown();
  if (!host_test_births() || host_test_births() != host_test_retirements()) {
    fprintf(stderr, "host backing census not balanced births=%llu retired=%llu\n", host_test_births(), host_test_retirements());
    return 91;
  }
  printf("host PASS backings=%llu retired=%llu live=0\n", host_test_births(), host_test_retirements());
  return 0;
}
