#include "hey_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
extern HeyValue *numeric_add(HeyValue*,HeyValue*),*numeric_subtract(HeyValue*,HeyValue*),*numeric_multiply(HeyValue*,HeyValue*),*numeric_divide(HeyValue*,HeyValue*),*numeric_modulo(HeyValue*,HeyValue*);
extern HeyValue *numeric_call(HeyValue*),*fail_alias_call(HeyValue*);
static int ticks;
int observe_numeric_puts(const char *text){if(!strcmp(text,"operator call tick"))ticks++;return puts(text);}
static HeyValue *call_adapter(HeyValue *left,HeyValue *right){(void)left;return numeric_call(right);}
static HeyValue *alias_adapter(HeyValue *left,HeyValue *right){(void)left;return fail_alias_call(right);}
static HeyValue *result;

static HeyValue *observe(HeyValue *v){if(result)abort();hey_llvm_box_retain(v);hey_llvm_box_retain(v);result=v;return v;}
HeyValue *observe_numeric_clone(HeyValue *v){return observe(hey_llvm_value_clone_ptr(v));}
HeyValue *observe_numeric_add(HeyValue *a,HeyValue *b){return observe(hey_llvm_add_value(a,b));}
HeyValue *observe_numeric_sub(HeyValue *a,HeyValue *b){return observe(hey_llvm_sub_value(a,b));}
HeyValue *observe_numeric_mul(HeyValue *a,HeyValue *b){return observe(hey_llvm_mul_value(a,b));}
HeyValue *observe_numeric_div(HeyValue *a,HeyValue *b){return observe(hey_llvm_div_value(a,b));}
HeyValue *observe_numeric_mod(HeyValue *a,HeyValue *b){return observe(hey_llvm_mod_value(a,b));}
int main(int argc,char **argv){
 int count=argc>1&&!strcmp(argv[1],"count"),bad=0;hey_runtime_init();
 HeyValue *(*functions[])(HeyValue*,HeyValue*)={numeric_add,numeric_subtract,numeric_multiply,numeric_divide,numeric_modulo,call_adapter,alias_adapter};
 long lefts[]={LONG_MAX,LONG_MIN,LONG_MAX,LONG_MIN,42,0,0},rights[]={1,1,2,-1,5,1,1};
 const char *answers[]={"9223372036854775808","-9223372036854775809","18446744073709551614","9223372036854775808","2","43","1"};
 for(int i=0;i<7;i++){
  HeyValue *a=hey_llvm_int_value(lefts[i]),*b=hey_llvm_int_value(rights[i]);
  hey_llvm_box_retain(a);hey_llvm_box_retain(a);hey_llvm_box_retain(b);hey_llvm_box_retain(b);
  int before=hey_runtime_error_count(),previous_ticks=ticks;hey_runtime_error_silence_push();
  if(count){hey_runtime_set_count_errors(1);HeyValue *v=functions[i](a,b);hey_runtime_set_count_errors(0);if(v){bad++;hey_llvm_release_value_ptr(v);}}
  else{HeyRuntimeRecovery recovery;hey_runtime_recovery_push(&recovery);if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){functions[i](a,b);return 2;}hey_runtime_recovery_pop(&recovery,1);}
  hey_runtime_error_silence_pop();
  HeyValue text=hey_runtime_last_error_value();int bytes=text.kind==HEY_STRING&&text.as.str.length==strlen(answers[i])&&!memcmp(text.as.str.data,answers[i],strlen(answers[i]));hey_value_release(text);
  int owner=result&&result->box_refs==1,aliases=a->kind==HEY_INT&&b->kind==HEY_INT&&a->as.int_value==lefts[i]&&b->as.int_value==rights[i]&&a->box_refs==2&&b->box_refs==2;
  int effects=ticks-previous_ticks==(i==5?1:0);
  int kind=hey_runtime_last_failure_kind()==HEY_FAILURE_USER,once=hey_runtime_error_count()==before+(count?1:0);
  if(!bytes||!owner||!aliases||!kind||!once||!effects){fprintf(stderr,"RED numeric case=%d bytes=%d owner=%d aliases=%d kind=%d once=%d\n",i,bytes,owner,aliases,kind,once);bad++;}
  if(result){unsigned refs=result->box_refs;for(unsigned j=0;j<=refs;j++)hey_llvm_release_value_ptr(result);result=NULL;}
  for(int j=0;j<3;j++){hey_llvm_release_value_ptr(a);hey_llvm_release_value_ptr(b);}hey_runtime_clear_error();
 }
 hey_runtime_shutdown();if(bad)return 1;printf("boxed_numeric_native=PASS mode=%s controls=7 boxed-return-alias=owned BigInt=exact effects=once aliases=live results=discharged\n",count?"count":"recovery");return 0;
}
