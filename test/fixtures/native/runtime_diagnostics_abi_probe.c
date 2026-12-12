#include "jyt_runtime.h"
#include <stdio.h>

static long string_count(void) {
  JytValue count = jyt_json_get_key(jyt_allocations_value(), "string_values");
  if (count.kind != JYT_INT) return -1;
  long result = count.as.int_value;
  jyt_value_release(count);
  return result;
}

int main(void) {
  jyt_runtime_init();
  JytValue seed = jyt_string("seed");
  jyt_value_release(seed);
  if (string_count() <= 0) return 1;
  JytValue *result = jyt_llvm_allocations_reset_value();
  if (!result || result->kind != JYT_NIL || string_count() != 0) return 2;
  jyt_llvm_release_value_ptr(result);
  jyt_runtime_shutdown();
  puts("runtime_diagnostics_reset=PASS owned_nil=yes counters_reset=yes");
  return 0;
}
