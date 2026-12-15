#include "hey_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CASES(X) X(direct) X(initialized) X(prefix_args) X(nested) X(arithmetic) X(loop) X(condition_loop) X(short_skip) X(short_take)
#define DECL(n) extern long gate_##n(HeyValue *);
CASES(DECL)
extern HeyValue *gate_boxed(HeyValue *);
int main(int argc, char **argv) {
  if (argc != 4) return 90;
  hey_runtime_init();
  int bad = !strcmp(argv[2], "nul");
  HeyValue *input = !strcmp(argv[2], "int") ? hey_llvm_int_value(123) :
    !strcmp(argv[2], "bool") ? hey_llvm_bool_value(1) :
    !strcmp(argv[2], "nil") ? hey_llvm_nil_value() :
    hey_llvm_string_range_value(bad ? "a\0b" : !strcmp(argv[2], "empty") ? "" : "plain", bad ? 3 : !strcmp(argv[2], "empty") ? 0 : 5);
  volatile long result = -1;
  volatile int error = 0;
  HeyRuntimeRecovery recovery;
  int recover = !strcmp(argv[3], "recovery");
  if (recover) hey_runtime_recovery_push(&recovery);
  int before = recover ? 0 : hey_runtime_error_probe_begin();
  if (recover && HEY_RUNTIME_RECOVERY_MARK(&recovery)) {
    error = 1;
    hey_runtime_recovery_pop(&recovery, 1);
  } else {
    if (!strcmp(argv[1], "boxed")) {
      HeyValue *boxed = gate_boxed(input);
      result = boxed ? hey_llvm_value_to_i64(boxed) : 0;
      hey_llvm_release_value_ptr(boxed);
    } else {
#define RUN(n) if (!strcmp(argv[1], #n)) result = gate_##n(input);
      CASES(RUN)
    }
    if (recover) hey_runtime_recovery_pop(&recovery, 0);
    else error = hey_runtime_error_probe_end(before);
  }
  hey_llvm_release_value_ptr(input);
  HeyValue stats = hey_allocations_value();
  char *json = hey_value_to_owned_cstr(stats);
  printf("RESULT %ld ERROR %d\nLEDGER %s\n", result, error, json);
  free(json); hey_value_release(stats);
  hey_runtime_shutdown();
  return 0;
}
