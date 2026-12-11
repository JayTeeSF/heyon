#include "hey_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Counts every fresh String the emitted code takes from a box and every String it releases. The emitted LLVM's
 * calls are redirected here by the gate, so the count is of the compiled code's own acquisitions and releases. */
extern long gate_checked_once(HeyValue *);
extern long gate_checked_loop(HeyValue *, long);
char *hey_llvm_value_to_raw_string_cstr(HeyValue *);
static long acquired, released;
char *gate_string_acquire(HeyValue *value) {
  char *text = hey_llvm_value_to_raw_string_cstr(value);
  if (text) acquired++;
  return text;
}
void gate_string_release(char *text) {
  if (text) released++;
  hey_llvm_release_string_ptr(text);
}
static void fail(const char *message) { fprintf(stderr, "RED: %s (acquired %ld, released %ld)\n", message, acquired, released); exit(1); }
int main(void) {
  hey_runtime_init();
  /* Longer than the shared short-String table, so every copy is its own allocation. */
  const char *text = "a String long enough to need its own allocation";
  HeyValue *input = hey_llvm_string_range_value(text, strlen(text));
  long length = (long)strlen(text);
  for (int i = 0; i < 100; i++) {
    if (gate_checked_once(input) != length) fail("once read the wrong String");
  }
  if (acquired != 100 || released != 100) fail("once: every checked copy must be released at frame exit");
  acquired = released = 0;
  if (gate_checked_loop(input, 100) != 100 * length) fail("loop read the wrong String");
  if (acquired != 100 || released != 100) fail("loop: each copy must be released before the next and at frame exit");
  hey_llvm_release_value_ptr(input);
  printf("checked_string_locals=PASS 100 copies released once, 100 loop copies released\n");
  return 0;
}
