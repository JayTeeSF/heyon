#include "hey_runtime.h"
#include <stdint.h>
#include <stdio.h>

extern int64_t scalar_bool_caller(HeyValue *);

int main(void) {
  hey_runtime_init();
  HeyValue *value = hey_llvm_nil_value();
  int64_t actual = scalar_bool_caller(value);
  hey_llvm_release_value_ptr(value);
  hey_runtime_shutdown();
  if (actual != 1) {
    fprintf(stderr, "expected=1 got=%lld\n", (long long)actual);
    return 11;
  }
  puts("scalar-export-bool-local=PASS");
  return 0;
}
