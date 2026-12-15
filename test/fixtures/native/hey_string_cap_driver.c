/* The 4 GiB String cap (L-STR-06; enforced in 607 so Phase S's 16-byte value changes no result), driven by
 * test/gate_string_cap.sh. `boundary` checks the cap predicate at UINT32_MAX and one past it, and that a String
 * operation whose result would pass the cap fails before it allocates. `repeat` runs that operation outside any
 * unit of work, where the runtime error must stop the process with exit 70 and name the cap. */
#define _POSIX_C_SOURCE 200809L
#include "hey_runtime.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
  hey_runtime_init();
  const char *mode = argc > 1 ? argv[1] : "boundary";
  if (!strcmp(mode, "repeat")) {
    HeyValue out = hey_text_repeat_builtin(hey_string("ab"), hey_int(2147483648L));
    printf("not stopped: length %zu\n", out.as.str.length);
    return 0;
  }
  int failures = 0;
  if (!hey_string_length_allowed((size_t)UINT32_MAX)) { printf("FAIL: UINT32_MAX bytes refused\n"); failures++; }
  if (hey_string_length_allowed((size_t)UINT32_MAX + 1)) { printf("FAIL: UINT32_MAX + 1 bytes allowed\n"); failures++; }
  HeyRuntimeRecovery recovery;
  hey_runtime_recovery_push(&recovery);
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    hey_runtime_recovery_pop(&recovery, 1);
    const char *message = hey_runtime_last_error_message();
    if (!message || !strstr(message, "4 GiB")) { printf("FAIL: the error does not name the cap: %s\n", message ? message : "(none)"); failures++; }
    hey_runtime_clear_error();
    printf("%s: %d failures\n", failures ? "FAIL" : "ok", failures);
    return failures ? 1 : 0;
  }
  HeyValue out = hey_text_repeat_builtin(hey_string("ab"), hey_int(2147483648L));
  hey_runtime_recovery_pop(&recovery, 0);
  printf("FAIL: an 8 GiB repeat returned a String of %zu bytes\n", out.as.str.length);
  return 1;
}
