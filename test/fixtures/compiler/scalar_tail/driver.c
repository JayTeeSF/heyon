/* Execute unmodified Hey-produced LLVM against the actual runtime. Only the
 * public release entry is interposed: disabling it is the lifetime falsifier,
 * never a production compiler option. The ordinary-control MIR falsifies the
 * bounded-stack requirement independently. */
#include "jyt_runtime.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>

extern int64_t scalar_tail_sum(JytValue *, int64_t, int64_t);
extern int64_t scalar_tail_bool(JytValue *, int64_t);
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
  JytValue *input = hey_llvm_json_parse_cstr(HEY_SDS_ARG("[7]"));
  const int64_t depth = 100000;
  int64_t total = scalar_tail_sum(input, depth, 0);
  if (total != 7 * depth) { fprintf(stderr, "wrong-scalar-result\n"); return 11; }
  if (scalar_tail_bool(input, depth) != 1) { fprintf(stderr, "wrong-bool-result\n"); return 12; }
  /* Borrow remains usable after every callee frame has been destroyed. */
  if (scalar_tail_sum(input, 1, 0) != 7) { fprintf(stderr, "caller-borrow-damaged\n"); return 13; }
  if (discharged < (unsigned long long)depth * 3) {
    fprintf(stderr, "frame-cleanup-missing discharged=%llu\n", discharged);
    return 14;
  }
  hey_test_real_release_value_ptr(input);
  jyt_runtime_shutdown();
  printf("scalar-tail-runtime=PASS depth=%lld discharged=%llu\n", (long long)depth, discharged);
  return 0;
}
