#include "jyt_runtime.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
extern JytValue *boxed_divide(JytValue*,JytValue*),*arithmetic_nested(JytValue*,JytValue*),*arithmetic_owned(JytValue*),*arithmetic_arguments(JytValue*);
static int before_ticks,after_ticks,consumer_ticks,observed_count;
static JytValue *observed[24];
int observe_boundary_puts(const char *text){if(!strcmp(text,"before-failure effect"))before_ticks++;if(!strcmp(text,"after-failure effect"))after_ticks++;if(!strcmp(text,"consumer effect"))consumer_ticks++;return puts(text);}
static JytValue *observe(JytValue *v){if(observed_count==24)abort();jyt_llvm_box_retain(v);jyt_llvm_box_retain(v);observed[observed_count++]=v;return v;}
JytValue *observe_boundary_int(long value){return observe(jyt_llvm_int_value(value));}
JytValue *observe_boundary_div(JytValue *a,JytValue *b){return observe(jyt_llvm_div_value(a,b));}
JytValue *observe_boundary_add(JytValue *a,JytValue *b){return observe(jyt_llvm_add_value(a,b));}
static JytValue *invoke(int phase,JytValue *left,JytValue *zero){if(phase==0)return boxed_divide(left,zero);if(phase==1)return arithmetic_nested(left,zero);if(phase==2)return arithmetic_owned(zero);return arithmetic_arguments(zero);}
int main(int argc,char **argv){
 int count=argc>1&&!strcmp(argv[1],"count"),failures=0;jyt_runtime_init();
 JytValue *left=jyt_llvm_int_value(42),*zero=jyt_llvm_int_value(0);jyt_llvm_box_retain(left);jyt_llvm_box_retain(left);jyt_llvm_box_retain(zero);jyt_llvm_box_retain(zero);
 for(int phase=0;phase<4;phase++){
  int count_before=jyt_runtime_error_count(),bt=before_ticks,at=after_ticks,ct=consumer_ticks;jyt_runtime_error_silence_push();
  if(count){hey_runtime_set_count_errors(1);JytValue *result=invoke(phase,left,zero);hey_runtime_set_count_errors(0);if(result){failures++;jyt_llvm_release_value_ptr(result);}}
  else{JytRuntimeRecovery recovery;jyt_runtime_recovery_push(&recovery);if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){invoke(phase,left,zero);return 2;}jyt_runtime_recovery_pop(&recovery,1);}
  jyt_runtime_error_silence_pop();
  int kind=jyt_runtime_last_failure_kind(),errors=jyt_runtime_error_count()-count_before;
  JytValue message=hey_runtime_last_error_value();const char *expected="arithmetic: / by zero";int bytes=message.kind==JYT_STRING&&message.as.str.length==strlen(expected)&&!memcmp(message.as.str.data,expected,strlen(expected));jyt_value_release(message);
  int owners=1;for(int i=0;i<observed_count;i++){unsigned refs=observed[i]->box_refs;if(refs!=1)owners=0;for(unsigned j=0;j<=refs;j++)jyt_llvm_release_value_ptr(observed[i]);}observed_count=0;
  int aliases=left->kind==JYT_INT&&left->as.int_value==42&&left->box_refs==2&&zero->kind==JYT_INT&&zero->as.int_value==0&&zero->box_refs==2;
  int effects=before_ticks-bt==(phase>=2?1:0)&&after_ticks==at&&consumer_ticks==ct;
  int once=errors==(count?1:0);
  if(kind!=JYT_FAILURE_ARITHMETIC||!bytes||!once||!owners||!aliases||!effects){fprintf(stderr,"RED first_fault mode=%s phase=%d kind=%d count=%d bytes=%d owners=%d aliases=%d effects=%d\n",count?"count":"recovery",phase,kind,errors,bytes,owners,aliases,effects);failures++;}
  jyt_runtime_clear_error();
 }
 for(int i=0;i<3;i++){jyt_llvm_release_value_ptr(left);jyt_llvm_release_value_ptr(zero);}jyt_runtime_shutdown();
 if(failures)return 1;printf("first_fault_boundary=PASS mode=%s controls=4 reason=ARITHMETIC count=once effects=stopped owners=discharged aliases=live\n",count?"count":"recovery");return 0;
}
