#include "jyt_runtime.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
extern JytValue *selfc_require_output_backend(JytValue *);
static JytValue *observed[8];
static unsigned observed_count;
JytValue *observe_boxed_add(JytValue *left, JytValue *right) {
  JytValue *result = jyt_llvm_add_value(left,right);
  if (observed_count >= 8) abort();
  jyt_llvm_box_retain(result);jyt_llvm_box_retain(result);
  observed[observed_count++] = result;
  return result;
}
static int dispose_observers(void) {
  int ok=observed_count==2;
  for(unsigned i=0;i<observed_count;i++) {
    unsigned refs=observed[i]->box_refs;
    if(refs!=1)ok=0;
    for(unsigned j=0;j<=refs;j++)jyt_llvm_release_value_ptr(observed[i]);
  }
  observed_count=0;return ok;
}
int main(int argc,char **argv) {
  int counting=argc>1&&!strcmp(argv[1],"count");
  jyt_runtime_init();JytValue *input=jyt_llvm_string_range_value("legacy",6);
  jyt_llvm_box_retain(input);jyt_llvm_box_retain(input);
  int before=jyt_runtime_error_count();jyt_runtime_error_silence_push();
  if(counting) {
    hey_runtime_set_count_errors(1);JytValue *answer=selfc_require_output_backend(input);
    hey_runtime_set_count_errors(0);if(answer){fputs("unexpected failure result\n",stderr);return 1;}
  } else {
    JytRuntimeRecovery recovery;jyt_runtime_recovery_push(&recovery);
    if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){selfc_require_output_backend(input);fputs("failure did not jump\n",stderr);return 1;}
    jyt_runtime_recovery_pop(&recovery,1);
  }
  jyt_runtime_error_silence_pop();
  const char *expected="hey-selfc: retired output backend legacy; the product compiler emits HIR/MIR for the direct LLVM consumer only";
  JytValue message=hey_runtime_last_error_value();
  int bytes=message.kind==JYT_STRING&&message.as.str.length==strlen(expected)&&!memcmp(message.as.str.data,expected,strlen(expected));jyt_value_release(message);
  int kind=jyt_runtime_last_failure_kind()==JYT_FAILURE_USER;
  int owners=dispose_observers();int aliases=input->kind==JYT_STRING&&input->box_refs==2&&input->as.str.length==6&&!memcmp(input->as.str.data,"legacy",6);
  int once=jyt_runtime_error_count()==before+(counting?1:0);
  for(int i=0;i<3;i++)jyt_llvm_release_value_ptr(input);
  jyt_runtime_shutdown();
  if(!bytes||!kind||!owners||!aliases||!once){fprintf(stderr,"RED boxed_operator mode=%s bytes=%d kind=%d owners=%d aliases=%d once=%d\n",counting?"count":"recovery",bytes,kind,owners,aliases,once);return 1;}
  printf("boxed_operator_native=PASS mode=%s exact_real_driver=1 owned_results=2 aliases=live USER=7\n",counting?"count":"recovery");return 0;
}
