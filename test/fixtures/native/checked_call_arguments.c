#include "checked_call_arguments_runtime.c"
#include "checked_call_arguments_symbols.h"
extern HeyStr CALL_STATIC(HeyValue*,int64_t),CALL_ALIAS(HeyValue*),CALL_RETIRE(HeyValue*),CALL_REUSE(HeyValue*,HeyValue*);
extern HeyValue *CALL_DYNAMIC(HeyValue*);
extern HeyStr CALL_ENV(HeyValue*),CALL_ENV_NESTED(HeyValue*,HeyValue*),CALL_CELL(HeyValue*,HeyValue*);
#ifdef PUBLIC_BOXED_PARAMETER
extern HeyStr CALL_TARGET(HeyValue*,HeyValue*);
#else
extern HeyStr CALL_TARGET(HeyStr,HeyValue*);
#endif
static int failed;
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"checked binding: %s\n",why);failed=1;}}
static void finish(void){check(binding_sds_born==binding_sds_dead,"balanced backing owners");printf("checked binding %s SDS=%llu/%llu\n",failed?"FAIL":"PASS",binding_sds_born,binding_sds_dead);if(failed)_Exit(91);}
__attribute__((constructor)) static void exercise(void){
 atexit(finish);hey_runtime_init();const char *mode=getenv("HEY_BINDING_CASE");if(!mode)mode="static-good";
 const char text[]="counted\0String payload retained after input retirement";size_t length=sizeof(text)-1;char *bytes=malloc(4096);memcpy(bytes,text,length);
 if(!strcmp(mode,"short")){memcpy(bytes,"short",5);length=5;}if(!strcmp(mode,"long")){memset(bytes,'q',4096);bytes[37]=0;length=4096;}
 int runtime_case=!strncmp(mode,"runtime",7);const char *response="runtime response retains its independent owned String payload";
 if(runtime_case){setenv("HEY_BINDING_PRESENT",response,1);memcpy(bytes,"HEY_BINDING_PRESENT",19);length=19;if(strstr(mode,"nul")){bytes[3]=0;}}
 HeyValue value=hey_string_from_range(bytes,length),borrow_owner=hey_nil();
 if(strstr(mode,"wrong-int")){hey_value_release(value);value=hey_int(7);}else if(strstr(mode,"wrong-bool")){hey_value_release(value);value=hey_bool(1);}else if(strstr(mode,"wrong-float")){hey_value_release(value);value=hey_float(7.5);}else if(strstr(mode,"wrong-nil")){hey_value_release(value);value=hey_nil();}else if(strstr(mode,"wrong-list")){hey_value_release(value);value=hey_json_empty_array();}else if(strstr(mode,"wrong-map")){hey_value_release(value);value=hey_json_empty_object();}else if(strstr(mode,"wrong-borrow")){hey_value_release(value);borrow_owner=hey_string_from_range(bytes,length);value=hey_compiler_node_borrow_handle_create(hey_value_clone(borrow_owner),&borrow_owner);}
 HeyValue *input=hey_llvm_box_value(value),*other=hey_llvm_box_value(hey_string("unrelated caller payload"));HeyValue prefix=hey_string("caller owns this prefix across every argument evaluation and binding failure");void *slots[]={&prefix};HeyFrameCleanup outer;hey_frame_cleanup_push(&outer,slots,"V",1);HeyFrameCleanup *before=hey_thread_errors.frames;
 unsigned long long promotions=atomic_load_explicit(&hey_alloc_stats.node_borrow_promotions,memory_order_relaxed);HeyRuntimeRecovery recovery;volatile int returned=0;HeyStr result=hey_str_empty();HeyValue *boxed=NULL;
 hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
 if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){
  if(!strcmp(mode,"cell"))result=CALL_CELL(input,other);
  else if(!strncmp(mode,"runtime-nested",14))result=CALL_ENV_NESTED(input,other);
  else if(runtime_case)result=CALL_ENV(input);
  else if(!strncmp(mode,"dynamic",7))boxed=CALL_DYNAMIC(input);
  else if(!strcmp(mode,"alias"))result=CALL_ALIAS(input);
  else if(!strcmp(mode,"retire"))result=CALL_RETIRE(input);
  else if(!strcmp(mode,"reuse"))result=CALL_REUSE(input,other);
  else if(!strncmp(mode,"public",6)){
#ifdef PUBLIC_BOXED_PARAMETER
   result=CALL_TARGET(input,other);
#else
   HeyStr argument=hey_str_to_owned(&input->as.str);result=CALL_TARGET(argument,other);hey_str_release(&argument);
#endif
  }else result=CALL_STATIC(input,!strcmp(mode,"early"));
  returned=1;
 }
 hey_runtime_recovery_pop(&recovery,returned?0:1);
 int wrong=strstr(mode,"wrong")!=NULL||!strcmp(mode,"early")||strstr(mode,"nul");check(returned==!wrong,"strict binding outcome");check(hey_thread_errors.frames==before,"frame restoration");check(prefix.kind==HEY_STRING,"caller prefix survives");
 if(wrong){check(hey_thread_errors.count==1,"one first diagnostic");check(strstr(hey_runtime_last_error_message(),!strcmp(mode,"early")?"argument evaluation failed":strstr(mode,"nul")?"embedded NUL":"boxed String")!=NULL,"first failure kind/message");if(!strstr(mode,"nul"))check(hey_runtime_last_failure_kind()==(!strcmp(mode,"early")?HEY_FAILURE_USER:HEY_FAILURE_CONVERSION),"failure category preserved");}
 else check(hey_thread_errors.count==0,"successful binding diagnostics");
 if(runtime_case)check(binding_env_calls==(strstr(mode,"wrong")?0:1),"strict check precedes native Env kernel");
 check(atomic_load_explicit(&hey_alloc_stats.node_borrow_promotions,memory_order_relaxed)==promotions,"borrow handle not promoted");hey_runtime_error_silence_pop();hey_runtime_clear_error();hey_owned_values_close(&outer);hey_llvm_release_value_ptr(input);hey_llvm_release_value_ptr(other);hey_value_release(borrow_owner);
 if(returned){if(runtime_case){memcpy(bytes,response,strlen(response));length=strlen(response);}size_t expected=!strcmp(mode,"alias")?length*2:length;if(boxed){check(boxed->kind==HEY_STRING&&hey_string_value_length(boxed)==expected&&!memcmp(hey_string_value_data(boxed),bytes,length),"owned dynamic result after inputs retire");hey_llvm_release_value_ptr(boxed);}else{check(result.length==expected&&!memcmp(hey_str_data(&result),bytes,length),"owned counted result after inputs retire");if(!strcmp(mode,"alias"))check(!memcmp(hey_str_data(&result)+length,bytes,length),"same input independently checked for both formals");hey_str_release(&result);}}
 free(bytes);unsigned long long made=hey_alloc_shard_total(HEY_SHARD_BOXES_MADE),retired=hey_alloc_shard_total(HEY_SHARD_BOXES_RETIRED);check(made==retired,"pre-main box credits balanced");fprintf(stderr,"BINDING_PREMAIN_BOXES %llu %llu\n",made,retired);
}
