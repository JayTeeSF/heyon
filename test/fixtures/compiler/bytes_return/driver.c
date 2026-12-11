#include "hey_runtime.h"
#include <stdio.h>
extern HeyValue *bytes_roundtrip(HeyValue *);
int main(void) {
  hey_runtime_init();
  HeyValue *input = hey_llvm_from_hex_value(HEY_SDS("007fff"));
  for (int i = 0; i < 10000; ++i) {
    HeyValue *output = bytes_roundtrip(input);
    if (hey_llvm_byte_at_value_i64(output, 0) != 0 ||
        hey_llvm_byte_at_value_i64(output, 1) != 127 ||
        hey_llvm_byte_at_value_i64(output, 2) != 255) return 11;
    hey_llvm_release_value_ptr(output);
    if (hey_llvm_byte_at_value_i64(input, 2) != 255) return 12;
  }
  hey_llvm_release_value_ptr(input);
  hey_runtime_shutdown();
  puts("bytes-return-runtime=PASS iterations=10000 bytes=007fff caller-borrow=preserved");
  return 0;
}
