#include "bool_native_runtime.c"
#include "bool_native_symbols.h"
extern int64_t BOOL_QUERY(HeyStr),BOOL_VALUE(HeyValue*),BOOL_AFTER(HeyStr),BOOL_ORDER(HeyStr);
extern HeyStr BOOL_TYPE(HeyStr),BOOL_CONDITION(HeyStr);
extern HeyValue *BOOL_STORAGE(HeyStr);
static int failed;
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"Bool native: %s\n",why);failed=1;}}
static void text_is(HeyStr value,const char *s){check(value.length==strlen(s)&&!memcmp(hey_str_data(&value),s,value.length),"counted text");hey_str_release(&value);}
static void finish(void){check(bool_sds_born==bool_sds_dead,"SDS owners balanced");printf("Bool native %s SDS=%llu/%llu\n",failed?"FAIL":"PASS",bool_sds_born,bool_sds_dead);if(failed)_Exit(91);}
static void failure(HeyStr path,int which,const char *message){
 HeyFrameCleanup *before=hey_thread_errors.frames;HeyRuntimeRecovery recovery;volatile int returned=0;unsigned long calls=bool_core_calls;
 hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
 if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){if(which==1){HeyStr x=BOOL_TYPE(path);hey_str_release(&x);}else if(which==2){HeyValue *x=BOOL_STORAGE(path);hey_llvm_release_value_ptr(x);}else if(which==3)(void)BOOL_AFTER(path);else if(which==4)(void)BOOL_ORDER(path);else(void)BOOL_QUERY(path);returned=1;}
 hey_runtime_recovery_pop(&recovery,returned?0:1);check(!returned&&hey_thread_errors.count==1,"one first failure");check(strstr(hey_runtime_last_error_message(),message)!=NULL,"first diagnostic");check(hey_thread_errors.frames==before,"frame restored");check(bool_core_calls==calls+1,"native owner once");hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
static void value_failure(HeyValue input,const char *message){
 HeyValue *box=hey_llvm_box_value(input);HeyFrameCleanup *before=hey_thread_errors.frames;HeyRuntimeRecovery recovery;volatile int returned=0;unsigned long calls=bool_core_calls;
 hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){(void)BOOL_VALUE(box);returned=1;}hey_runtime_recovery_pop(&recovery,returned?0:1);check(!returned&&hey_thread_errors.count==1,"one original kernel failure");check(strstr(hey_runtime_last_error_message(),message)!=NULL,"original kernel diagnostic");check(hey_thread_errors.frames==before&&bool_core_calls==calls+1,"original kernel restored once");hey_runtime_error_silence_pop();hey_runtime_clear_error();hey_llvm_release_value_ptr(box);
}
__attribute__((constructor)) static void exercise(void){
 atexit(finish);hey_runtime_init();HeyValue prefix=hey_string("owned caller prefix remains valid across every native Bool fault and view");void *slots[]={&prefix};HeyFrameCleanup frame;hey_frame_cleanup_push(&frame,slots,"V",1);
 HeyValue path=hey_string(BOOL_EXISTING_PATH);FILE *f=fopen(hey_string_value_data(&path),"wb");check(f!=NULL,"test file created");if(f)fclose(f);HeyStr view=path.as.str;HeyValue absent=hey_string(BOOL_MISSING_PATH);size_t refs=hey_sds_refs(hey_str_data(&view));
 for(int i=0;i<16;i++){check(BOOL_QUERY(view)==1&&BOOL_QUERY(absent.as.str)==0,"strict native Bool true/false");text_is(BOOL_TYPE(view),"boolean");text_is(BOOL_CONDITION(view),"yes");text_is(BOOL_CONDITION(absent.as.str),"no");HeyValue *stored=BOOL_STORAGE(view);check(stored&&stored->kind==HEY_ARRAY&&stored->as.array_value->count==1&&stored->as.array_value->values[0].kind==HEY_BOOL&&stored->as.array_value->values[0].as.bool_value==1,"fresh Bool box enters List storage");hey_llvm_release_value_ptr(stored);check(hey_sds_refs(hey_str_data(&view))==refs,"borrowed caller path survives");}
 check(BOOL_ORDER(view)==1,"source effects once in order");
 for(int mode=1;mode<=4;mode++){bool_wrong_result=mode;for(int which=0;which<=4;which++)failure(view,which,"expected Bool payload");}bool_wrong_result=0;failure(view,3,"arithmetic: / by zero");
 value_failure(hey_string_from_range("valid\0tail",10),"NUL");value_failure(hey_int(7),"exists expects a path string");value_failure(hey_nil(),"exists expects a path string");value_failure(hey_json_empty_array(),"exists expects a path string");
 HeyValue field=hey_bool(1),owner=hey_string("compiler borrow owner remains ordinary and counted");bool_borrow=hey_compiler_node_borrow_handle_create(hey_value_clone(owner),&field);HeyCompilerNodeBorrowHandleSlot *borrow=hey_compiler_node_borrow_handle_slot(&bool_borrow);size_t held=borrow->refs;unsigned long long promotions=atomic_load_explicit(&hey_alloc_stats.node_borrow_promotions,memory_order_relaxed);bool_wrong_result=5;
 check(BOOL_QUERY(view)==1,"strict helper preserves compiler Bool view");text_is(BOOL_TYPE(view),"boolean");HeyValue *stored=BOOL_STORAGE(view);check(stored->kind==HEY_ARRAY&&stored->as.array_value->values[0].kind==HEY_BOOL,"view scalar freshly boxed before storage");hey_llvm_release_value_ptr(stored);check(borrow->refs==held,"view handle alias restored");
 HeyValue list=hey_json_empty_array();HeyRuntimeRecovery recovery;HeyFrameCleanup *before=hey_thread_errors.frames;volatile int returned=0;hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){hey_json_array_append_take(list.as.array_value,hey_value_clone(bool_borrow));returned=1;}hey_runtime_recovery_pop(&recovery,returned?0:1);check(!returned&&hey_thread_errors.count==1,"raw borrowed Bool storage remains refused");check(strstr(hey_runtime_last_error_message(),"compiler-node borrow cannot be stored in an array")!=NULL,"raw storage first diagnostic");check(hey_thread_errors.frames==before&&borrow->refs==held,"raw borrow rejection restores exact credits");hey_runtime_error_silence_pop();hey_runtime_clear_error();hey_value_release(list);
 check(atomic_load_explicit(&hey_alloc_stats.node_borrow_promotions,memory_order_relaxed)==promotions,"view never promotes compiler handle");bool_wrong_result=0;hey_value_release(bool_borrow);bool_borrow=hey_nil();hey_value_release(owner);hey_value_release(path);hey_value_release(absent);hey_owned_values_close(&frame);
 unsigned long long made=hey_alloc_shard_total(HEY_SHARD_BOXES_MADE),retired=hey_alloc_shard_total(HEY_SHARD_BOXES_RETIRED);check(made==retired,"pre-main boxes balanced");fprintf(stderr,"BOOL_PREMAIN_BOXES %llu %llu\n",made,retired);
}
