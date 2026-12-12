#include "jyt_runtime.h"
#include <stdio.h>
#include <stdint.h>
extern JytValue *scalar_export_call(JytValue *, JytValue *);
extern JytValue *export_boolean(JytValue *);
int main(void) {
  jyt_runtime_init();
  JytValue *bytes = hey_llvm_from_hex_value(JYT_SDS("007fff"));
  long expected[] = {0, 127, 255};
  for (long n = 0; n < 1000; ++n) {
    JytValue *offset = jyt_llvm_int_value(n % 3);
    JytValue *result = scalar_export_call(bytes, offset);
    if ((uintptr_t)result < 4096 || jyt_llvm_value_to_i64(result) != expected[n % 3]) return 11;
    jyt_llvm_release_value_ptr(result);
    if (jyt_llvm_value_to_i64(offset) != n % 3 || jyt_llvm_byte_at_value_i64(bytes, 2) != 255) return 12;
    jyt_llvm_release_value_ptr(offset);
    JytValue *flag = jyt_llvm_bool_value(n % 2);
    JytValue *answer = export_boolean(flag);
    if ((uintptr_t)answer < 4096 || jyt_llvm_value_to_i64(answer) != n % 2) return 13;
    jyt_llvm_release_value_ptr(answer);
    if (jyt_llvm_value_to_i64(flag) != n % 2) return 14;
    jyt_llvm_release_value_ptr(flag);
  }
  jyt_llvm_release_value_ptr(bytes);
  jyt_runtime_shutdown();
  puts("export-parameter-runtime=PASS iterations=1000 caller-borrows=preserved");
  return 0;
}
