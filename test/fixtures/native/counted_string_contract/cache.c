#include "jyt_runtime.h"
#include <stdio.h>
extern int hey_test_message_cache_owner(const char *mode);
int main(int argc, char **argv) {
  if (argc != 2) return 2;
  jyt_runtime_init();
  int result = hey_test_message_cache_owner(argv[1]);
  jyt_runtime_shutdown();
  if (result) return result;
  puts("PASS");
  return 0;
}
