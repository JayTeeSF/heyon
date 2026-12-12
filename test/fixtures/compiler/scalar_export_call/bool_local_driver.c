#include "jyt_runtime.h"
#include <stdint.h>
#include <stdio.h>

extern int64_t scalar_bool_caller(JytValue *);

int main(void) {
  jyt_runtime_init();
  JytValue *value = jyt_llvm_nil_value();
  int64_t actual = scalar_bool_caller(value);
  jyt_llvm_release_value_ptr(value);
  jyt_runtime_shutdown();
  if (actual != 1) {
    fprintf(stderr, "expected=1 got=%lld\n", (long long)actual);
    return 11;
  }
  puts("scalar-export-bool-local=PASS");
  return 0;
}
