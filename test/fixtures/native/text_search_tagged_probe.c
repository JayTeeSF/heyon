#include "hey_runtime.h"
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
  hey_runtime_init();
  if (argc > 1) {
    HeyValue hay = strcmp(argv[1], "mixed") == 0
        ? hey_bytes_from_parts((const unsigned char *)"hello4", 6)
        : hey_string("hello4");
    HeyValue needle = strcmp(argv[1], "mixed") == 0 ? hey_string("ell") : hey_int(4);
    /* The shared find contract must reject this before any conversion. */
    (void)hey_llvm_value_contains_i64(&hay, &needle);
    fprintf(stderr, "invalid tagged search was admitted\n");
    return 1;
  }
  for (int bytes = 0; bytes < 2; bytes++) {
    HeyValue hay = bytes ? hey_bytes_from_parts((const unsigned char *)"hello", 5) : hey_string("hello");
    HeyValue needle = bytes ? hey_bytes_from_parts((const unsigned char *)"ell", 3) : hey_string("ell");
    HeyValue absent = bytes ? hey_bytes_from_parts((const unsigned char *)"xyz", 3) : hey_string("xyz");
    if (hey_llvm_value_contains_i64(&hay, &needle) != 1 ||
        hey_llvm_value_contains_i64(&hay, &absent) != 0 ||
        hey_llvm_value_find_i64(&hay, &needle) != 1) return 2;
    /* Repeating a borrowed call and releasing each input once detects a
       consuming implementation under the runtime's ownership assertions. */
    if (hey_llvm_value_contains_i64(&hay, &needle) != 1) return 3;
    hey_value_release(absent);
    hey_value_release(needle);
    hey_value_release(hay);
  }
  hey_runtime_shutdown();
  puts("text_search_tagged=PASS String,Bytes borrowed=yes");
  return 0;
}
