#include "zeroarg_native_runtime.c"
#include "zeroarg_native_symbols.h"
extern JytStr ZERO_EXE(void),ZERO_TYPE(void),ZERO_AFTER(void),ZERO_DIRECT(void),ZERO_BASE(JytValue*);
static int failed;
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"zeroarg native: %s\n",why);failed=1;}}
static void text_is(JytStr value,const char *bytes,size_t length){check(value.length==length&&!memcmp(jyt_str_data(&value),bytes,length),"counted result bytes");}
static void finish(void){check(zero_sds_born==zero_sds_dead,"SDS owners balanced");printf("zeroarg native %s SDS=%llu/%llu\n",failed?"FAIL":"PASS",zero_sds_born,zero_sds_dead);if(failed)_Exit(91);}
static void zero_failure(int which,const char *message){
 JytFrameCleanup *before=jyt_thread_errors.frames;JytRuntimeRecovery recovery;volatile int returned=0;unsigned long calls=zero_core_calls;
 jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
 if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){JytStr out=which==0?ZERO_EXE():which==1?ZERO_TYPE():which==3?ZERO_DIRECT():ZERO_AFTER();jyt_str_release(&out);returned=1;}
 jyt_runtime_recovery_pop(&recovery,returned?0:1);check(!returned&&jyt_thread_errors.count==1,"one first zeroarg failure");check(strstr(jyt_runtime_last_error_message(),message)!=NULL,"zeroarg first diagnostic");check(jyt_thread_errors.frames==before,"zeroarg frame restored");check(zero_core_calls==calls+1,"zeroarg effect once before failure");jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
}
static void base_success(const char *path,size_t length,const char *expected,size_t expected_length){
 JytValue *input=jyt_llvm_box_value(jyt_string_from_range(path,length));size_t before=input->kind==JYT_STRING&&jyt_str_class(&input->as.str)==JYT_STR_OWNED?jyt_sds_refs(jyt_str_data(&input->as.str)):0;unsigned long calls=basename_core_calls;
 JytStr out=ZERO_BASE(input);check(basename_core_calls==calls+1,"basename effect once");if(before)check(jyt_sds_refs(jyt_str_data(&input->as.str))==before,"borrowed input alias survives");jyt_llvm_release_value_ptr(input);text_is(out,expected,expected_length);JytStr alias=jyt_str_to_owned(&out);jyt_str_release(&out);text_is(alias,expected,expected_length);jyt_str_release(&alias);
}
static void base_failure(JytValue input,const char *message){
 JytValue *box=jyt_llvm_box_value(input);JytFrameCleanup *before=jyt_thread_errors.frames;JytRuntimeRecovery recovery;volatile int returned=0;unsigned long calls=basename_core_calls;unsigned long long promotions=atomic_load_explicit(&jyt_alloc_stats.node_borrow_promotions,memory_order_relaxed);
 jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){JytStr out=ZERO_BASE(box);jyt_str_release(&out);returned=1;}jyt_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&jyt_thread_errors.count==1,"one first basename failure");check(strstr(jyt_runtime_last_error_message(),message)!=NULL,"basename first diagnostic");check(jyt_thread_errors.frames==before,"basename frame restored");check(basename_core_calls==calls+1,"basename enters actual owner once");check(atomic_load_explicit(&jyt_alloc_stats.node_borrow_promotions,memory_order_relaxed)==promotions,"compiler handle not promoted");jyt_runtime_error_silence_pop();jyt_runtime_clear_error();jyt_llvm_release_value_ptr(box);
}
__attribute__((constructor)) static void exercise(void){
 atexit(finish);jyt_runtime_init();JytValue prefix=jyt_string("caller owns this long prefix across every zeroarg and basename error");void *slots[]={&prefix};JytFrameCleanup frame;jyt_frame_cleanup_push(&frame,slots,"V",1);
 for(int i=0;i<32;i++){unsigned long calls=zero_core_calls;JytStr out=ZERO_EXE();check(zero_core_calls==calls+1,"zeroarg source call once");JytValue expected=jyt_env_executable_path_builtin();text_is(out,jyt_string_value_data(&expected),jyt_string_value_length(&expected));jyt_value_release(expected);JytStr alias=jyt_str_to_owned(&out);jyt_str_release(&out);check(alias.length>0,"owned executable result remains live");jyt_str_release(&alias);out=ZERO_TYPE();text_is(out,"string",6);jyt_str_release(&out);out=ZERO_DIRECT();text_is(out,"string",6);jyt_str_release(&out);}
 zero_wrong_result=2;JytStr out=ZERO_EXE();text_is(out,"owned\0result",12);jyt_str_release(&out);zero_wrong_result=3;out=ZERO_EXE();check(out.length==4096&&jyt_str_data(&out)[31]==0&&jyt_str_data(&out)[4095]=='q',"long counted synthetic transport");jyt_str_release(&out);zero_wrong_result=0;
 for(int i=0;i<16;i++){zero_wrong_result=1;zero_failure(0,"boxed String");zero_failure(1,"boxed String");zero_failure(3,"boxed String");zero_wrong_result=0;zero_failure(2,"arithmetic: / by zero");check(prefix.kind==JYT_STRING,"caller prefix survives failure");}
 base_success("",0,"",0);base_success("/",1,"",0);base_success("plain",5,"plain",5);base_success("a/b/leaf",8,"leaf",4);char long_path[4096];memset(long_path,'p',sizeof(long_path));long_path[17]='/';base_success(long_path,sizeof(long_path),long_path+18,sizeof(long_path)-18);
 for(int i=0;i<16;i++){base_failure(jyt_string_from_range("valid-prefix\0bad-tail",21),"NUL");base_failure(jyt_int(7),"basename expects a path string");base_failure(jyt_nil(),"basename expects a path string");base_failure(jyt_json_empty_array(),"basename expects a path string");}
 JytValue owner=jyt_string("compiler node borrowed owner remains live and is never a path");JytValue handle=hey_compiler_node_borrow_handle_create(jyt_value_clone(owner),&owner);HeyCompilerNodeBorrowHandleSlot *borrow=hey_compiler_node_borrow_handle_slot(&handle);size_t refs=borrow->refs;base_failure(jyt_value_clone(handle),"basename expects a path string");check(borrow->refs==refs,"compiler handle caller alias retains exactly one credit");jyt_value_release(handle);jyt_value_release(owner);
 jyt_owned_values_close(&frame);unsigned long long made=jyt_alloc_shard_total(JYT_SHARD_BOXES_MADE),retired=jyt_alloc_shard_total(JYT_SHARD_BOXES_RETIRED);check(made==retired,"pre-main boxes balanced");fprintf(stderr,"ZEROARG_PREMAIN_BOXES %llu %llu\n",made,retired);
}
