#include "hey_runtime.h"
#include <stdio.h>
extern HeyValue *hey_fn_GenericConsumer__word(void);
extern HeyValue *hey_fn_GenericConsumer__number(void);
extern HeyValue *hey_fn_GenericConsumer__measured(void);
extern HeyValue *hey_fn_GenericConsumer__absent(void);
extern HeyValue *hey_fn_GenericConsumer__doubled(HeyValue *);
static long take(HeyValue *value) {
  long result = value && value->kind == HEY_INT ? value->as.int_value : -1;
  hey_llvm_release_value_ptr(value);
  return result;
}
int main(void) {
  hey_runtime_init();
  long word = take(hey_fn_GenericConsumer__word());
  long number = take(hey_fn_GenericConsumer__number());
  long measured = take(hey_fn_GenericConsumer__measured());
  long absent = take(hey_fn_GenericConsumer__absent());
  HeyValue half = hey_int(21);
  long doubled = take(hey_fn_GenericConsumer__doubled(&half));
  hey_runtime_shutdown();
  printf("word=%ld number=%ld measured=%ld absent=%ld doubled=%ld\n", word, number, measured, absent, doubled);
  return word == 5 && number == 42 && measured == 4 && absent == 1 && doubled == 42 ? 0 : 91;
}
