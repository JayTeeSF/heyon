#include "jyt_runtime.h"
#include <stdio.h>
extern JytValue *hey_fn_ShapeConsumer__one(JytValue *);
extern JytValue *hey_fn_ShapeConsumer__two(JytValue *, JytValue *);
static long take(JytValue *value) {
  long result = value && value->kind == JYT_INT ? value->as.int_value : -1;
  jyt_llvm_release_value_ptr(value);
  return result;
}
int main(void) {
  jyt_runtime_init();
  JytValue value = jyt_int(5), factor = jyt_int(4);
  long one = take(hey_fn_ShapeConsumer__one(&value));
  long two = take(hey_fn_ShapeConsumer__two(&value, &factor));
  jyt_runtime_shutdown();
  printf("one=%ld two=%ld\n", one, two);
  return one == 13 && two == 25 ? 0 : 91;
}
