#include <stdio.h>

#include "hey_runtime.h"

int main(void) {
  hey_runtime_init();
  hey_runtime_shutdown();
  puts("PASS: runtime-backed focused contracts link with the explicit test-only compiler-node bridge");
  return 0;
}
