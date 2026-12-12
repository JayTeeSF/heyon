#include "jyt_runtime.h"
#include <stdio.h>
extern JytValue *hey_fn_RefConsumer__foreign(JytValue *, JytValue *);
extern JytValue *hey_fn_RefConsumer__local(JytValue *, JytValue *);
extern JytValue *hey_fn_RefConsumer__provided(JytValue *, JytValue *);
static long take(JytValue *value) {
  long result = value && value->kind == JYT_INT ? value->as.int_value : -1;
  jyt_llvm_release_value_ptr(value);
  return result;
}
int main(void) {
  jyt_runtime_init();
  JytValue left = jyt_int(3), right = jyt_int(7);
  long foreign = take(hey_fn_RefConsumer__foreign(&left, &right));
  long local = take(hey_fn_RefConsumer__local(&left, &right));
  long provided = take(hey_fn_RefConsumer__provided(&left, &right));
  jyt_runtime_shutdown();
  printf("foreign=%ld local=%ld provided=%ld\n", foreign, local, provided);
  return foreign == 7 && local == 3 && provided == 3 ? 0 : 91;
}
