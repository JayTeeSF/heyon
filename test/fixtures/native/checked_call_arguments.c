#include "checked_call_arguments_runtime.c"
#include "checked_call_arguments_symbols.h"
extern JytStr CALL_STATIC(JytValue*,int64_t),CALL_ALIAS(JytValue*),CALL_RETIRE(JytValue*),CALL_REUSE(JytValue*,JytValue*);
extern JytValue *CALL_DYNAMIC(JytValue*);
extern JytStr CALL_ENV(JytValue*),CALL_ENV_NESTED(JytValue*,JytValue*),CALL_CELL(JytValue*,JytValue*);
#ifdef PUBLIC_BOXED_PARAMETER
extern JytStr CALL_TARGET(JytValue*,JytValue*);
#else
extern JytStr CALL_TARGET(JytStr,JytValue*);
#endif
static int failed;
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"checked binding: %s\n",why);failed=1;}}
static void finish(void){check(binding_sds_born==binding_sds_dead,"balanced backing owners");printf("checked binding %s SDS=%llu/%llu\n",failed?"FAIL":"PASS",binding_sds_born,binding_sds_dead);if(failed)_Exit(91);}
__attribute__((constructor)) static void exercise(void){
 atexit(finish);jyt_runtime_init();const char *mode=getenv("HEY_BINDING_CASE");if(!mode)mode="static-good";
 const char text[]="counted\0String payload retained after input retirement";size_t length=sizeof(text)-1;char *bytes=malloc(4096);memcpy(bytes,text,length);
 if(!strcmp(mode,"short")){memcpy(bytes,"short",5);length=5;}if(!strcmp(mode,"long")){memset(bytes,'q',4096);bytes[37]=0;length=4096;}
 int runtime_case=!strncmp(mode,"runtime",7);const char *response="runtime response retains its independent owned String payload";
 if(runtime_case){setenv("HEY_BINDING_PRESENT",response,1);memcpy(bytes,"HEY_BINDING_PRESENT",19);length=19;if(strstr(mode,"nul")){bytes[3]=0;}}
 JytValue value=jyt_string_from_range(bytes,length),borrow_owner=jyt_nil();
 if(strstr(mode,"wrong-int")){jyt_value_release(value);value=jyt_int(7);}else if(strstr(mode,"wrong-bool")){jyt_value_release(value);value=jyt_bool(1);}else if(strstr(mode,"wrong-float")){jyt_value_release(value);value=jyt_float(7.5);}else if(strstr(mode,"wrong-nil")){jyt_value_release(value);value=jyt_nil();}else if(strstr(mode,"wrong-list")){jyt_value_release(value);value=jyt_json_empty_array();}else if(strstr(mode,"wrong-map")){jyt_value_release(value);value=jyt_json_empty_object();}else if(strstr(mode,"wrong-borrow")){jyt_value_release(value);borrow_owner=jyt_string_from_range(bytes,length);value=hey_compiler_node_borrow_handle_create(jyt_value_clone(borrow_owner),&borrow_owner);}
 JytValue *input=jyt_llvm_box_value(value),*other=jyt_llvm_box_value(jyt_string("unrelated caller payload"));JytValue prefix=jyt_string("caller owns this prefix across every argument evaluation and binding failure");void *slots[]={&prefix};JytFrameCleanup outer;jyt_frame_cleanup_push(&outer,slots,"V",1);JytFrameCleanup *before=jyt_thread_errors.frames;
 unsigned long long promotions=atomic_load_explicit(&jyt_alloc_stats.node_borrow_promotions,memory_order_relaxed);JytRuntimeRecovery recovery;volatile int returned=0;JytStr result=jyt_str_empty();JytValue *boxed=NULL;
 jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
 if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){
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
   JytStr argument=jyt_str_to_owned(&input->as.str);result=CALL_TARGET(argument,other);jyt_str_release(&argument);
#endif
  }else result=CALL_STATIC(input,!strcmp(mode,"early"));
  returned=1;
 }
 jyt_runtime_recovery_pop(&recovery,returned?0:1);
 int wrong=strstr(mode,"wrong")!=NULL||!strcmp(mode,"early")||strstr(mode,"nul");check(returned==!wrong,"strict binding outcome");check(jyt_thread_errors.frames==before,"frame restoration");check(prefix.kind==JYT_STRING,"caller prefix survives");
 if(wrong){check(jyt_thread_errors.count==1,"one first diagnostic");check(strstr(jyt_runtime_last_error_message(),!strcmp(mode,"early")?"argument evaluation failed":strstr(mode,"nul")?"embedded NUL":"boxed String")!=NULL,"first failure kind/message");if(!strstr(mode,"nul"))check(jyt_runtime_last_failure_kind()==(!strcmp(mode,"early")?JYT_FAILURE_USER:JYT_FAILURE_CONVERSION),"failure category preserved");}
 else check(jyt_thread_errors.count==0,"successful binding diagnostics");
 if(runtime_case)check(binding_env_calls==(strstr(mode,"wrong")?0:1),"strict check precedes native Env kernel");
 check(atomic_load_explicit(&jyt_alloc_stats.node_borrow_promotions,memory_order_relaxed)==promotions,"borrow handle not promoted");jyt_runtime_error_silence_pop();jyt_runtime_clear_error();jyt_owned_values_close(&outer);jyt_llvm_release_value_ptr(input);jyt_llvm_release_value_ptr(other);jyt_value_release(borrow_owner);
 if(returned){if(runtime_case){memcpy(bytes,response,strlen(response));length=strlen(response);}size_t expected=!strcmp(mode,"alias")?length*2:length;if(boxed){check(boxed->kind==JYT_STRING&&jyt_string_value_length(boxed)==expected&&!memcmp(jyt_string_value_data(boxed),bytes,length),"owned dynamic result after inputs retire");jyt_llvm_release_value_ptr(boxed);}else{check(result.length==expected&&!memcmp(jyt_str_data(&result),bytes,length),"owned counted result after inputs retire");if(!strcmp(mode,"alias"))check(!memcmp(jyt_str_data(&result)+length,bytes,length),"same input independently checked for both formals");jyt_str_release(&result);}}
 free(bytes);unsigned long long made=jyt_alloc_shard_total(JYT_SHARD_BOXES_MADE),retired=jyt_alloc_shard_total(JYT_SHARD_BOXES_RETIRED);check(made==retired,"pre-main box credits balanced");fprintf(stderr,"BINDING_PREMAIN_BOXES %llu %llu\n",made,retired);
}
