#include <stdio.h>

#include "jyt_runtime.h"

int main(void) {
  jyt_runtime_init();
  jyt_runtime_shutdown();
  puts("PASS: runtime-backed focused contracts link with the explicit test-only compiler-node bridge");
  return 0;
}
