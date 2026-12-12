#include "jyt_runtime.h"
#include <stdio.h>
extern JytValue *bytes_roundtrip(JytValue *);
int main(void) {
  jyt_runtime_init();
  JytValue *input = hey_llvm_from_hex_value(JYT_SDS("007fff"));
  for (int i = 0; i < 10000; ++i) {
    JytValue *output = bytes_roundtrip(input);
    if (jyt_llvm_byte_at_value_i64(output, 0) != 0 ||
        jyt_llvm_byte_at_value_i64(output, 1) != 127 ||
        jyt_llvm_byte_at_value_i64(output, 2) != 255) return 11;
    jyt_llvm_release_value_ptr(output);
    if (jyt_llvm_byte_at_value_i64(input, 2) != 255) return 12;
  }
  jyt_llvm_release_value_ptr(input);
  jyt_runtime_shutdown();
  puts("bytes-return-runtime=PASS iterations=10000 bytes=007fff caller-borrow=preserved");
  return 0;
}
