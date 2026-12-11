#include "narrowed_local_string_runtime.c"
#include "narrowed_local_string_symbols.h"
extern HeyStr NARROW_PARAMETER(HeyValue*),NARROW_ALIAS(HeyValue*),NARROW_ITERATOR(HeyValue*),NARROW_CELL(HeyValue*,HeyValue*),NARROW_ONCE(HeyValue*);
static int failed;
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"narrowed local: %s\n",why);failed=1;}}
static void finish(void){check(narrow_sds_born==narrow_sds_dead,"balanced SDS backing ownership");printf("narrowed local %s SDS=%llu/%llu\n",failed?"FAIL":"PASS",narrow_sds_born,narrow_sds_dead);if(failed)_Exit(91);}
static void bytes(HeyStr result,const char *expected,size_t length){check(result.length==length&&!memcmp(hey_str_data(&result),expected,length),"counted result bytes");}
static void exercise_value(HeyValue value,const char *expected,size_t length){
 HeyValue *input=hey_llvm_box_value(value),*other=hey_llvm_box_value(hey_int(99));
 /* Compiler borrow handles cannot be stored in an ordinary array. Their
  * outer-tag exclusion is exercised directly, never by implicit promotion. */
 HeyValue *array=NULL;if(value.kind!=HEY_COMPILER_NODE_BORROW){HeyValue sequence=hey_json_empty_array();hey_json_array_append_take(sequence.as.array_value,hey_value_clone(*input));array=hey_llvm_box_value(sequence);}
 unsigned long long promotions=atomic_load_explicit(&hey_alloc_stats.node_borrow_promotions,memory_order_relaxed);
 HeyFrameCleanup *before=hey_thread_errors.frames;
 HeyStr a=NARROW_PARAMETER(input);bytes(a,expected,length);hey_str_release(&a);
 /* Retiring the result must leave the borrowed input readable. */
 HeyStr b=NARROW_ALIAS(input);bytes(b,expected,length);
 HeyStr c=hey_str_empty();if(array){c=NARROW_ITERATOR(array);bytes(c,expected,length);}
 HeyStr d=NARROW_CELL(other,input);bytes(d,expected,length);
 HeyStr e=NARROW_ONCE(input);bytes(e,expected,length);
 check(hey_thread_errors.frames==before&&hey_thread_errors.count==0,"normal frame/diagnostic policy");
 check(atomic_load_explicit(&hey_alloc_stats.node_borrow_promotions,memory_order_relaxed)==promotions,"borrowed compiler handle never promoted");
 if(array)hey_llvm_release_value_ptr(array);hey_llvm_release_value_ptr(input);hey_llvm_release_value_ptr(other);
 /* Each result owns its bytes after every original input retires. */
 bytes(b,expected,length);if(array)bytes(c,expected,length);bytes(d,expected,length);bytes(e,expected,length);
 hey_str_release(&b);hey_str_release(&c);hey_str_release(&d);hey_str_release(&e);
}
__attribute__((constructor)) static void exercise(void){
 atexit(finish);hey_runtime_init();
 if(getenv("HEY_NARROW_FORCE_FAILURE")){
  HeyValue *input=hey_llvm_box_value(hey_int(7));HeyValue prefix=hey_string("caller owns a long prefix across the strict outer String materialization failure");void *slots[]={&prefix};HeyFrameCleanup outer;hey_frame_cleanup_push(&outer,slots,"V",1);HeyFrameCleanup *before=hey_thread_errors.frames;
  HeyRuntimeRecovery recovery;volatile int returned=0;hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
  if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){HeyStr result=NARROW_PARAMETER(input);hey_str_release(&result);returned=1;}
  hey_runtime_recovery_pop(&recovery,returned?0:1);
  check(!returned&&hey_thread_errors.count==1&&hey_runtime_last_failure_kind()==HEY_FAILURE_CONVERSION,"strict outer String guard remains active");check(strstr(hey_runtime_last_error_message(),"boxed String")!=NULL,"first strict materialization diagnostic");check(hey_thread_errors.frames==before&&prefix.kind==HEY_STRING,"caller prefix/frame survives failure");hey_runtime_error_silence_pop();hey_runtime_clear_error();hey_owned_values_close(&outer);hey_llvm_release_value_ptr(input);
 }else{
  const char counted[]="counted\0UTF8:\xc3\xa9 retained payload";char growing[4096];memset(growing,'x',sizeof(growing));growing[203]=0;
  exercise_value(hey_string(""),"",0);exercise_value(hey_string("short"),"short",5);exercise_value(hey_string_from_range(counted,sizeof(counted)-1),counted,sizeof(counted)-1);exercise_value(hey_string_from_range(growing,sizeof(growing)),growing,sizeof(growing));
  exercise_value(hey_int(0),"fallback",8);exercise_value(hey_bool(0),"fallback",8);exercise_value(hey_nil(),"fallback",8);exercise_value(hey_float(2.5),"fallback",8);exercise_value(hey_secret_new_builtin(hey_string("hidden String")),"fallback",8);
  HeyValue owner=hey_string_from_range(counted,sizeof(counted)-1);HeyValue handle=hey_compiler_node_borrow_handle_create(hey_value_clone(owner),&owner);HeyCompilerNodeBorrowHandleSlot *slot=hey_compiler_node_borrow_handle_slot(&handle);size_t refs=slot->refs;check(!strcmp(hey_type_name_borrowed(&handle),"compiler_node_borrow"),"outer handle type excludes String branch");exercise_value(hey_value_clone(handle),"fallback",8);check(slot->refs==refs,"borrowed input credits survive");hey_value_release(handle);hey_value_release(owner);
 }
 unsigned long long made=hey_alloc_shard_total(HEY_SHARD_BOXES_MADE),retired=hey_alloc_shard_total(HEY_SHARD_BOXES_RETIRED);check(made==retired,"pre-main boxed credits balanced");fprintf(stderr,"NARROW_PREMAIN_BOXES %llu %llu\n",made,retired);
}
