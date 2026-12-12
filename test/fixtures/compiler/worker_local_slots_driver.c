#include "jyt_runtime.h"
#include <assert.h>
#include <stdio.h>
extern JytValue *hey_fn_copy_value(JytValue *);
extern JytValue *hey_fn_branch_value(JytValue *);
int main(void) {
  jyt_runtime_init();
  JytValue *message = hey_llvm_json_parse_cstr(HEY_SDS_ARG("{\"value\":42}"));
  JytValue *nil = jyt_llvm_nil_value();
  for (int i = 0; i < 1000; ++i) {
    JytValue *copy = hey_fn_copy_value(message);
    JytValue *branch = hey_fn_branch_value(message);
    JytValue *empty = hey_fn_branch_value(nil);
    assert(copy->kind == JYT_INT && copy->as.int_value == 42);
    assert(branch->kind == JYT_INT && branch->as.int_value == 42);
    assert(empty->kind == JYT_NIL);
    jyt_llvm_release_value_ptr(copy);
    jyt_llvm_release_value_ptr(branch);
    jyt_llvm_release_value_ptr(empty);
    assert(jyt_llvm_json_get_key_i64(message, JYT_SDS("value")) == 42);
  }
  jyt_llvm_release_value_ptr(message);
  jyt_llvm_release_value_ptr(nil);
  jyt_runtime_shutdown();
  puts("worker_local_slots_native=PASS");
  return 0;
}
