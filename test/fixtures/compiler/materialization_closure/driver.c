#include "hey_runtime.h"
#include <stdio.h>
extern HeyValue *ROOT_FUNCTION(HeyValue *);
int main(void) {
  hey_runtime_init();
  for (long n = 0; n < 1000; ++n) {
    HeyValue *input = hey_llvm_int_value(n);
    HeyValue *output = ROOT_FUNCTION(input);
    if (hey_llvm_value_to_i64(output) != n) return 11;
    hey_llvm_release_value_ptr(output);
    if (hey_llvm_value_to_i64(input) != n) return 12;
    hey_llvm_release_value_ptr(input);
  }
  hey_runtime_shutdown();
  puts("materialization-closure-runtime=PASS");
  return 0;
}
