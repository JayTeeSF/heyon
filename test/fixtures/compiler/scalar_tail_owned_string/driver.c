#include "hey_runtime.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int64_t owned_string_tail(const char *pattern, int64_t remaining);
extern void hey_test_real_release_string_ptr(char *text);

static uint64_t release_calls;

/* The gate compiles the runtime's implementation under the `hey_test_real_`
 * name. Generated code still calls this wrapper, making cleanup observable
 * without editing the LLVM under test. */
void hey_llvm_release_string_ptr(char *text) {
  if (getenv("HEY_TEST_DROP_STRING_RELEASE")) return;
  release_calls++;
  hey_test_real_release_string_ptr(text);
}

int main(void) {
  const int64_t depth = 200000;
  hey_runtime_init();
  /* A raw String parameter is an SDS String; the caller keeps ownership of it. */
  char *borrowed = hey_sds_new("x", 1);
  int64_t result = owned_string_tail(borrowed, depth);
  uint64_t expected_releases = (uint64_t)depth * 2u + 2u;
  if (result != 7 || strcmp(borrowed, "x") != 0) {
    fprintf(stderr, "owned-string-tail-result-or-borrow-corrupted\n");
    return 2;
  }
  if (release_calls != expected_releases) {
    fprintf(stderr, "owned-string-tail-cleanup-missing got=%llu expected=%llu\n",
            (unsigned long long)release_calls,
            (unsigned long long)expected_releases);
    return 3;
  }
  hey_test_real_release_string_ptr(borrowed);
  hey_runtime_shutdown();
  printf("owned_string_tail=7 iterations=%lld releases=%llu\n",
         (long long)depth, (unsigned long long)release_calls);
  return 0;
}
