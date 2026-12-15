#include "mutable_parameter_runtime.c"
#include "mutable_parameter_symbols.h"
extern HeyValue *CALL_WIDEN(HeyValue*,HeyValue*),*CALL_BRANCH(HeyValue*,HeyValue*,HeyValue*),*CALL_ONCE(HeyValue*,HeyValue*),*CALL_FAILURE(HeyValue*,HeyValue*),*CALL_INTEGER(HeyValue*,HeyValue*);
static int failed;
static void check(int ok,const char *name){if(!ok){fprintf(stderr,"mutable parameter: %s\n",name);failed=1;}}
int main(void){
 hey_runtime_init();HeyValue original=hey_float(2.5),integer=hey_nil();check(hey_bigint_parse_decimal("9223372036854775808",19,&integer),"integer setup");
 for(int i=0;i<40;i++){
  HeyValue text=hey_string_from_range("a long counted borrowed string\0tail",35);HeyValue *result=CALL_WIDEN(&original,&text);check(result&&hey_value_equal_borrowed(*result,text),"replacement result");hey_llvm_release_value_ptr(result);check(text.kind==HEY_STRING&&hey_string_length(&text)==35,"borrow survives result retirement");
  result=CALL_WIDEN(&original,&text);hey_value_release(text);check(result&&result->kind==HEY_STRING&&hey_string_length(result)==35,"result survives source retirement");hey_llvm_release_value_ptr(result);
  HeyValue replacement=hey_bool(0),no=hey_bool(0),yes=hey_bool(1);result=CALL_BRANCH(&original,&replacement,&no);check(result&&result->kind==HEY_FLOAT&&result->as.float_value==2.5,"unchanged branch input");hey_llvm_release_value_ptr(result);result=CALL_BRANCH(&original,&replacement,&yes);check(result&&result->kind==HEY_BOOL&&!result->as.bool_value,"mutated branch");hey_llvm_release_value_ptr(result);
  result=CALL_INTEGER(&integer,&replacement);check(result&&result->kind==HEY_BOOL,"unbounded original contract retained");hey_llvm_release_value_ptr(result);check(integer.kind==HEY_BIGINT,"borrowed BigInt original survives");
  unsigned long long before=mutable_sds_born-mutable_sds_dead;HeyFrameCleanup *frame=hey_thread_errors.frames;HeyRuntimeRecovery recovery;volatile int returned=0;hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){(void)CALL_FAILURE(&original,&integer);returned=1;}hey_runtime_recovery_pop(&recovery,returned?0:1);check(!returned&&hey_thread_errors.count==1,"one managed failure");check(hey_thread_errors.frames==frame,"frame restored");check(mutable_sds_born-mutable_sds_dead==before,"failure backing balance");hey_runtime_error_silence_pop();hey_runtime_clear_error();
 }
 HeyValue replacement=hey_string("once borrowed replacement remains valid");HeyValue *result=CALL_ONCE(&original,&replacement);check(result&&hey_value_equal_borrowed(*result,replacement),"once result");hey_llvm_release_value_ptr(result);hey_value_release(replacement);hey_value_release(integer);hey_value_release(original);hey_runtime_shutdown();check(mutable_sds_born==mutable_sds_dead,"SDS balanced");check(mutable_big_born==mutable_big_dead,"BigInt balanced");printf("mutable %s SDS=%llu/%llu BigInt=%llu/%llu\n",failed?"FAIL":"PASS",mutable_sds_born,mutable_sds_dead,mutable_big_born,mutable_big_dead);return failed?91:0;
}
