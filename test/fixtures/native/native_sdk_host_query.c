#include "jyt_runtime.h"
#include "sdk_host_symbols.h"
#include <stdio.h>
#include <string.h>
extern JytValue *SDK_MANIFEST(void);
extern JytValue *SDK_ACTION(JytValue *);
static JytValue *integer(const char *text) {
  JytValue *string = jyt_llvm_string_range_value(text, strlen(text));
  JytValue *value = jyt_llvm_text_parse_int_value(string);
  jyt_llvm_release_value_ptr(string);
  return value;
}
int main(void) {
  jyt_runtime_init();
  for (int i = 0; i < 300; ++i) {
    JytValue *manifest = SDK_MANIFEST();
    size_t length = 0;
    const char *bytes = jyt_host_string_view(manifest, &length);
    if (length != 13 || memcmp(bytes, "{\"title\":\"x\"}", 13)) return 91;
    jyt_llvm_release_value_ptr(manifest);
    JytValue *input = integer("18446744073709551617000");
    JytValue *copy = integer("18446744073709551617000");
    JytValue *result = SDK_ACTION(input);
    JytValue *expected = integer("18446744073709551618000");
    if (!jyt_value_equal_borrowed(*input, *copy)) return 92;
    jyt_llvm_release_value_ptr(input);
    jyt_llvm_release_value_ptr(copy);
    if (!jyt_value_equal_borrowed(*result, *expected)) return 93;
#ifndef WITHDRAW_SDK_RESULT_RELEASE
    jyt_llvm_release_value_ptr(result);
#endif
    jyt_llvm_release_value_ptr(expected);
  }
  jyt_runtime_shutdown();
  puts("SDK host query native PASS");
  return 0;
}
