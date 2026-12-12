#include "bool_native_runtime.c"
#include "bool_native_symbols.h"
extern int64_t BOOL_QUERY(JytStr),BOOL_VALUE(JytValue*),BOOL_AFTER(JytStr),BOOL_ORDER(JytStr);
extern JytStr BOOL_TYPE(JytStr),BOOL_CONDITION(JytStr);
extern JytValue *BOOL_STORAGE(JytStr);
static int failed;
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"Bool native: %s\n",why);failed=1;}}
static void text_is(JytStr value,const char *s){check(value.length==strlen(s)&&!memcmp(jyt_str_data(&value),s,value.length),"counted text");jyt_str_release(&value);}
static void finish(void){check(bool_sds_born==bool_sds_dead,"SDS owners balanced");printf("Bool native %s SDS=%llu/%llu\n",failed?"FAIL":"PASS",bool_sds_born,bool_sds_dead);if(failed)_Exit(91);}
static void failure(JytStr path,int which,const char *message){
 JytFrameCleanup *before=jyt_thread_errors.frames;JytRuntimeRecovery recovery;volatile int returned=0;unsigned long calls=bool_core_calls;
 jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
 if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){if(which==1){JytStr x=BOOL_TYPE(path);jyt_str_release(&x);}else if(which==2){JytValue *x=BOOL_STORAGE(path);jyt_llvm_release_value_ptr(x);}else if(which==3)(void)BOOL_AFTER(path);else if(which==4)(void)BOOL_ORDER(path);else(void)BOOL_QUERY(path);returned=1;}
 jyt_runtime_recovery_pop(&recovery,returned?0:1);check(!returned&&jyt_thread_errors.count==1,"one first failure");check(strstr(jyt_runtime_last_error_message(),message)!=NULL,"first diagnostic");check(jyt_thread_errors.frames==before,"frame restored");check(bool_core_calls==calls+1,"native owner once");jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
}
static void value_failure(JytValue input,const char *message){
 JytValue *box=jyt_llvm_box_value(input);JytFrameCleanup *before=jyt_thread_errors.frames;JytRuntimeRecovery recovery;volatile int returned=0;unsigned long calls=bool_core_calls;
 jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){(void)BOOL_VALUE(box);returned=1;}jyt_runtime_recovery_pop(&recovery,returned?0:1);check(!returned&&jyt_thread_errors.count==1,"one original kernel failure");check(strstr(jyt_runtime_last_error_message(),message)!=NULL,"original kernel diagnostic");check(jyt_thread_errors.frames==before&&bool_core_calls==calls+1,"original kernel restored once");jyt_runtime_error_silence_pop();jyt_runtime_clear_error();jyt_llvm_release_value_ptr(box);
}
__attribute__((constructor)) static void exercise(void){
 atexit(finish);jyt_runtime_init();JytValue prefix=jyt_string("owned caller prefix remains valid across every native Bool fault and view");void *slots[]={&prefix};JytFrameCleanup frame;jyt_frame_cleanup_push(&frame,slots,"V",1);
 JytValue path=jyt_string(BOOL_EXISTING_PATH);FILE *f=fopen(jyt_string_value_data(&path),"wb");check(f!=NULL,"test file created");if(f)fclose(f);JytStr view=path.as.str;JytValue absent=jyt_string(BOOL_MISSING_PATH);size_t refs=jyt_sds_refs(jyt_str_data(&view));
 for(int i=0;i<16;i++){check(BOOL_QUERY(view)==1&&BOOL_QUERY(absent.as.str)==0,"strict native Bool true/false");text_is(BOOL_TYPE(view),"boolean");text_is(BOOL_CONDITION(view),"yes");text_is(BOOL_CONDITION(absent.as.str),"no");JytValue *stored=BOOL_STORAGE(view);check(stored&&stored->kind==JYT_ARRAY&&stored->as.array_value->count==1&&stored->as.array_value->values[0].kind==JYT_BOOL&&stored->as.array_value->values[0].as.bool_value==1,"fresh Bool box enters List storage");jyt_llvm_release_value_ptr(stored);check(jyt_sds_refs(jyt_str_data(&view))==refs,"borrowed caller path survives");}
 check(BOOL_ORDER(view)==1,"source effects once in order");
 for(int mode=1;mode<=4;mode++){bool_wrong_result=mode;for(int which=0;which<=4;which++)failure(view,which,"expected Bool payload");}bool_wrong_result=0;failure(view,3,"arithmetic: / by zero");
 value_failure(jyt_string_from_range("valid\0tail",10),"NUL");value_failure(jyt_int(7),"exists expects a path string");value_failure(jyt_nil(),"exists expects a path string");value_failure(jyt_json_empty_array(),"exists expects a path string");
 JytValue field=jyt_bool(1),owner=jyt_string("compiler borrow owner remains ordinary and counted");bool_borrow=hey_compiler_node_borrow_handle_create(jyt_value_clone(owner),&field);HeyCompilerNodeBorrowHandleSlot *borrow=hey_compiler_node_borrow_handle_slot(&bool_borrow);size_t held=borrow->refs;unsigned long long promotions=atomic_load_explicit(&jyt_alloc_stats.node_borrow_promotions,memory_order_relaxed);bool_wrong_result=5;
 check(BOOL_QUERY(view)==1,"strict helper preserves compiler Bool view");text_is(BOOL_TYPE(view),"boolean");JytValue *stored=BOOL_STORAGE(view);check(stored->kind==JYT_ARRAY&&stored->as.array_value->values[0].kind==JYT_BOOL,"view scalar freshly boxed before storage");jyt_llvm_release_value_ptr(stored);check(borrow->refs==held,"view handle alias restored");
 JytValue list=jyt_json_empty_array();JytRuntimeRecovery recovery;JytFrameCleanup *before=jyt_thread_errors.frames;volatile int returned=0;jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){jyt_json_array_append_take(list.as.array_value,jyt_value_clone(bool_borrow));returned=1;}jyt_runtime_recovery_pop(&recovery,returned?0:1);check(!returned&&jyt_thread_errors.count==1,"raw borrowed Bool storage remains refused");check(strstr(jyt_runtime_last_error_message(),"compiler-node borrow cannot be stored in an array")!=NULL,"raw storage first diagnostic");check(jyt_thread_errors.frames==before&&borrow->refs==held,"raw borrow rejection restores exact credits");jyt_runtime_error_silence_pop();jyt_runtime_clear_error();jyt_value_release(list);
 check(atomic_load_explicit(&jyt_alloc_stats.node_borrow_promotions,memory_order_relaxed)==promotions,"view never promotes compiler handle");bool_wrong_result=0;jyt_value_release(bool_borrow);bool_borrow=jyt_nil();jyt_value_release(owner);jyt_value_release(path);jyt_value_release(absent);jyt_owned_values_close(&frame);
 unsigned long long made=jyt_alloc_shard_total(JYT_SHARD_BOXES_MADE),retired=jyt_alloc_shard_total(JYT_SHARD_BOXES_RETIRED);check(made==retired,"pre-main boxes balanced");fprintf(stderr,"BOOL_PREMAIN_BOXES %llu %llu\n",made,retired);
}
