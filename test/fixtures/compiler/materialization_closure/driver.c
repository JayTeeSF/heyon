#include "jyt_runtime.h"
#include <stdio.h>
extern JytValue *ROOT_FUNCTION(JytValue *);
int main(void) {
  jyt_runtime_init();
  for (long n = 0; n < 1000; ++n) {
    JytValue *input = jyt_llvm_int_value(n);
    JytValue *output = ROOT_FUNCTION(input);
    if (jyt_llvm_value_to_i64(output) != n) return 11;
    jyt_llvm_release_value_ptr(output);
    if (jyt_llvm_value_to_i64(input) != n) return 12;
    jyt_llvm_release_value_ptr(input);
  }
  jyt_runtime_shutdown();
  puts("materialization-closure-runtime=PASS");
  return 0;
}
