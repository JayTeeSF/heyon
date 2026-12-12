#include "implicit_function_return_runtime.c"
#include "implicit_function_return_symbols.h"
extern JytValue *IMPLICIT_EMPTY(void),*IMPLICIT_OWNED(JytValue*),*IMPLICIT_MIXED(JytValue*,int64_t),*IMPLICIT_CELL(JytValue*,JytValue*),*IMPLICIT_FAILURE(JytValue*,int64_t),*EXPLICIT_FAILURE(JytValue*);
extern JytStr EXPLICIT_BRANCHES(int64_t);
static int failed;
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"implicit return: %s\n",why);failed=1;}}
static void nil_result(JytValue *value){check(value&&value->kind==JYT_NIL,"fresh non-NULL boxed Nil result");jyt_llvm_release_value_ptr(value);}
static void finish(void){check(implicit_sds_born==implicit_sds_dead,"SDS ownership balanced");printf("implicit return %s SDS=%llu/%llu\n",failed?"FAIL":"PASS",implicit_sds_born,implicit_sds_dead);if(failed)_Exit(91);}
__attribute__((constructor))static void exercise(void){
 atexit(finish);jyt_runtime_init();const char text[]="owned\0UTF8:\xc3\xa9 original caller payload retained after return";JytValue *input=jyt_llvm_box_value(jyt_string_from_range(text,sizeof(text)-1)),*other=jyt_llvm_box_value(jyt_string("mutable replacement owns a separate long backing"));JytFrameCleanup *before=jyt_thread_errors.frames;
 for(int i=0;i<100;i++)nil_result(IMPLICIT_EMPTY());
 nil_result(IMPLICIT_OWNED(input));nil_result(IMPLICIT_MIXED(input,0));nil_result(IMPLICIT_CELL(input,other));nil_result(IMPLICIT_FAILURE(input,0));
 JytValue *result=IMPLICIT_MIXED(input,1);check(result&&result->kind==JYT_STRING&&jyt_string_value_length(result)==sizeof(text)-1&&!memcmp(jyt_string_value_data(result),text,sizeof(text)-1),"explicit return branch preserves original Value");jyt_llvm_release_value_ptr(result);
 check(input->kind==JYT_STRING&&jyt_string_value_length(input)==sizeof(text)-1,"borrowed input survives output retirement");result=IMPLICIT_MIXED(input,1);
 JytStr left=EXPLICIT_BRANCHES(1),right=EXPLICIT_BRANCHES(0);check(left.length==4&&!memcmp(jyt_str_data(&left),"left",4)&&right.length==5&&!memcmp(jyt_str_data(&right),"right",5),"explicit typed branches unchanged");jyt_str_release(&left);jyt_str_release(&right);
 for(int mode=0;mode<2;mode++){
  JytValue prefix=jyt_string("caller prefix must survive callee-owned failure cleanup");void *slots[]={&prefix};JytFrameCleanup outer;jyt_frame_cleanup_push(&outer,slots,"V",1);JytFrameCleanup *held=jyt_thread_errors.frames;JytRuntimeRecovery recovery;volatile int returned=0;jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
  if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){JytValue *unexpected=mode?EXPLICIT_FAILURE(input):IMPLICIT_FAILURE(input,1);jyt_llvm_release_value_ptr(unexpected);returned=1;}
  jyt_runtime_recovery_pop(&recovery,returned?0:1);check(!returned&&jyt_thread_errors.count==1&&jyt_runtime_last_failure_kind()==JYT_FAILURE_USER,"failure is terminal with exactly one USER diagnostic");check(strstr(jyt_runtime_last_error_message(),mode?"explicit failure":"implicit failure")!=NULL,"first error unchanged");check(jyt_thread_errors.frames==held&&prefix.kind==JYT_STRING,"caller frame/prefix survives");jyt_runtime_error_silence_pop();jyt_runtime_clear_error();jyt_owned_values_close(&outer);
 }
 check(jyt_thread_errors.frames==before,"all function frames restored");jyt_llvm_release_value_ptr(input);jyt_llvm_release_value_ptr(other);check(result->kind==JYT_STRING&&jyt_string_value_length(result)==sizeof(text)-1&&!memcmp(jyt_string_value_data(result),text,sizeof(text)-1),"owned explicit result after caller inputs retire");jyt_llvm_release_value_ptr(result);
 unsigned long long made=jyt_alloc_shard_total(JYT_SHARD_BOXES_MADE),retired=jyt_alloc_shard_total(JYT_SHARD_BOXES_RETIRED);check(made==retired,"pre-main box credits");fprintf(stderr,"IMPLICIT_PREMAIN_BOXES %llu %llu\n",made,retired);
}
