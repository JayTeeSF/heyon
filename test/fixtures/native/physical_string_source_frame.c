#include "jyt_runtime.h"
#include "jyt_str.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern JytStr hey_fn_imported_owner(JytStr value);
static JytStr input;
static unsigned calls, returned;
#if FAULT_KIND
/* Deliberate native provider fault injection AFTER typed MIR/ABI validation. */
JytValue *hey_fn_boxed_provider_message(void) {
  ++calls;
#if FAULT_KIND == 1
  return NULL;
#elif FAULT_KIND == 2
  jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "owned-prefix failure");
  return NULL;
#else
  return jyt_llvm_int_value(5);
#endif
}
#endif

static int64_t exercise(void) {
  JytStr answer = hey_fn_imported_owner(input);
  ++returned;
  unsigned char expected[110];
  memcpy(expected, jyt_str_data(&input), input.length);
  memcpy(expected + input.length, "provider boxed", 14);
  int ok = answer.length == input.length + 14 && !memcmp(jyt_str_data(&answer), expected, answer.length);
  jyt_str_release(&answer);
  return ok ? 0 : 1;
}

int main(void) {
  jyt_runtime_init();
  jyt_runtime_error_silence_push();
  const unsigned lengths[] = {0,1,12,13,96};
  for (unsigned repeat=0;repeat<100;++repeat) {
    for (unsigned n=0;n<sizeof lengths/sizeof lengths[0];++n) {
      unsigned char payload[96];
      for(unsigned i=0;i<sizeof payload;++i)payload[i]=(unsigned char)(i+repeat);
      if(lengths[n]>2)payload[2]=0;
      input=jyt_str_from_bytes((const char *)payload,lengths[n]);
      jyt_str_retain(&input);
      calls=0;returned=0;
      int64_t status=jyt_runtime_run_entry(exercise);
      int control;
#if FAULT_KIND
      control=status==70&&returned==0&&calls==1;
#if FAULT_KIND == 2
      control=control&&jyt_runtime_last_failure_kind()==JYT_FAILURE_ARITHMETIC&&!strcmp(jyt_runtime_last_error_message(),"arithmetic: owned-prefix failure");
#elif FAULT_KIND == 3
      control=control&&jyt_runtime_last_failure_kind()==JYT_FAILURE_CONVERSION;
#endif
#else
      control=status==0&&returned==1;
#endif
      size_t refs=input.length>12?jyt_sds_refs(jyt_str_data(&input)):2;
      if(!control||refs!=2) {
        fprintf(stderr,"typed frame control=%d refs=%zu expected=2 length=%u\n",control,refs,input.length);
        return 3;
      }
      jyt_str_release(&input);jyt_str_release(&input);
      jyt_runtime_clear_error();
    }
  }
  jyt_runtime_error_silence_pop();
  jyt_runtime_shutdown();
  return 0;
}
