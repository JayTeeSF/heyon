#include "jyt_runtime.h"
#include <stdio.h>
#include <stdlib.h>

/* `if bool flags[k]` reads an array element only to test it. It must leave no box behind: the element is lent
 * for the test and the loan ended, or a copy is released. The probe counts live boxes around 1,000 tests. */
extern long gate_count_true(JytValue *, long);
JytValue *jyt_llvm_json_array_literal_seed_value(long capacity);
JytValue *jyt_llvm_json_push_value(JytValue *collection, JytValue *value);
JytValue *jyt_llvm_bool_value(long value);
static long live_boxes(void) {
  JytValue stats = jyt_allocations_value();
  JytValue live = jyt_json_get_key(stats, "boxes_live");
  if (live.kind != JYT_INT) { fprintf(stderr, "RED: missing live-box accounting\n"); exit(1); }
  long result = live.as.int_value;
  jyt_value_release(live);
  return result;
}
int main(void) {
  jyt_runtime_init();
  JytValue *flags = jyt_llvm_json_array_literal_seed_value(3);
  int pattern[3] = {1, 0, 1};
  for (int i = 0; i < 3; i++) {
    JytValue *element = jyt_llvm_bool_value(pattern[i]);
    JytValue *grown = jyt_llvm_json_push_value(flags, element);
    jyt_llvm_release_value_ptr(flags);
    jyt_llvm_release_value_ptr(element);
    flags = grown;
  }
  long before = live_boxes();
  long trues = gate_count_true(flags, 1000);
  long after = live_boxes();
  if (trues != 667) { fprintf(stderr, "RED: counted %ld true elements, expected 667\n", trues); return 1; }
  if (after != before) {
    fprintf(stderr, "RED: 1000 element tests left %ld boxes live\n", after - before);
    return 1;
  }
  jyt_llvm_release_value_ptr(flags);
  printf("element_condition=PASS 1000 element tests, 667 true, no box left live\n");
  return 0;
}
