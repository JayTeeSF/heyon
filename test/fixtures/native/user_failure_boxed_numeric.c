#include "jyt_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
extern JytValue *numeric_add(JytValue*,JytValue*),*numeric_subtract(JytValue*,JytValue*),*numeric_multiply(JytValue*,JytValue*),*numeric_divide(JytValue*,JytValue*),*numeric_modulo(JytValue*,JytValue*);
extern JytValue *numeric_call(JytValue*),*fail_alias_call(JytValue*);
static int ticks;
int observe_numeric_puts(const char *text){if(!strcmp(text,"operator call tick"))ticks++;return puts(text);}
static JytValue *call_adapter(JytValue *left,JytValue *right){(void)left;return numeric_call(right);}
static JytValue *alias_adapter(JytValue *left,JytValue *right){(void)left;return fail_alias_call(right);}
static JytValue *result;

static JytValue *observe(JytValue *v){if(result)abort();jyt_llvm_box_retain(v);jyt_llvm_box_retain(v);result=v;return v;}
JytValue *observe_numeric_clone(JytValue *v){return observe(jyt_llvm_value_clone_ptr(v));}
JytValue *observe_numeric_add(JytValue *a,JytValue *b){return observe(jyt_llvm_add_value(a,b));}
JytValue *observe_numeric_sub(JytValue *a,JytValue *b){return observe(jyt_llvm_sub_value(a,b));}
JytValue *observe_numeric_mul(JytValue *a,JytValue *b){return observe(jyt_llvm_mul_value(a,b));}
JytValue *observe_numeric_div(JytValue *a,JytValue *b){return observe(jyt_llvm_div_value(a,b));}
JytValue *observe_numeric_mod(JytValue *a,JytValue *b){return observe(jyt_llvm_mod_value(a,b));}
int main(int argc,char **argv){
 int count=argc>1&&!strcmp(argv[1],"count"),bad=0;jyt_runtime_init();
 JytValue *(*functions[])(JytValue*,JytValue*)={numeric_add,numeric_subtract,numeric_multiply,numeric_divide,numeric_modulo,call_adapter,alias_adapter};
 long lefts[]={LONG_MAX,LONG_MIN,LONG_MAX,LONG_MIN,42,0,0},rights[]={1,1,2,-1,5,1,1};
 const char *answers[]={"9223372036854775808","-9223372036854775809","18446744073709551614","9223372036854775808","2","43","1"};
 for(int i=0;i<7;i++){
  JytValue *a=jyt_llvm_int_value(lefts[i]),*b=jyt_llvm_int_value(rights[i]);
  jyt_llvm_box_retain(a);jyt_llvm_box_retain(a);jyt_llvm_box_retain(b);jyt_llvm_box_retain(b);
  int before=jyt_runtime_error_count(),previous_ticks=ticks;jyt_runtime_error_silence_push();
  if(count){hey_runtime_set_count_errors(1);JytValue *v=functions[i](a,b);hey_runtime_set_count_errors(0);if(v){bad++;jyt_llvm_release_value_ptr(v);}}
  else{JytRuntimeRecovery recovery;jyt_runtime_recovery_push(&recovery);if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){functions[i](a,b);return 2;}jyt_runtime_recovery_pop(&recovery,1);}
  jyt_runtime_error_silence_pop();
  JytValue text=hey_runtime_last_error_value();int bytes=text.kind==JYT_STRING&&text.as.str.length==strlen(answers[i])&&!memcmp(text.as.str.data,answers[i],strlen(answers[i]));jyt_value_release(text);
  int owner=result&&result->box_refs==1,aliases=a->kind==JYT_INT&&b->kind==JYT_INT&&a->as.int_value==lefts[i]&&b->as.int_value==rights[i]&&a->box_refs==2&&b->box_refs==2;
  int effects=ticks-previous_ticks==(i==5?1:0);
  int kind=jyt_runtime_last_failure_kind()==JYT_FAILURE_USER,once=jyt_runtime_error_count()==before+(count?1:0);
  if(!bytes||!owner||!aliases||!kind||!once||!effects){fprintf(stderr,"RED numeric case=%d bytes=%d owner=%d aliases=%d kind=%d once=%d\n",i,bytes,owner,aliases,kind,once);bad++;}
  if(result){unsigned refs=result->box_refs;for(unsigned j=0;j<=refs;j++)jyt_llvm_release_value_ptr(result);result=NULL;}
  for(int j=0;j<3;j++){jyt_llvm_release_value_ptr(a);jyt_llvm_release_value_ptr(b);}jyt_runtime_clear_error();
 }
 jyt_runtime_shutdown();if(bad)return 1;printf("boxed_numeric_native=PASS mode=%s controls=7 boxed-return-alias=owned BigInt=exact effects=once aliases=live results=discharged\n",count?"count":"recovery");return 0;
}
