#include "hey_runtime.h"
#include <stdio.h>
extern HeyValue *hey_fn_ShapeConsumer__one(HeyValue *);
extern HeyValue *hey_fn_ShapeConsumer__two(HeyValue *, HeyValue *);
static long take(HeyValue *value) {
  long result = value && value->kind == HEY_INT ? value->as.int_value : -1;
  hey_llvm_release_value_ptr(value);
  return result;
}
int main(void) {
  hey_runtime_init();
  HeyValue value = hey_int(5), factor = hey_int(4);
  long one = take(hey_fn_ShapeConsumer__one(&value));
  long two = take(hey_fn_ShapeConsumer__two(&value, &factor));
  hey_runtime_shutdown();
  printf("one=%ld two=%ld\n", one, two);
  return one == 13 && two == 25 ? 0 : 91;
}
