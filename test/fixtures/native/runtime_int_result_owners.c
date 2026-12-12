#include "int_result_runtime.c"
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"int result owner: %s\n",why);exit(91);}}
static void equal_int(JytValue *value,const char *decimal){JytValue expected=jyt_nil();check(jyt_bigint_parse_decimal(decimal,strlen(decimal),&expected),"test integer");check(value&&jyt_value_is_int(*value)&&jyt_int_compare_any(*value,expected)==0,"exact Int result");jyt_value_release(expected);}
static void invalid(void){
 JytValue left=jyt_string("left original input must survive failed division");JytValue right=jyt_string("right original input must survive failed division");
 for(int i=0;i<20;i++){
  JytFrameCleanup *before=jyt_thread_errors.frames;JytRuntimeRecovery recovery;volatile int returned=0;jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
  if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){JytValue *r=hey_llvm_runtime_core_t1700965192_a2(&left,&right);jyt_llvm_release_value_ptr(r);returned=1;}
  jyt_runtime_recovery_pop(&recovery,returned?0:1);check(!returned&&jyt_thread_errors.count==1&&strstr(jyt_runtime_last_error_message(),"div expects two integers"),"original first error");check(jyt_thread_errors.frames==before,"outer frame");jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
  size_t a=(size_t)jyt_sds_refs(jyt_string_value_data(&left)),b=(size_t)jyt_sds_refs(jyt_string_value_data(&right));if(a!=1||b!=1)fprintf(stderr,"DIV_INPUT_CREDITS left=%zu right=%zu expected=1/1\n",a,b);check(a==1&&b==1,"consumed invalid input credits");
 }
 jyt_value_release(left);jyt_value_release(right);
}
int main(int argc,char **argv){
 check(argc==2,"scenario");jyt_runtime_init();
 if(!strcmp(argv[1],"invalid"))invalid();
 else if(!strcmp(argv[1],"overflow")){JytValue left=jyt_int(LONG_MIN),right=jyt_int(-1);JytValue *r=hey_llvm_runtime_core_t1700965192_a2(&left,&right);equal_int(r,"9223372036854775808");jyt_llvm_release_value_ptr(r);}
 else if(!strcmp(argv[1],"big")){JytValue left=jyt_nil(),right=jyt_int(2);check(jyt_bigint_parse_decimal("18446744073709551616",20,&left),"big input");JytValue *r=hey_llvm_runtime_core_t1700965192_a2(&left,&right);equal_int(r,"9223372036854775808");jyt_value_release(left);equal_int(r,"9223372036854775808");jyt_llvm_release_value_ptr(r);}
 else if(!strcmp(argv[1],"normal")){JytValue left=jyt_int(-7),right=jyt_int(2);JytValue *r=hey_llvm_runtime_core_t1700965192_a2(&left,&right);equal_int(r,"-3");jyt_llvm_release_value_ptr(r);}
 else check(0,"unknown scenario");
 jyt_runtime_shutdown();puts("runtime Int result owners PASS");return 0;
}
