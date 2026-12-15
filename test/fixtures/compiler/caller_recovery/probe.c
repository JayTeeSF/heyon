#include "hey_runtime.h"
#include <stdio.h>
#include <string.h>
extern long gate_path_delta(HeyValue *);
extern long gate_tail_delta(HeyValue *, long);
/* argv: input(plain|nul) control(probe|recovery). path_delta owns a record when its nested callee's
 * checked raw-String conversion fails; under recovery that failure jumps past path_delta's frame. An optional
 * third argument `tail` runs tail_delta instead: three self tail calls, each frame owning a box, before the
 * same failing callee. */
int main(int argc, char **argv) {
  if (argc != 3 && argc != 4) return 90;
  int tail = argc == 4 && !strcmp(argv[3], "tail");
  setvbuf(stdout, NULL, _IONBF, 0);
  int bad = !strcmp(argv[1], "nul"), recover = !strcmp(argv[2], "recovery");
  hey_runtime_init();
  HeyValue *input = hey_llvm_string_range_value(bad ? "a\0b" : "plain", bad ? 3 : 5);
  volatile long result = -1;
  volatile int error = 0;
  HeyRuntimeRecovery recovery;
  if (recover) hey_runtime_recovery_push(&recovery);
  int before = recover ? 0 : hey_runtime_error_probe_begin();
  if (recover && HEY_RUNTIME_RECOVERY_MARK(&recovery)) {
    error = 1;
    hey_runtime_recovery_pop(&recovery, 1);
  } else {
    result = tail ? gate_tail_delta(input, 3) : gate_path_delta(input);
    if (recover) hey_runtime_recovery_pop(&recovery, 0); else error = hey_runtime_error_probe_end(before);
  }
  printf("RESULT %ld ERROR %d\n", result, error);
  hey_llvm_release_value_ptr(input);
  hey_runtime_clear_error();
  hey_runtime_shutdown();
  return 0;
}
