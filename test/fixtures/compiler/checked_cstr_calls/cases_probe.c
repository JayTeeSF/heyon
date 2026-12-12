#include "jyt_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CASES(X) X(direct) X(initialized) X(prefix_args) X(nested) X(arithmetic) X(loop) X(condition_loop) X(short_skip) X(short_take)
#define DECL(n) extern long gate_##n(JytValue *);
CASES(DECL)
extern JytValue *gate_boxed(JytValue *);
int main(int argc, char **argv) {
  if (argc != 4) return 90;
  jyt_runtime_init();
  int bad = !strcmp(argv[2], "nul");
  JytValue *input = !strcmp(argv[2], "int") ? jyt_llvm_int_value(123) :
    !strcmp(argv[2], "bool") ? jyt_llvm_bool_value(1) :
    !strcmp(argv[2], "nil") ? jyt_llvm_nil_value() :
    jyt_llvm_string_range_value(bad ? "a\0b" : !strcmp(argv[2], "empty") ? "" : "plain", bad ? 3 : !strcmp(argv[2], "empty") ? 0 : 5);
  volatile long result = -1;
  volatile int error = 0;
  JytRuntimeRecovery recovery;
  int recover = !strcmp(argv[3], "recovery");
  if (recover) jyt_runtime_recovery_push(&recovery);
  int before = recover ? 0 : hey_runtime_error_probe_begin();
  if (recover && JYT_RUNTIME_RECOVERY_MARK(&recovery)) {
    error = 1;
    jyt_runtime_recovery_pop(&recovery, 1);
  } else {
    if (!strcmp(argv[1], "boxed")) {
      JytValue *boxed = gate_boxed(input);
      result = boxed ? jyt_llvm_value_to_i64(boxed) : 0;
      jyt_llvm_release_value_ptr(boxed);
    } else {
#define RUN(n) if (!strcmp(argv[1], #n)) result = gate_##n(input);
      CASES(RUN)
    }
    if (recover) jyt_runtime_recovery_pop(&recovery, 0);
    else error = hey_runtime_error_probe_end(before);
  }
  jyt_llvm_release_value_ptr(input);
  JytValue stats = jyt_allocations_value();
  char *json = jyt_value_to_owned_cstr(stats);
  printf("RESULT %ld ERROR %d\nLEDGER %s\n", result, error, json);
  free(json); jyt_value_release(stats);
  jyt_runtime_shutdown();
  return 0;
}
