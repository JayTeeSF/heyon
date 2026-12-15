#include "implicit_function_return_runtime.c"
#include "implicit_function_return_symbols.h"
extern HeyValue *IMPLICIT_EMPTY(void),*IMPLICIT_OWNED(HeyValue*),*IMPLICIT_MIXED(HeyValue*,int64_t),*IMPLICIT_CELL(HeyValue*,HeyValue*),*IMPLICIT_FAILURE(HeyValue*,int64_t),*EXPLICIT_FAILURE(HeyValue*);
extern HeyStr EXPLICIT_BRANCHES(int64_t);
static int failed;
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"implicit return: %s\n",why);failed=1;}}
static void nil_result(HeyValue *value){check(value&&value->kind==HEY_NIL,"fresh non-NULL boxed Nil result");hey_llvm_release_value_ptr(value);}
static void finish(void){check(implicit_sds_born==implicit_sds_dead,"SDS ownership balanced");printf("implicit return %s SDS=%llu/%llu\n",failed?"FAIL":"PASS",implicit_sds_born,implicit_sds_dead);if(failed)_Exit(91);}
__attribute__((constructor))static void exercise(void){
 atexit(finish);hey_runtime_init();const char text[]="owned\0UTF8:\xc3\xa9 original caller payload retained after return";HeyValue *input=hey_llvm_box_value(hey_string_from_range(text,sizeof(text)-1)),*other=hey_llvm_box_value(hey_string("mutable replacement owns a separate long backing"));HeyFrameCleanup *before=hey_thread_errors.frames;
 for(int i=0;i<100;i++)nil_result(IMPLICIT_EMPTY());
 nil_result(IMPLICIT_OWNED(input));nil_result(IMPLICIT_MIXED(input,0));nil_result(IMPLICIT_CELL(input,other));nil_result(IMPLICIT_FAILURE(input,0));
 HeyValue *result=IMPLICIT_MIXED(input,1);check(result&&result->kind==HEY_STRING&&hey_string_value_length(result)==sizeof(text)-1&&!memcmp(hey_string_value_data(result),text,sizeof(text)-1),"explicit return branch preserves original Value");hey_llvm_release_value_ptr(result);
 check(input->kind==HEY_STRING&&hey_string_value_length(input)==sizeof(text)-1,"borrowed input survives output retirement");result=IMPLICIT_MIXED(input,1);
 HeyStr left=EXPLICIT_BRANCHES(1),right=EXPLICIT_BRANCHES(0);check(left.length==4&&!memcmp(hey_str_data(&left),"left",4)&&right.length==5&&!memcmp(hey_str_data(&right),"right",5),"explicit typed branches unchanged");hey_str_release(&left);hey_str_release(&right);
 for(int mode=0;mode<2;mode++){
  HeyValue prefix=hey_string("caller prefix must survive callee-owned failure cleanup");void *slots[]={&prefix};HeyFrameCleanup outer;hey_frame_cleanup_push(&outer,slots,"V",1);HeyFrameCleanup *held=hey_thread_errors.frames;HeyRuntimeRecovery recovery;volatile int returned=0;hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
  if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){HeyValue *unexpected=mode?EXPLICIT_FAILURE(input):IMPLICIT_FAILURE(input,1);hey_llvm_release_value_ptr(unexpected);returned=1;}
  hey_runtime_recovery_pop(&recovery,returned?0:1);check(!returned&&hey_thread_errors.count==1&&hey_runtime_last_failure_kind()==HEY_FAILURE_USER,"failure is terminal with exactly one USER diagnostic");check(strstr(hey_runtime_last_error_message(),mode?"explicit failure":"implicit failure")!=NULL,"first error unchanged");check(hey_thread_errors.frames==held&&prefix.kind==HEY_STRING,"caller frame/prefix survives");hey_runtime_error_silence_pop();hey_runtime_clear_error();hey_owned_values_close(&outer);
 }
 check(hey_thread_errors.frames==before,"all function frames restored");hey_llvm_release_value_ptr(input);hey_llvm_release_value_ptr(other);check(result->kind==HEY_STRING&&hey_string_value_length(result)==sizeof(text)-1&&!memcmp(hey_string_value_data(result),text,sizeof(text)-1),"owned explicit result after caller inputs retire");hey_llvm_release_value_ptr(result);
 unsigned long long made=hey_alloc_shard_total(HEY_SHARD_BOXES_MADE),retired=hey_alloc_shard_total(HEY_SHARD_BOXES_RETIRED);check(made==retired,"pre-main box credits");fprintf(stderr,"IMPLICIT_PREMAIN_BOXES %llu %llu\n",made,retired);
}
