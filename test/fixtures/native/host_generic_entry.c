/* A host calling generic (Value) exports with boxed arguments; every line it prints is compared with the
   interpreter running the same calls. Failing calls run as their own unit of work and print the failure. */
#include "jyt_runtime.h"
#include "generic_symbols.h"
#include <stdio.h>
#include <string.h>
extern JytValue *HOST_COMBINE(JytValue *, JytValue *);
extern JytValue *HOST_DESCRIBE(JytValue *);
extern JytValue *HOST_COUNT(JytValue *, JytValue *);
static JytValue *first, *second;
static void show(JytValue *result) { jyt_llvm_says_value(result); jyt_llvm_release_value_ptr(result); }
static JytValue *text(const char *bytes) { return jyt_llvm_string_range_value(bytes, strlen(bytes)); }
static int64_t combine_unit(void) { show(HOST_COMBINE(first, second)); return 0; }
static int64_t count_unit(void) { show(HOST_COUNT(first, second)); return 0; }
static void failing(int64_t (*unit)(void), JytValue *a, JytValue *b) {
  first = a; second = b;
  if (jyt_runtime_run_entry(unit) != 70) { printf("no failure\n"); return; }
  printf("hey error: %s\n", jyt_runtime_last_error_message());
  jyt_runtime_clear_error();
}
int main(void) {
  jyt_runtime_init();
  JytValue *left = text("left "), *right = text("right"), *forty = jyt_llvm_int_value(40), *two = jyt_llvm_int_value(2);
  JytValue *tv = text("tv"), *phone = text("phone"), *nil = jyt_llvm_nil_value();
  JytValue *items = jyt_llvm_json_array_literal_seed_value(2);
  items = jyt_llvm_json_push_value(items, left); items = jyt_llvm_json_push_value(items, forty);
  show(HOST_COMBINE(left, right));
  show(HOST_COMBINE(forty, two));
  show(HOST_COMBINE(left, forty));
  show(HOST_DESCRIBE(tv));
  show(HOST_DESCRIBE(phone));
  show(HOST_DESCRIBE(forty));
  show(HOST_COUNT(items, two));
  show(HOST_COUNT(right, two));
  jyt_runtime_error_silence_push();
  failing(combine_unit, nil, two);
  failing(count_unit, forty, two);
  jyt_runtime_error_silence_pop();
  /* The arguments are still the host's own after every call, failing ones included. */
  size_t length = 0; const char *bytes = jyt_host_string_view(left, &length);
  if (length != 5 || memcmp(bytes, "left ", 5)) return 90;
  JytValue *owned[] = {left, right, forty, two, tv, phone, nil, items};
  for (size_t i = 0; i < sizeof(owned) / sizeof(owned[0]); i++) jyt_llvm_release_value_ptr(owned[i]);
  return 0;
}
