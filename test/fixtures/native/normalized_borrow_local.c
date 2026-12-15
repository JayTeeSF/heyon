#include "hey_runtime.h"
#include <stdio.h>

extern long hey_f9_3(HeyValue *parent);

int main(void) {
  hey_runtime_init();
  HeyValue *root = hey_llvm_json_parse_cstr(HEY_SDS_ARG("{\"child\":{\"child\":{\"child\":null}},\"marker\":73}"));
  HeyValue *alias = hey_llvm_value_clone_ptr(root);
  for (long iteration = 0; iteration < 128; ++iteration) {
    if (hey_f9_3(root) != 3 || hey_f9_3(alias) != 3 ||
        hey_llvm_json_get_key_i64(alias, HEY_SDS("marker")) != 73) {
      fputs("normalized parameter borrow changed an independently owned alias\n", stderr);
      return 1;
    }
  }
  hey_llvm_release_value_ptr(root);
  if (hey_f9_3(alias) != 3) {
    fputs("normalized parameter borrow retired caller storage\n", stderr);
    return 1;
  }
  hey_llvm_release_value_ptr(alias);
  hey_runtime_shutdown();
  puts("normalized_borrow_lifetime=PASS recursive-value=3 shared-alias=preserved");
  return 0;
}
