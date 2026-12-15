#include "hey_runtime.h"
#include "sdk_host_symbols.h"
#include <stdio.h>
#include <string.h>
extern HeyValue *SDK_MANIFEST(void);
extern HeyValue *SDK_ACTION(HeyValue *);
static HeyValue *integer(const char *text) {
  HeyValue *string = hey_llvm_string_range_value(text, strlen(text));
  HeyValue *value = hey_llvm_text_parse_int_value(string);
  hey_llvm_release_value_ptr(string);
  return value;
}
int main(void) {
  hey_runtime_init();
  for (int i = 0; i < 300; ++i) {
    HeyValue *manifest = SDK_MANIFEST();
    size_t length = 0;
    const char *bytes = hey_host_string_view(manifest, &length);
    if (length != 13 || memcmp(bytes, "{\"title\":\"x\"}", 13)) return 91;
    hey_llvm_release_value_ptr(manifest);
    HeyValue *input = integer("18446744073709551617000");
    HeyValue *copy = integer("18446744073709551617000");
    HeyValue *result = SDK_ACTION(input);
    HeyValue *expected = integer("18446744073709551618000");
    if (!hey_value_equal_borrowed(*input, *copy)) return 92;
    hey_llvm_release_value_ptr(input);
    hey_llvm_release_value_ptr(copy);
    if (!hey_value_equal_borrowed(*result, *expected)) return 93;
#ifndef WITHDRAW_SDK_RESULT_RELEASE
    hey_llvm_release_value_ptr(result);
#endif
    hey_llvm_release_value_ptr(expected);
  }
  hey_runtime_shutdown();
  puts("SDK host query native PASS");
  return 0;
}
