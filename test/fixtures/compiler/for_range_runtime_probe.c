#include "hey_runtime.h"
#include <limits.h>
#include <stdio.h>
#include <string.h>

static HeyValue decimal(const char *text) {
  HeyValue result = hey_nil();
  if (!hey_bigint_parse_decimal(text, strlen(text), &result)) return hey_nil();
  return result;
}

static int64_t probe(void) {
  HeyValue low = decimal("9223372036854775807");
  HeyValue high = decimal("9223372036854775810");
  HeyValue range = hey_range_until(low, high);
  hey_says(hey_json_len(hey_value_clone(range)));
  HeyValue *owned = hey_llvm_value_clone_ptr(&range);
  HeyValue *iterator = hey_llvm_for_begin_value(owned);
  while (hey_llvm_for_advance_i64(iterator)) {
    HeyValue *current = hey_llvm_for_current_value(iterator);
    hey_says(hey_value_clone(*current));
    hey_llvm_release_value_ptr(current);
  }
  hey_llvm_release_value_ptr(iterator);
  hey_llvm_release_value_ptr(owned);
  hey_value_release(range);
  HeyValue wide = hey_range_until(hey_int(LONG_MIN), hey_int(LONG_MAX));
  hey_says(hey_json_len(wide));
  return 0;
}

int main(void) {
  hey_runtime_init();
  int result = (int)hey_runtime_run_entry(probe);
  hey_runtime_shutdown();
  return result;
}
