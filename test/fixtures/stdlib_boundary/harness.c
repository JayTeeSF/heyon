#include "hey_runtime.h"
#include <stdio.h>
#include <stdlib.h>
extern HeyValue *hey_fn_Bench__run(HeyValue *);
int main(int argc, char **argv) {
  long n = argc > 1 ? atol(argv[1]) : 1000;
  hey_runtime_init();
  HeyValue arg = hey_int(n);
  HeyValue *result = hey_fn_Bench__run(&arg);
  if (!result) { fprintf(stderr, "run failed\n"); return 1; }
  printf("%lld\n", (long long)hey_llvm_value_to_i64(result));
  hey_llvm_release_value_ptr(result);
  hey_value_release(arg);
  hey_runtime_shutdown();
  return 0;
}
