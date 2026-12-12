#include "precise_index_results_runtime.c"
#include "precise_index_results_symbols.h"
extern JytValue *CALL_INT(JytValue*),*CALL_FLOAT(JytValue*),*CALL_CONDITION(JytValue*);
extern int64_t CALL_BOOL(JytValue*);
extern JytStr CALL_STRING(JytValue*),CALL_ONCE(JytValue*),CALL_ALIAS(JytValue*);
static int failed;
static void check(int ok,const char *message){if(!ok){fprintf(stderr,"precise index: %s\n",message);failed=1;}}
static void invoke(int type,JytValue *key){if(type==0){JytValue *v=CALL_INT(key);jyt_llvm_release_value_ptr(v);}else if(type==1){(void)CALL_BOOL(key);}else if(type==2){JytValue *v=CALL_FLOAT(key);jyt_llvm_release_value_ptr(v);}else{JytStr s=CALL_STRING(key);jyt_str_release(&s);}}
static void fault(int type,JytValue *key,int corrupt){
 unsigned long long s=precise_sds_born-precise_sds_dead,b=precise_big_born-precise_big_dead;JytFrameCleanup *frame=jyt_thread_errors.frames;JytRuntimeRecovery recovery;volatile int returned=0;precise_corrupt=corrupt;
 jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){invoke(type,key);returned=1;}jyt_runtime_recovery_pop(&recovery,returned?0:1);precise_corrupt=0;
 check(!returned&&jyt_thread_errors.count==1,"one managed first failure");check(strstr(jyt_runtime_last_error_message(),corrupt?"return type mismatch":"past the end")!=NULL,"checked payload or index bounds diagnostic");check(jyt_thread_errors.frames==frame,"owner frame restored");jyt_runtime_error_silence_pop();jyt_runtime_clear_error();check(precise_sds_born-precise_sds_dead==s,"SDS recovery cleanup");check(precise_big_born-precise_big_dead==b,"BigInt recovery cleanup");
}
int main(void){jyt_runtime_init();JytValue *zero=jyt_llvm_int_value(0),*one=jyt_llvm_int_value(1),*outside=jyt_llvm_int_value(99);uint64_t limbs[]={1,1};JytValue big=jyt_big_make(limbs,2,0);
 for(int n=0;n<60;n++){
 JytValue *v=CALL_INT(zero);check(v->kind==JYT_INT&&v->as.int_value==1,"SmallInt precise index");jyt_llvm_release_value_ptr(v);v=CALL_INT(one);check(jyt_value_equal_borrowed(*v,big),"BigInt survives array retirement");jyt_llvm_release_value_ptr(v);
 check(CALL_BOOL(zero)==1&&CALL_BOOL(one)==0,"Bool precise index");v=CALL_FLOAT(one);check(v->kind==JYT_FLOAT&&v->as.float_value==2.5,"Float precise index");jyt_llvm_release_value_ptr(v);
 JytStr text=CALL_STRING(one);check(jyt_str_length(&text)==25&&!memcmp(jyt_str_data(&text),"long\0owned counted String",25),"owned counted String survives array retirement");jyt_str_release(&text);
 text=CALL_ALIAS(zero);const char expected[]="alias\0owned counted Stringalias\0owned counted String";check(jyt_str_length(&text)==sizeof(expected)-1&&!memcmp(jyt_str_data(&text),expected,sizeof(expected)-1),"alias selected credits");jyt_str_release(&text);
 v=CALL_CONDITION(zero);check(v->kind==JYT_INT&&v->as.int_value==11,"Bool index within Int result function");jyt_llvm_release_value_ptr(v);v=CALL_CONDITION(one);check(v->kind==JYT_INT&&v->as.int_value==22,"false index condition");jyt_llvm_release_value_ptr(v);
 for(int t=0;t<4;t++){fault(t,outside,0);fault(t,zero,1);}
 }
 JytStr once=CALL_ONCE(zero);jyt_str_release(&once);jyt_value_release(big);jyt_llvm_release_value_ptr(zero);jyt_llvm_release_value_ptr(one);jyt_llvm_release_value_ptr(outside);jyt_runtime_shutdown();check(precise_sds_born==precise_sds_dead,"all SDS retired");check(precise_big_born==precise_big_dead,"all BigInts retired");printf("precise index %s SDS=%llu/%llu BigInt=%llu/%llu\n",failed?"FAIL":"PASS",precise_sds_born,precise_sds_dead,precise_big_born,precise_big_dead);return failed?91:0;}
