/* Execute the MIR-produced f64 tail call against the real runtime. The release
 * wrapper is only a cleanup falsifier; no compiler/runtime option is changed. */
#include "jyt_runtime.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>

extern double scalar_tail_sqrt(double, double, int64_t);
extern void hey_test_real_release_value_ptr(JytValue *);
static unsigned long long discharged;
static int drop_release;

void jyt_llvm_release_value_ptr(JytValue *value) {
  if (drop_release) return;
  if (value) discharged++;
  hey_test_real_release_value_ptr(value);
}

int main(void) {
  struct rlimit stack;
  if (getrlimit(RLIMIT_STACK, &stack)) return 20;
  if (stack.rlim_cur > 512 * 1024) stack.rlim_cur = 512 * 1024;
  if (setrlimit(RLIMIT_STACK, &stack)) return 21;
  drop_release = getenv("HEY_TEST_DROP_RELEASE") != NULL;
  jyt_runtime_init();
  const char *depth_text = getenv("HEY_TEST_DEPTH");
  const int64_t depth = depth_text ? strtoll(depth_text, NULL, 10) : 100000;
  double result = scalar_tail_sqrt(2.0, 1.0, depth);
  if (fabs(result - sqrt(2.0)) > 1e-12) {
    fprintf(stderr, "wrong-f64-result %.17g\n", result);
    return 11;
  }
  if (discharged < (unsigned long long)depth) {
    fprintf(stderr, "frame-cleanup-missing discharged=%llu\n", discharged);
    return 12;
  }
  jyt_runtime_shutdown();
  printf("scalar-tail-f64-runtime=PASS depth=%lld discharged=%llu result=%.12f\n",
         (long long)depth, discharged, result);
  return 0;
}
