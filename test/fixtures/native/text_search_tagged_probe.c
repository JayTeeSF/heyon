#include "jyt_runtime.h"
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
  jyt_runtime_init();
  if (argc > 1) {
    JytValue hay = strcmp(argv[1], "mixed") == 0
        ? jyt_bytes_from_parts((const unsigned char *)"hello4", 6)
        : jyt_string("hello4");
    JytValue needle = strcmp(argv[1], "mixed") == 0 ? jyt_string("ell") : jyt_int(4);
    /* The shared find contract must reject this before any conversion. */
    (void)hey_llvm_value_contains_i64(&hay, &needle);
    fprintf(stderr, "invalid tagged search was admitted\n");
    return 1;
  }
  for (int bytes = 0; bytes < 2; bytes++) {
    JytValue hay = bytes ? jyt_bytes_from_parts((const unsigned char *)"hello", 5) : jyt_string("hello");
    JytValue needle = bytes ? jyt_bytes_from_parts((const unsigned char *)"ell", 3) : jyt_string("ell");
    JytValue absent = bytes ? jyt_bytes_from_parts((const unsigned char *)"xyz", 3) : jyt_string("xyz");
    if (hey_llvm_value_contains_i64(&hay, &needle) != 1 ||
        hey_llvm_value_contains_i64(&hay, &absent) != 0 ||
        jyt_llvm_value_find_i64(&hay, &needle) != 1) return 2;
    /* Repeating a borrowed call and releasing each input once detects a
       consuming implementation under the runtime's ownership assertions. */
    if (hey_llvm_value_contains_i64(&hay, &needle) != 1) return 3;
    jyt_value_release(absent);
    jyt_value_release(needle);
    jyt_value_release(hay);
  }
  jyt_runtime_shutdown();
  puts("text_search_tagged=PASS String,Bytes borrowed=yes");
  return 0;
}
