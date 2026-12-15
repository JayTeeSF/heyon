#include "hey_runtime.h"
#include <stdio.h>
extern HeyValue *hey_fn_Cli__current(void);
int main(void) {
  hey_runtime_init();
  char *args[] = {"serve", "--name=Ada", "file.txt"};
  hey_runtime_set_argv(3, args);
  for (int i = 0; i < 3; ++i) {
    HeyValue *parsed = hey_fn_Cli__current();
    HeyValue *expected = hey_llvm_json_parse_cstr(HEY_SDS_ARG("{\"kind\":\"cli_args\",\"command\":\"serve\",\"flags\":{\"name\":\"Ada\"},\"positionals\":[\"serve\",\"file.txt\"]}"));
    int equal = hey_llvm_value_eq_i64(parsed, expected);
    hey_llvm_release_value_ptr(expected);
    hey_llvm_release_value_ptr(parsed);
    if (!equal) { fprintf(stderr, "CLI argv ownership probe failed\n"); return 1; }
  }
  hey_runtime_shutdown();
  puts("cli_real_ir_argv=PASS repeated_owned_results=3");
  return 0;
}
