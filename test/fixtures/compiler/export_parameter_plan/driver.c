#include "hey_runtime.h"
#include <stdio.h>
#include <stdint.h>
extern HeyValue *scalar_export_call(HeyValue *, HeyValue *);
extern HeyValue *export_boolean(HeyValue *);
int main(void) {
  hey_runtime_init();
  HeyValue *bytes = hey_llvm_from_hex_value(HEY_SDS("007fff"));
  long expected[] = {0, 127, 255};
  for (long n = 0; n < 1000; ++n) {
    HeyValue *offset = hey_llvm_int_value(n % 3);
    HeyValue *result = scalar_export_call(bytes, offset);
    if ((uintptr_t)result < 4096 || hey_llvm_value_to_i64(result) != expected[n % 3]) return 11;
    hey_llvm_release_value_ptr(result);
    if (hey_llvm_value_to_i64(offset) != n % 3 || hey_llvm_byte_at_value_i64(bytes, 2) != 255) return 12;
    hey_llvm_release_value_ptr(offset);
    HeyValue *flag = hey_llvm_bool_value(n % 2);
    HeyValue *answer = export_boolean(flag);
    if ((uintptr_t)answer < 4096 || hey_llvm_value_to_i64(answer) != n % 2) return 13;
    hey_llvm_release_value_ptr(answer);
    if (hey_llvm_value_to_i64(flag) != n % 2) return 14;
    hey_llvm_release_value_ptr(flag);
  }
  hey_llvm_release_value_ptr(bytes);
  hey_runtime_shutdown();
  puts("export-parameter-runtime=PASS iterations=1000 caller-borrows=preserved");
  return 0;
}
