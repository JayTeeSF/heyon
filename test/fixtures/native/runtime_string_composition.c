#include "hey_runtime.h"
#include "hey_str.h"
#include <stdio.h>
#include <string.h>

int main(void) {
  hey_runtime_init();
  HeyStr left = hey_str_from_bytes("left", 4);
  HeyStr right = hey_str_from_bytes(" and a long right", 17);
  HeyStr combined = hey_llvm_string_concat(&left, &right);
  const char expected[] = "left and a long right";
  int okay = hey_str_length(&combined) == sizeof expected - 1 &&
    memcmp(hey_str_data(&combined), expected, sizeof expected - 1) == 0;
  hey_str_release(&combined);
  hey_str_release(&right);
  hey_str_release(&left);
  hey_runtime_shutdown();
  if (!okay) return 1;
  puts("runtime_string_composition=PASS typed-construction/concat/release");
  return 0;
}
