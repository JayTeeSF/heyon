#include "jyt_runtime.h"
#include <stdint.h>
#include <stdio.h>
#if RESULT_BOXED
#define RESULT_TYPE JytValue *
#else
#define RESULT_TYPE int64_t
#endif
#if OFFSET_I64
#define OFFSET_TYPE int64_t
#else
#define OFFSET_TYPE JytValue *
#endif
extern RESULT_TYPE scalar_export_call(JytValue *, OFFSET_TYPE);
int main(void) {
  jyt_runtime_init();
  JytValue *input = hey_llvm_from_hex_value(JYT_SDS("007fff"));
  long samples[] = {0, 127, 255};
  for (int n = 0; n < 1000; ++n) {
    long index = n % 3;
#if OFFSET_I64
    OFFSET_TYPE offset = index;
#else
    OFFSET_TYPE offset = jyt_llvm_int_value(index);
#endif
    RESULT_TYPE result = scalar_export_call(input, offset);
#if RESULT_BOXED
    long actual = jyt_llvm_value_to_i64(result);
    jyt_llvm_release_value_ptr(result);
#else
    long actual = result;
#endif
#if !OFFSET_I64
    jyt_llvm_release_value_ptr(offset);
#endif
    long expected = COMPOUND ? samples[index] * 256 + 127 : samples[index];
    if (actual != expected) { fprintf(stderr, "expected=%ld got=%ld\n", expected, actual); return 11; }
    if (jyt_llvm_byte_at_value_i64(input, 2) != 255) return 12;
  }
  jyt_llvm_release_value_ptr(input);
  jyt_runtime_shutdown();
  puts("scalar-export-runtime=PASS iterations=1000");
  return 0;
}
