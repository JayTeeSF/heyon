#include "mutable_parameter_runtime.c"
#include "mutable_parameter_symbols.h"
extern JytValue *CALL_WIDEN(JytValue*,JytValue*),*CALL_BRANCH(JytValue*,JytValue*,JytValue*),*CALL_ONCE(JytValue*,JytValue*),*CALL_FAILURE(JytValue*,JytValue*),*CALL_INTEGER(JytValue*,JytValue*);
static int failed;
static void check(int ok,const char *name){if(!ok){fprintf(stderr,"mutable parameter: %s\n",name);failed=1;}}
int main(void){
 jyt_runtime_init();JytValue original=jyt_float(2.5),integer=jyt_nil();check(jyt_bigint_parse_decimal("9223372036854775808",19,&integer),"integer setup");
 for(int i=0;i<40;i++){
  JytValue text=jyt_string_from_range("a long counted borrowed string\0tail",35);JytValue *result=CALL_WIDEN(&original,&text);check(result&&jyt_value_equal_borrowed(*result,text),"replacement result");jyt_llvm_release_value_ptr(result);check(text.kind==JYT_STRING&&jyt_string_length(&text)==35,"borrow survives result retirement");
  result=CALL_WIDEN(&original,&text);jyt_value_release(text);check(result&&result->kind==JYT_STRING&&jyt_string_length(result)==35,"result survives source retirement");jyt_llvm_release_value_ptr(result);
  JytValue replacement=jyt_bool(0),no=jyt_bool(0),yes=jyt_bool(1);result=CALL_BRANCH(&original,&replacement,&no);check(result&&result->kind==JYT_FLOAT&&result->as.float_value==2.5,"unchanged branch input");jyt_llvm_release_value_ptr(result);result=CALL_BRANCH(&original,&replacement,&yes);check(result&&result->kind==JYT_BOOL&&!result->as.bool_value,"mutated branch");jyt_llvm_release_value_ptr(result);
  result=CALL_INTEGER(&integer,&replacement);check(result&&result->kind==JYT_BOOL,"unbounded original contract retained");jyt_llvm_release_value_ptr(result);check(integer.kind==JYT_BIGINT,"borrowed BigInt original survives");
  unsigned long long before=mutable_sds_born-mutable_sds_dead;JytFrameCleanup *frame=jyt_thread_errors.frames;JytRuntimeRecovery recovery;volatile int returned=0;jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){(void)CALL_FAILURE(&original,&integer);returned=1;}jyt_runtime_recovery_pop(&recovery,returned?0:1);check(!returned&&jyt_thread_errors.count==1,"one managed failure");check(jyt_thread_errors.frames==frame,"frame restored");check(mutable_sds_born-mutable_sds_dead==before,"failure backing balance");jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
 }
 JytValue replacement=jyt_string("once borrowed replacement remains valid");JytValue *result=CALL_ONCE(&original,&replacement);check(result&&jyt_value_equal_borrowed(*result,replacement),"once result");jyt_llvm_release_value_ptr(result);jyt_value_release(replacement);jyt_value_release(integer);jyt_value_release(original);jyt_runtime_shutdown();check(mutable_sds_born==mutable_sds_dead,"SDS balanced");check(mutable_big_born==mutable_big_dead,"BigInt balanced");printf("mutable %s SDS=%llu/%llu BigInt=%llu/%llu\n",failed?"FAIL":"PASS",mutable_sds_born,mutable_sds_dead,mutable_big_born,mutable_big_dead);return failed?91:0;
}
