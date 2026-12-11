#include "hey_runtime.h"
#include <stdio.h>
extern HeyValue *hey_fn_RefConsumer__foreign(HeyValue *, HeyValue *);
extern HeyValue *hey_fn_RefConsumer__local(HeyValue *, HeyValue *);
extern HeyValue *hey_fn_RefConsumer__provided(HeyValue *, HeyValue *);
static long take(HeyValue *value) {
  long result = value && value->kind == HEY_INT ? value->as.int_value : -1;
  hey_llvm_release_value_ptr(value);
  return result;
}
int main(void) {
  hey_runtime_init();
  HeyValue left = hey_int(3), right = hey_int(7);
  long foreign = take(hey_fn_RefConsumer__foreign(&left, &right));
  long local = take(hey_fn_RefConsumer__local(&left, &right));
  long provided = take(hey_fn_RefConsumer__provided(&left, &right));
  hey_runtime_shutdown();
  printf("foreign=%ld local=%ld provided=%ld\n", foreign, local, provided);
  return foreign == 7 && local == 3 && provided == 3 ? 0 : 91;
}
