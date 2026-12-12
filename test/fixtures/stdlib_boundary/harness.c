#include "jyt_runtime.h"
#include <stdio.h>
#include <stdlib.h>
extern JytValue *hey_fn_Bench__run(JytValue *);
int main(int argc, char **argv) {
  long n = argc > 1 ? atol(argv[1]) : 1000;
  jyt_runtime_init();
  JytValue arg = jyt_int(n);
  JytValue *result = hey_fn_Bench__run(&arg);
  if (!result) { fprintf(stderr, "run failed\n"); return 1; }
  printf("%lld\n", (long long)jyt_llvm_value_to_i64(result));
  jyt_llvm_release_value_ptr(result);
  jyt_value_release(arg);
  jyt_runtime_shutdown();
  return 0;
}
