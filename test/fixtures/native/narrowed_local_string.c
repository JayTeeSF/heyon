#include "narrowed_local_string_runtime.c"
#include "narrowed_local_string_symbols.h"
extern JytStr NARROW_PARAMETER(JytValue*),NARROW_ALIAS(JytValue*),NARROW_ITERATOR(JytValue*),NARROW_CELL(JytValue*,JytValue*),NARROW_ONCE(JytValue*);
static int failed;
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"narrowed local: %s\n",why);failed=1;}}
static void finish(void){check(narrow_sds_born==narrow_sds_dead,"balanced SDS backing ownership");printf("narrowed local %s SDS=%llu/%llu\n",failed?"FAIL":"PASS",narrow_sds_born,narrow_sds_dead);if(failed)_Exit(91);}
static void bytes(JytStr result,const char *expected,size_t length){check(result.length==length&&!memcmp(jyt_str_data(&result),expected,length),"counted result bytes");}
static void exercise_value(JytValue value,const char *expected,size_t length){
 JytValue *input=jyt_llvm_box_value(value),*other=jyt_llvm_box_value(jyt_int(99));
 /* Compiler borrow handles cannot be stored in an ordinary array. Their
  * outer-tag exclusion is exercised directly, never by implicit promotion. */
 JytValue *array=NULL;if(value.kind!=HEY_COMPILER_NODE_BORROW){JytValue sequence=jyt_json_empty_array();jyt_json_array_append_take(sequence.as.array_value,jyt_value_clone(*input));array=jyt_llvm_box_value(sequence);}
 unsigned long long promotions=atomic_load_explicit(&jyt_alloc_stats.node_borrow_promotions,memory_order_relaxed);
 JytFrameCleanup *before=jyt_thread_errors.frames;
 JytStr a=NARROW_PARAMETER(input);bytes(a,expected,length);jyt_str_release(&a);
 /* Retiring the result must leave the borrowed input readable. */
 JytStr b=NARROW_ALIAS(input);bytes(b,expected,length);
 JytStr c=jyt_str_empty();if(array){c=NARROW_ITERATOR(array);bytes(c,expected,length);}
 JytStr d=NARROW_CELL(other,input);bytes(d,expected,length);
 JytStr e=NARROW_ONCE(input);bytes(e,expected,length);
 check(jyt_thread_errors.frames==before&&jyt_thread_errors.count==0,"normal frame/diagnostic policy");
 check(atomic_load_explicit(&jyt_alloc_stats.node_borrow_promotions,memory_order_relaxed)==promotions,"borrowed compiler handle never promoted");
 if(array)jyt_llvm_release_value_ptr(array);jyt_llvm_release_value_ptr(input);jyt_llvm_release_value_ptr(other);
 /* Each result owns its bytes after every original input retires. */
 bytes(b,expected,length);if(array)bytes(c,expected,length);bytes(d,expected,length);bytes(e,expected,length);
 jyt_str_release(&b);jyt_str_release(&c);jyt_str_release(&d);jyt_str_release(&e);
}
__attribute__((constructor)) static void exercise(void){
 atexit(finish);jyt_runtime_init();
 if(getenv("HEY_NARROW_FORCE_FAILURE")){
  JytValue *input=jyt_llvm_box_value(jyt_int(7));JytValue prefix=jyt_string("caller owns a long prefix across the strict outer String materialization failure");void *slots[]={&prefix};JytFrameCleanup outer;jyt_frame_cleanup_push(&outer,slots,"V",1);JytFrameCleanup *before=jyt_thread_errors.frames;
  JytRuntimeRecovery recovery;volatile int returned=0;jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
  if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){JytStr result=NARROW_PARAMETER(input);jyt_str_release(&result);returned=1;}
  jyt_runtime_recovery_pop(&recovery,returned?0:1);
  check(!returned&&jyt_thread_errors.count==1&&jyt_runtime_last_failure_kind()==JYT_FAILURE_CONVERSION,"strict outer String guard remains active");check(strstr(jyt_runtime_last_error_message(),"boxed String")!=NULL,"first strict materialization diagnostic");check(jyt_thread_errors.frames==before&&prefix.kind==JYT_STRING,"caller prefix/frame survives failure");jyt_runtime_error_silence_pop();jyt_runtime_clear_error();jyt_owned_values_close(&outer);jyt_llvm_release_value_ptr(input);
 }else{
  const char counted[]="counted\0UTF8:\xc3\xa9 retained payload";char growing[4096];memset(growing,'x',sizeof(growing));growing[203]=0;
  exercise_value(jyt_string(""),"",0);exercise_value(jyt_string("short"),"short",5);exercise_value(jyt_string_from_range(counted,sizeof(counted)-1),counted,sizeof(counted)-1);exercise_value(jyt_string_from_range(growing,sizeof(growing)),growing,sizeof(growing));
  exercise_value(jyt_int(0),"fallback",8);exercise_value(jyt_bool(0),"fallback",8);exercise_value(jyt_nil(),"fallback",8);exercise_value(jyt_float(2.5),"fallback",8);exercise_value(jyt_secret_new_builtin(jyt_string("hidden String")),"fallback",8);
  JytValue owner=jyt_string_from_range(counted,sizeof(counted)-1);JytValue handle=hey_compiler_node_borrow_handle_create(jyt_value_clone(owner),&owner);HeyCompilerNodeBorrowHandleSlot *slot=hey_compiler_node_borrow_handle_slot(&handle);size_t refs=slot->refs;check(!strcmp(jyt_type_name_borrowed(&handle),"compiler_node_borrow"),"outer handle type excludes String branch");exercise_value(jyt_value_clone(handle),"fallback",8);check(slot->refs==refs,"borrowed input credits survive");jyt_value_release(handle);jyt_value_release(owner);
 }
 unsigned long long made=jyt_alloc_shard_total(JYT_SHARD_BOXES_MADE),retired=jyt_alloc_shard_total(JYT_SHARD_BOXES_RETIRED);check(made==retired,"pre-main boxed credits balanced");fprintf(stderr,"NARROW_PREMAIN_BOXES %llu %llu\n",made,retired);
}
