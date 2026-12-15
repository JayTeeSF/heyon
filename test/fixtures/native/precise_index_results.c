#include "precise_index_results_runtime.c"
#include "precise_index_results_symbols.h"
extern HeyValue *CALL_INT(HeyValue*),*CALL_FLOAT(HeyValue*),*CALL_CONDITION(HeyValue*);
extern int64_t CALL_BOOL(HeyValue*);
extern HeyStr CALL_STRING(HeyValue*),CALL_ONCE(HeyValue*),CALL_ALIAS(HeyValue*);
static int failed;
static void check(int ok,const char *message){if(!ok){fprintf(stderr,"precise index: %s\n",message);failed=1;}}
static void invoke(int type,HeyValue *key){if(type==0){HeyValue *v=CALL_INT(key);hey_llvm_release_value_ptr(v);}else if(type==1){(void)CALL_BOOL(key);}else if(type==2){HeyValue *v=CALL_FLOAT(key);hey_llvm_release_value_ptr(v);}else{HeyStr s=CALL_STRING(key);hey_str_release(&s);}}
static void fault(int type,HeyValue *key,int corrupt){
 unsigned long long s=precise_sds_born-precise_sds_dead,b=precise_big_born-precise_big_dead;HeyFrameCleanup *frame=hey_thread_errors.frames;HeyRuntimeRecovery recovery;volatile int returned=0;precise_corrupt=corrupt;
 hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){invoke(type,key);returned=1;}hey_runtime_recovery_pop(&recovery,returned?0:1);precise_corrupt=0;
 check(!returned&&hey_thread_errors.count==1,"one managed first failure");check(strstr(hey_runtime_last_error_message(),corrupt?"return type mismatch":"past the end")!=NULL,"checked payload or index bounds diagnostic");check(hey_thread_errors.frames==frame,"owner frame restored");hey_runtime_error_silence_pop();hey_runtime_clear_error();check(precise_sds_born-precise_sds_dead==s,"SDS recovery cleanup");check(precise_big_born-precise_big_dead==b,"BigInt recovery cleanup");
}
int main(void){hey_runtime_init();HeyValue *zero=hey_llvm_int_value(0),*one=hey_llvm_int_value(1),*outside=hey_llvm_int_value(99);uint64_t limbs[]={1,1};HeyValue big=hey_big_make(limbs,2,0);
 for(int n=0;n<60;n++){
 HeyValue *v=CALL_INT(zero);check(v->kind==HEY_INT&&v->as.int_value==1,"SmallInt precise index");hey_llvm_release_value_ptr(v);v=CALL_INT(one);check(hey_value_equal_borrowed(*v,big),"BigInt survives array retirement");hey_llvm_release_value_ptr(v);
 check(CALL_BOOL(zero)==1&&CALL_BOOL(one)==0,"Bool precise index");v=CALL_FLOAT(one);check(v->kind==HEY_FLOAT&&v->as.float_value==2.5,"Float precise index");hey_llvm_release_value_ptr(v);
 HeyStr text=CALL_STRING(one);check(hey_str_length(&text)==25&&!memcmp(hey_str_data(&text),"long\0owned counted String",25),"owned counted String survives array retirement");hey_str_release(&text);
 text=CALL_ALIAS(zero);const char expected[]="alias\0owned counted Stringalias\0owned counted String";check(hey_str_length(&text)==sizeof(expected)-1&&!memcmp(hey_str_data(&text),expected,sizeof(expected)-1),"alias selected credits");hey_str_release(&text);
 v=CALL_CONDITION(zero);check(v->kind==HEY_INT&&v->as.int_value==11,"Bool index within Int result function");hey_llvm_release_value_ptr(v);v=CALL_CONDITION(one);check(v->kind==HEY_INT&&v->as.int_value==22,"false index condition");hey_llvm_release_value_ptr(v);
 for(int t=0;t<4;t++){fault(t,outside,0);fault(t,zero,1);}
 }
 HeyStr once=CALL_ONCE(zero);hey_str_release(&once);hey_value_release(big);hey_llvm_release_value_ptr(zero);hey_llvm_release_value_ptr(one);hey_llvm_release_value_ptr(outside);hey_runtime_shutdown();check(precise_sds_born==precise_sds_dead,"all SDS retired");check(precise_big_born==precise_big_dead,"all BigInts retired");printf("precise index %s SDS=%llu/%llu BigInt=%llu/%llu\n",failed?"FAIL":"PASS",precise_sds_born,precise_sds_dead,precise_big_born,precise_big_dead);return failed?91:0;}
