#include "../../../runtime/hey_runtime_bundle.c"
static int checks;
static HeyValue owned_inputs[2],array_observer;
static char *owned_observers[2];
static void require(int okay,const char *why){checks++;if(!okay){fprintf(stderr,"FAIL readers low: %s\n",why);exit(3);}}
static void bytes(const HeyValue *value,const char *expected,size_t n,const char *why){require(value&&value->kind==HEY_STRING&&hey_string_value_length(value)==n&&!memcmp(hey_string_value_data(value),expected,n),why);}
static void envs(void){
  const char *names[]={"","Q","HEY_LEASE_12","HEY_LEASE_123"};
  for(size_t i=0;i<4;i++){
    if(i)require(setenv(names[i],"value",1)==0,"set test environment");
    HeyValue result=hey_env_get_builtin(hey_string(names[i]));bytes(&result,i?"value":"",i?5:0,"getenv C-string lease");hey_value_release(result);
    if(i)unsetenv(names[i]);
  }
  HeyValue args=hey_json_empty_array();args=hey_json_push(args,hey_string("arg0"));args=hey_json_push(args,hey_string("abcdefghijkl"));
  int count=0;char **argv=hey_command_argv_from_array(args,&count);
  require(count==2&&argv&&!strcmp(argv[0],"arg0")&&!strcmp(argv[1],"abcdefghijkl")&&!argv[2],"argv explicit terminated outputs");hey_command_free_argv(argv);hey_value_release(args);
  const char nul[]={'A',0,'B'};int before=hey_runtime_error_probe_begin();hey_runtime_error_silence_push();
  HeyValue rejected=hey_env_get_builtin(hey_string_from_range(nul,sizeof(nul)));
  hey_runtime_error_silence_pop();require(hey_runtime_error_probe_end(before),"NUL environment name refuses");hey_value_release(rejected);
  require(hey_thread_errors.frames==NULL,"returned refusal leaves no loan frame");
}
static void text(void){
  const char input[]={'h','i',0,'{','x','}'},value[]={'a','b',0,'c'},expected[]={'h','i',0,'a','b',0,'c'};
  HeyValue object=hey_json_empty_object();object=hey_json_put_key(object,"x",hey_string_from_range(value,sizeof(value)));
  HeyValue result=hey_text_format_builtin(hey_string_from_range(input,sizeof(input)),object);bytes(&result,expected,sizeof(expected),"format counted data");hey_value_release(result);
  const char *sizes[]={"","a","abcdefghijkl","abcdefghijklm"};
  for(size_t i=0;i<4;i++){
    HeyValue response=hey_web_error_response_value(200,"ok");response=hey_json_put_key(response,"body",hey_string(sizes[i]));
    HeyBuffer header;const char *body;size_t length;
    require(hey_web_build_response_header(response,0,&header,&body,&length),"response builder");
    const HeyValue *field=hey_web_borrow_key_ref(response,"body");
    require(field&&body==hey_string_value_data(field)&&length==strlen(sizes[i])&&!memcmp(body,sizes[i],length),"response bytes borrow stable actual field");
    free(header.data);hey_value_release(response);
  }
}
static void process_message(void){
  HeyValue args=hey_json_empty_array();args=hey_json_push(args,hey_string("/bin/sh"));args=hey_json_push(args,hey_string("-c"));args=hey_json_push(args,hey_string("exit 9"));
  const char message[]={'b','a','d',0,'p','r','o','c'};
  HeyValue result=hey_process_require_ok_argv_builtin(args,hey_string_from_range(message,sizeof(message)));
  const HeyValue *error=hey_json_find_value(result.as.json_value,"error");
  bytes(error,message,sizeof(message),"process failure message is counted language data");hey_value_release(result);
}
static void native_library(const char *path){
  const char *missing[]={"","x","abcdefghijkl","abcdefghijklm"};
  for(size_t i=0;i<4;i++){
    HeyValue result=hey_native_open_builtin(hey_string(missing[i]),hey_string("missing_name"));
    const HeyValue *ok=hey_json_find_value(result.as.json_value,"ok");
    require(ok&&ok->kind==HEY_BOOL&&!ok->as.bool_value,"missing native path closes leases");hey_value_release(result);
    require(hey_thread_errors.frames==NULL,"native open failure frame balance");
  }
  HeyValue opened=hey_native_open_builtin(hey_string(path),hey_string("hey_core_adapter_extension"));
  const HeyValue *ok=hey_json_find_value(opened.as.json_value,"ok"),*value=hey_json_find_value(opened.as.json_value,"value");
  require(ok&&ok->kind==HEY_BOOL&&ok->as.bool_value&&value&&value->kind==HEY_JSON,"actual native library open");
  const HeyValue *handle=hey_json_find_value(value->as.json_value,"handle");require(handle&&handle->kind==HEY_INT,"native handle");long id=handle->as.int_value;
  HeyValue args=hey_json_empty_array();args=hey_json_push(args,hey_int(20));args=hey_json_push(args,hey_int(22));
  HeyValue called=hey_native_call_builtin(hey_int(id),hey_string("add"),args,hey_bool(0));
  value=hey_json_find_value(called.as.json_value,"value");require(value&&value->kind==HEY_INT&&value->as.int_value==42,"actual native function name loan");hey_value_release(called);
  called=hey_native_call_builtin(hey_int(id),hey_string("abcdefghijkl"),hey_json_empty_array(),hey_bool(0));
  ok=hey_json_find_value(called.as.json_value,"ok");require(ok&&ok->kind==HEY_BOOL&&!ok->as.bool_value,"missing12byte native function name");hey_value_release(called);
  require(hey_thread_errors.frames==NULL,"native call frame balance");
  const char bad_name[]="native\0function longer than twelve";
  owned_inputs[0]=hey_string_from_range(bad_name,sizeof(bad_name)-1);owned_observers[0]=hey_sds_from_value(&owned_inputs[0]);
  HeyRuntimeRecovery recovery;hey_runtime_recovery_push(&recovery);
  if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){
    HeyValue moved=owned_inputs[0];owned_inputs[0]=hey_nil();
    HeyValue result=hey_native_call_builtin(hey_int(id),moved,hey_json_empty_array(),hey_bool(0));hey_value_release(result);require(0,"NUL native call unexpectedly returned");
  }else hey_runtime_recovery_pop(&recovery,1);
  require(atomic_load(&hey_native_find(id)->active_calls)==0,"NUL name must not retain native active-call credit");
  require(hey_sds_refs(owned_observers[0])==1,"NUL function source discharged");hey_sds_release(owned_observers[0]);
  require(strstr(hey_runtime_last_error_message(),"native function name")!=NULL,"NUL name remains first native failure");
  hey_value_release(hey_native_close_builtin(hey_int(id)));hey_value_release(opened);
}
static void public_owned_failure(int mode){
  HeyValue first=owned_inputs[0],second=owned_inputs[1];owned_inputs[0]=hey_nil();owned_inputs[1]=hey_nil();
  /* Both slots are cleared BEFORE the ownership-consuming public C call. */
  HeyValue result=mode==0?hey_native_open_builtin(first,second):
    mode==1?hey_env_get_builtin(first):hey_process_require_ok_argv_builtin(first,second);
  hey_value_release(result);require(0,"owned NUL boundary unexpectedly returned");
}
static void public_owned_controls(void){
  const char bad[]="owned\0argument longer than twelve";
  for(int mode=0;mode<3;mode++){
    owned_inputs[0]=hey_string_from_range(bad,sizeof(bad)-1);
    owned_inputs[1]=mode==1?hey_nil():hey_string("sibling owned descriptor");
    if(mode==2){
      HeyValue array=hey_json_empty_array();array=hey_json_push(array,owned_inputs[0]);owned_inputs[0]=array;
      array_observer=hey_value_clone(array);
    }else owned_observers[0]=hey_sds_from_value(&owned_inputs[0]);
    if(mode!=1)owned_observers[1]=hey_sds_from_value(&owned_inputs[1]);
    HeyRuntimeRecovery recovery;hey_runtime_recovery_push(&recovery);
    if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0)public_owned_failure(mode);
    else hey_runtime_recovery_pop(&recovery,1);
    if(mode==2){require(array_observer.as.array_value->refs==1,"forwarded argv owner discharged");hey_value_release(array_observer);}
    else{require(hey_sds_refs(owned_observers[0])==1,"owned public String source discharged");hey_sds_release(owned_observers[0]);}
    if(mode!=1){require(hey_sds_refs(owned_observers[1])==1,"owned sibling discharged");hey_sds_release(owned_observers[1]);}
    require(hey_thread_errors.frames==NULL,"public failure leaves no frame");
  }
}
static void fault_order(int command){
  require(setenv("HEY_CAPABILITY_PROFILE","browser",1)==0,"set restricted profile");
  const char bad[]="bad\0owned String longer than twelve";
  owned_inputs[0]=hey_string_from_range(bad,sizeof(bad)-1);owned_observers[0]=hey_sds_from_value(&owned_inputs[0]);
  HeyRuntimeRecovery recovery;hey_runtime_recovery_push(&recovery);
  if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){
    HeyValue moved=owned_inputs[0];owned_inputs[0]=hey_nil();HeyValue result=command?hey_command_builtin(moved):hey_env_get_builtin(moved);hey_value_release(result);require(0,"restricted NUL unexpectedly returned");
  }else hey_runtime_recovery_pop(&recovery,1);
  require(strstr(hey_runtime_last_error_message(),"embedded NUL")!=NULL,"NUL refusal precedes capability denial");
  require(hey_sds_refs(owned_observers[0])==1,"fault-order source discharged");hey_sds_release(owned_observers[0]);
  require(hey_thread_errors.frames==NULL,"fault-order frame balance");
}
int main(int argc,char **argv){hey_runtime_init();if(argc>1&&!strcmp(argv[1],"owned-failure")){public_owned_controls();return 0;}if(argc>1&&!strcmp(argv[1],"fault-order-env")){fault_order(0);return 0;}if(argc>1&&!strcmp(argv[1],"fault-order-command")){fault_order(1);return 0;}envs();text();process_message();if(argc>1)native_library(argv[1]);public_owned_controls();hey_runtime_shutdown();printf("readers low PASS checks=%d\n",checks);return 0;}
