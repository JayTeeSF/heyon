/* Deliberately replaces one emitted callee to exercise the erased ABI guard.
 * This is a negative test instrument, never a compiler/product implementation. */
#include "scalar_callable_results_runtime.c"
#include "scalar_callable_results_symbols.h"
extern HeyValue *IMPORTED_BOOL_INVOKE(HeyValue*);
static int mode,failed;
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"erased Bool: %s\n",why);failed=1;}}
HeyValue *scalar_test_erased_bool(HeyValue *input){
 if(mode==2)return hey_llvm_box_value(hey_int(77));
 if(mode==3){HeyRuntimeRecovery recovery;hey_runtime_recovery_push(&recovery);if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0)hey_runtime_error("injected erased Bool null failure");hey_runtime_recovery_pop(&recovery,1);return NULL;}
 return hey_llvm_value_clone_ptr(input);
}
static void fault(HeyValue *input,int selected){
 mode=selected;HeyFrameCleanup *before=hey_thread_errors.frames;HeyRuntimeRecovery recovery;volatile int returned=0;hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
 if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){HeyValue *result=IMPORTED_BOOL_INVOKE(input);if(result)hey_llvm_release_value_ptr(result);returned=1;}
 hey_runtime_recovery_pop(&recovery,returned?0:1);check(!returned&&hey_thread_errors.count==1,"wrong boxed payload cannot escape the strict entry");check(strstr(hey_runtime_last_error_message(),selected==2?"expected Bool payload":"injected erased Bool null failure")!=NULL,"first diagnostic preserved");check(hey_thread_errors.frames==before,"erased failure restores owner frames");hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
static void finish(void){check(ref_sds_born==ref_sds_dead,"SDS credits balanced");check(ref_callable_born==ref_callable_dead,"callable credits balanced");printf("erased Bool oracle %s SDS=%llu/%llu Callable=%llu/%llu\n",failed?"FAIL":"PASS",ref_sds_born,ref_sds_dead,ref_callable_born,ref_callable_dead);fflush(stdout);if(failed)_Exit(91);}
__attribute__((constructor)) static void exercise(void){
 atexit(finish);hey_runtime_init();HeyValue yes=hey_bool(1),owner=hey_string("erased Bool borrow owner remains unpromoted"),handle=hey_compiler_node_borrow_handle_create(hey_value_clone(owner),&yes);HeyCompilerNodeBorrowHandleSlot *slot=hey_compiler_node_borrow_handle_slot(&handle);size_t refs=slot->refs;unsigned long long promotions=atomic_load_explicit(&hey_alloc_stats.node_borrow_promotions,memory_order_relaxed);
 for(int selected=0;selected<2;selected++){mode=selected;HeyValue *result=IMPORTED_BOOL_INVOKE(selected?&handle:&yes);check(result&&result->kind==HEY_BOOL&&result->as.bool_value,"strict view produces fresh ordinary Bool box");if(result&&result->kind==HEY_BOOL){HeyValue stored=hey_json_push(hey_json_array_new_values(0,NULL),hey_value_clone(*result));check(stored.kind==HEY_ARRAY&&stored.as.array_value->values[0].kind==HEY_BOOL,"fresh checked Bool is storable");hey_value_release(stored);}if(result)hey_llvm_release_value_ptr(result);}
 check(slot->refs==refs&&atomic_load_explicit(&hey_alloc_stats.node_borrow_promotions,memory_order_relaxed)==promotions,"incoming borrow is preserved without promotion");fault(&yes,2);fault(&yes,3);hey_value_release(handle);hey_value_release(owner);
 unsigned long long made=hey_alloc_shard_total(HEY_SHARD_BOXES_MADE),dead=hey_alloc_shard_total(HEY_SHARD_BOXES_RETIRED);check(made==dead,"Box credits balanced");fprintf(stderr,"ERASED_BOOL_PREMAIN_BOXES %llu %llu\n",made,dead);
}
