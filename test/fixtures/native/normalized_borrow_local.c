#include "jyt_runtime.h"
#include <stdio.h>

extern long hey_f9_3(JytValue *parent);

int main(void) {
  jyt_runtime_init();
  JytValue *root = hey_llvm_json_parse_cstr(HEY_SDS_ARG("{\"child\":{\"child\":{\"child\":null}},\"marker\":73}"));
  JytValue *alias = jyt_llvm_value_clone_ptr(root);
  for (long iteration = 0; iteration < 128; ++iteration) {
    if (hey_f9_3(root) != 3 || hey_f9_3(alias) != 3 ||
        jyt_llvm_json_get_key_i64(alias, JYT_SDS("marker")) != 73) {
      fputs("normalized parameter borrow changed an independently owned alias\n", stderr);
      return 1;
    }
  }
  jyt_llvm_release_value_ptr(root);
  if (hey_f9_3(alias) != 3) {
    fputs("normalized parameter borrow retired caller storage\n", stderr);
    return 1;
  }
  jyt_llvm_release_value_ptr(alias);
  jyt_runtime_shutdown();
  puts("normalized_borrow_lifetime=PASS recursive-value=3 shared-alias=preserved");
  return 0;
}
