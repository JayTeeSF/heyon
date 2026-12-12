#include "jyt_runtime.h"
#include <limits.h>
#include <stdio.h>
#include <string.h>

static JytValue decimal(const char *text) {
  JytValue result = jyt_nil();
  if (!jyt_bigint_parse_decimal(text, strlen(text), &result)) return jyt_nil();
  return result;
}

static int64_t probe(void) {
  JytValue low = decimal("9223372036854775807");
  JytValue high = decimal("9223372036854775810");
  JytValue range = jyt_range_until(low, high);
  jyt_says(jyt_json_len(jyt_value_clone(range)));
  JytValue *owned = jyt_llvm_value_clone_ptr(&range);
  JytValue *iterator = jyt_llvm_for_begin_value(owned);
  while (jyt_llvm_for_advance_i64(iterator)) {
    JytValue *current = jyt_llvm_for_current_value(iterator);
    jyt_says(jyt_value_clone(*current));
    jyt_llvm_release_value_ptr(current);
  }
  jyt_llvm_release_value_ptr(iterator);
  jyt_llvm_release_value_ptr(owned);
  jyt_value_release(range);
  JytValue wide = jyt_range_until(jyt_int(LONG_MIN), jyt_int(LONG_MAX));
  jyt_says(jyt_json_len(wide));
  return 0;
}

int main(void) {
  jyt_runtime_init();
  int result = (int)jyt_runtime_run_entry(probe);
  jyt_runtime_shutdown();
  return result;
}
