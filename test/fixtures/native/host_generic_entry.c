/* A host calling generic (Value) exports with boxed arguments; every line it prints is compared with the
   interpreter running the same calls. Failing calls run as their own unit of work and print the failure. */
#include "hey_runtime.h"
#include "generic_symbols.h"
#include <stdio.h>
#include <string.h>
extern HeyValue *HOST_COMBINE(HeyValue *, HeyValue *);
extern HeyValue *HOST_DESCRIBE(HeyValue *);
extern HeyValue *HOST_COUNT(HeyValue *, HeyValue *);
static HeyValue *first, *second;
static void show(HeyValue *result) { hey_llvm_says_value(result); hey_llvm_release_value_ptr(result); }
static HeyValue *text(const char *bytes) { return hey_llvm_string_range_value(bytes, strlen(bytes)); }
static int64_t combine_unit(void) { show(HOST_COMBINE(first, second)); return 0; }
static int64_t count_unit(void) { show(HOST_COUNT(first, second)); return 0; }
static void failing(int64_t (*unit)(void), HeyValue *a, HeyValue *b) {
  first = a; second = b;
  if (hey_runtime_run_entry(unit) != 70) { printf("no failure\n"); return; }
  printf("hey error: %s\n", hey_runtime_last_error_message());
  hey_runtime_clear_error();
}
int main(void) {
  hey_runtime_init();
  HeyValue *left = text("left "), *right = text("right"), *forty = hey_llvm_int_value(40), *two = hey_llvm_int_value(2);
  HeyValue *tv = text("tv"), *phone = text("phone"), *nil = hey_llvm_nil_value();
  HeyValue *items = hey_llvm_json_array_literal_seed_value(2);
  items = hey_llvm_json_push_value(items, left); items = hey_llvm_json_push_value(items, forty);
  show(HOST_COMBINE(left, right));
  show(HOST_COMBINE(forty, two));
  show(HOST_COMBINE(left, forty));
  show(HOST_DESCRIBE(tv));
  show(HOST_DESCRIBE(phone));
  show(HOST_DESCRIBE(forty));
  show(HOST_COUNT(items, two));
  show(HOST_COUNT(right, two));
  hey_runtime_error_silence_push();
  failing(combine_unit, nil, two);
  failing(count_unit, forty, two);
  hey_runtime_error_silence_pop();
  /* The arguments are still the host's own after every call, failing ones included. */
  size_t length = 0; const char *bytes = hey_host_string_view(left, &length);
  if (length != 5 || memcmp(bytes, "left ", 5)) return 90;
  HeyValue *owned[] = {left, right, forty, two, tv, phone, nil, items};
  for (size_t i = 0; i < sizeof(owned) / sizeof(owned[0]); i++) hey_llvm_release_value_ptr(owned[i]);
  return 0;
}
