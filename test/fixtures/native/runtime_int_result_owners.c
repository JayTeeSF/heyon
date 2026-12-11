#include "int_result_runtime.c"
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"int result owner: %s\n",why);exit(91);}}
static void equal_int(HeyValue *value,const char *decimal){HeyValue expected=hey_nil();check(hey_bigint_parse_decimal(decimal,strlen(decimal),&expected),"test integer");check(value&&hey_value_is_int(*value)&&hey_int_compare_any(*value,expected)==0,"exact Int result");hey_value_release(expected);}
static void invalid(void){
 HeyValue left=hey_string("left original input must survive failed division");HeyValue right=hey_string("right original input must survive failed division");
 for(int i=0;i<20;i++){
  HeyFrameCleanup *before=hey_thread_errors.frames;HeyRuntimeRecovery recovery;volatile int returned=0;hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
  if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){HeyValue *r=hey_llvm_runtime_core_t1700965192_a2(&left,&right);hey_llvm_release_value_ptr(r);returned=1;}
  hey_runtime_recovery_pop(&recovery,returned?0:1);check(!returned&&hey_thread_errors.count==1&&strstr(hey_runtime_last_error_message(),"div expects two integers"),"original first error");check(hey_thread_errors.frames==before,"outer frame");hey_runtime_error_silence_pop();hey_runtime_clear_error();
  size_t a=(size_t)hey_sds_refs(hey_string_value_data(&left)),b=(size_t)hey_sds_refs(hey_string_value_data(&right));if(a!=1||b!=1)fprintf(stderr,"DIV_INPUT_CREDITS left=%zu right=%zu expected=1/1\n",a,b);check(a==1&&b==1,"consumed invalid input credits");
 }
 hey_value_release(left);hey_value_release(right);
}
int main(int argc,char **argv){
 check(argc==2,"scenario");hey_runtime_init();
 if(!strcmp(argv[1],"invalid"))invalid();
 else if(!strcmp(argv[1],"overflow")){HeyValue left=hey_int(LONG_MIN),right=hey_int(-1);HeyValue *r=hey_llvm_runtime_core_t1700965192_a2(&left,&right);equal_int(r,"9223372036854775808");hey_llvm_release_value_ptr(r);}
 else if(!strcmp(argv[1],"big")){HeyValue left=hey_nil(),right=hey_int(2);check(hey_bigint_parse_decimal("18446744073709551616",20,&left),"big input");HeyValue *r=hey_llvm_runtime_core_t1700965192_a2(&left,&right);equal_int(r,"9223372036854775808");hey_value_release(left);equal_int(r,"9223372036854775808");hey_llvm_release_value_ptr(r);}
 else if(!strcmp(argv[1],"normal")){HeyValue left=hey_int(-7),right=hey_int(2);HeyValue *r=hey_llvm_runtime_core_t1700965192_a2(&left,&right);equal_int(r,"-3");hey_llvm_release_value_ptr(r);}
 else check(0,"unknown scenario");
 hey_runtime_shutdown();puts("runtime Int result owners PASS");return 0;
}
