#include "jyt_runtime.h"
#include <stdio.h>
extern JytValue *hey_fn_GenericConsumer__word(void);
extern JytValue *hey_fn_GenericConsumer__number(void);
extern JytValue *hey_fn_GenericConsumer__measured(void);
extern JytValue *hey_fn_GenericConsumer__absent(void);
extern JytValue *hey_fn_GenericConsumer__doubled(JytValue *);
static long take(JytValue *value) {
  long result = value && value->kind == JYT_INT ? value->as.int_value : -1;
  jyt_llvm_release_value_ptr(value);
  return result;
}
int main(void) {
  jyt_runtime_init();
  long word = take(hey_fn_GenericConsumer__word());
  long number = take(hey_fn_GenericConsumer__number());
  long measured = take(hey_fn_GenericConsumer__measured());
  long absent = take(hey_fn_GenericConsumer__absent());
  JytValue half = jyt_int(21);
  long doubled = take(hey_fn_GenericConsumer__doubled(&half));
  jyt_runtime_shutdown();
  printf("word=%ld number=%ld measured=%ld absent=%ld doubled=%ld\n", word, number, measured, absent, doubled);
  return word == 5 && number == 42 && measured == 4 && absent == 1 && doubled == 42 ? 0 : 91;
}
