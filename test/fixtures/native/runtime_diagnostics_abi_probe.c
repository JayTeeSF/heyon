#include "hey_runtime.h"
#include <stdio.h>

static long string_count(void) {
  HeyValue count = hey_json_get_key(hey_allocations_value(), "string_values");
  if (count.kind != HEY_INT) return -1;
  long result = count.as.int_value;
  hey_value_release(count);
  return result;
}

int main(void) {
  hey_runtime_init();
  HeyValue seed = hey_string("seed");
  hey_value_release(seed);
  if (string_count() <= 0) return 1;
  HeyValue *result = hey_llvm_allocations_reset_value();
  if (!result || result->kind != HEY_NIL || string_count() != 0) return 2;
  hey_llvm_release_value_ptr(result);
  hey_runtime_shutdown();
  puts("runtime_diagnostics_reset=PASS owned_nil=yes counters_reset=yes");
  return 0;
}
