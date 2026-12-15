#include "hey_runtime.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>
extern int64_t nested_integer_operands(int64_t, int64_t, HeyValue *);
int main(int argc, char **argv) {
  if (argc != 2) return 2;
  hey_runtime_init();
  HeyValue *item = hey_llvm_json_parse_cstr(HEY_SDS_ARG("{\"value\":17}"));
  int count = 0;
  for (int64_t row = -4; row <= 8; ++row) {
    for (int64_t column = -3; column <= 6; ++column) {
      int64_t expected;
      if (!strcmp(argv[1], "centered")) expected = ((row + 1) * (column + 2)) % 7 - 3;
      else if (!strcmp(argv[1], "right-group")) expected = row * (column + 2);
      else if (!strcmp(argv[1], "precedence")) expected = row + column * 3 - 2;
      else if (!strcmp(argv[1], "associativity")) expected = row - column - 2;
      else if (!strcmp(argv[1], "mixed-call")) expected = (row + 1) * 10 + column + 2 + 3 * (column - 1);
      else if (!strcmp(argv[1], "nested-call")) expected = row * ((row + 1) * 10 + column + 2);
      else if (!strcmp(argv[1], "runtime-call")) expected = (row + 1) * 10 + 17 + 2 * (column + 1);
      else return 3;
      int64_t actual = nested_integer_operands(row, column, item);
      if (actual != expected) {
        fprintf(stderr, "%s row=%lld column=%lld expected=%lld got=%lld\n", argv[1], (long long)row, (long long)column, (long long)expected, (long long)actual);
        return 11;
      }
      ++count;
    }
  }
  hey_llvm_release_value_ptr(item);
  hey_runtime_shutdown();
  printf("%s native=PASS cases=%d\n", argv[1], count);
  return 0;
}
