#include "hey_runtime.h"
#include <stdio.h>
extern HeyValue *hey_fn_Binary__from_integers(HeyValue *);
extern HeyValue *hey_fn_Binary__to_integers(HeyValue *);
int main(void) {
  hey_runtime_init();
  HeyValue *input = hey_llvm_json_parse_cstr(HEY_SDS_ARG("[0,1,15,16,127,128,255]"));
  HeyValue *saved = hey_llvm_value_clone_ptr(input);
  HeyValue *bytes = hey_fn_Binary__from_integers(input);
  if (!bytes || bytes->kind != HEY_BYTES || bytes->as.bytes_value.length != 7) {
    fputs("FAIL: real Binary encoder lost bytes\n", stderr); return 1;
  }
  HeyValue *output = hey_fn_Binary__to_integers(bytes);
  if (!hey_llvm_value_eq_i64(input, output) || !hey_llvm_value_eq_i64(input, saved)) {
    fputs("FAIL: real Binary roundtrip or caller snapshot changed\n", stderr); return 1;
  }
  hey_llvm_release_value_ptr(bytes);
  hey_llvm_release_value_ptr(input);
  if (!hey_llvm_value_eq_i64(saved, output)) {
    fputs("FAIL: Binary results outlived no ownership\n", stderr); return 1;
  }
  hey_llvm_release_value_ptr(saved);
  hey_llvm_release_value_ptr(output);
  hey_runtime_shutdown();
  puts("binary_real_ir=PASS seven-byte-roundtrip aliases=preserved");
  return 0;
}
