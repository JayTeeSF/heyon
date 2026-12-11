#include "hey_runtime.h"
#include <assert.h>
#include <stdio.h>
extern HeyValue *hey_fn_copy_value(HeyValue *);
extern HeyValue *hey_fn_branch_value(HeyValue *);
int main(void) {
  hey_runtime_init();
  HeyValue *message = hey_llvm_json_parse_cstr(HEY_SDS_ARG("{\"value\":42}"));
  HeyValue *nil = hey_llvm_nil_value();
  for (int i = 0; i < 1000; ++i) {
    HeyValue *copy = hey_fn_copy_value(message);
    HeyValue *branch = hey_fn_branch_value(message);
    HeyValue *empty = hey_fn_branch_value(nil);
    assert(copy->kind == HEY_INT && copy->as.int_value == 42);
    assert(branch->kind == HEY_INT && branch->as.int_value == 42);
    assert(empty->kind == HEY_NIL);
    hey_llvm_release_value_ptr(copy);
    hey_llvm_release_value_ptr(branch);
    hey_llvm_release_value_ptr(empty);
    assert(hey_llvm_json_get_key_i64(message, HEY_SDS("value")) == 42);
  }
  hey_llvm_release_value_ptr(message);
  hey_llvm_release_value_ptr(nil);
  hey_runtime_shutdown();
  puts("worker_local_slots_native=PASS");
  return 0;
}
