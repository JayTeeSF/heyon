#include "jyt_runtime.h"
#include "jyt_str.h"
#include <stdio.h>
#include <string.h>

int main(void) {
  jyt_runtime_init();
  JytStr left = jyt_str_from_bytes("left", 4);
  JytStr right = jyt_str_from_bytes(" and a long right", 17);
  JytStr combined = jyt_llvm_string_concat(&left, &right);
  const char expected[] = "left and a long right";
  int okay = jyt_str_length(&combined) == sizeof expected - 1 &&
    memcmp(jyt_str_data(&combined), expected, sizeof expected - 1) == 0;
  jyt_str_release(&combined);
  jyt_str_release(&right);
  jyt_str_release(&left);
  jyt_runtime_shutdown();
  if (!okay) return 1;
  puts("runtime_string_composition=PASS typed-construction/concat/release");
  return 0;
}
