#include "jyt_runtime.h"
#include <stdio.h>
extern long gate_retire_subject(JytValue *);
/* The callee prints the live box count while it runs; the subject's held argument box must already be
 * retired at that point. */
int main(void) {
  setvbuf(stdout, NULL, _IONBF, 0);
  jyt_runtime_init();
  JytValue *input = hey_llvm_string_value(HEY_SDS_ARG("unused"));
  long result = gate_retire_subject(input);
  jyt_llvm_release_value_ptr(input);
  printf("RESULT %ld\n", result);
  jyt_runtime_shutdown();
  return 0;
}
