#include "../../../runtime/jyt_runtime_bundle.c"
static int checks;
static JytValue owned_inputs[2],array_observer;
static char *owned_observers[2];
static void require(int okay,const char *why){checks++;if(!okay){fprintf(stderr,"FAIL readers low: %s\n",why);exit(3);}}
static void bytes(const JytValue *value,const char *expected,size_t n,const char *why){require(value&&value->kind==JYT_STRING&&jyt_string_value_length(value)==n&&!memcmp(jyt_string_value_data(value),expected,n),why);}
static void envs(void){
  const char *names[]={"","Q","HEY_LEASE_12","HEY_LEASE_123"};
  for(size_t i=0;i<4;i++){
    if(i)require(setenv(names[i],"value",1)==0,"set test environment");
    JytValue result=jyt_env_get_builtin(jyt_string(names[i]));bytes(&result,i?"value":"",i?5:0,"getenv C-string lease");jyt_value_release(result);
    if(i)unsetenv(names[i]);
  }
  JytValue args=jyt_json_empty_array();args=jyt_json_push(args,jyt_string("arg0"));args=jyt_json_push(args,jyt_string("abcdefghijkl"));
  int count=0;char **argv=jyt_command_argv_from_array(args,&count);
  require(count==2&&argv&&!strcmp(argv[0],"arg0")&&!strcmp(argv[1],"abcdefghijkl")&&!argv[2],"argv explicit terminated outputs");jyt_command_free_argv(argv);jyt_value_release(args);
  const char nul[]={'A',0,'B'};int before=hey_runtime_error_probe_begin();jyt_runtime_error_silence_push();
  JytValue rejected=jyt_env_get_builtin(jyt_string_from_range(nul,sizeof(nul)));
  jyt_runtime_error_silence_pop();require(hey_runtime_error_probe_end(before),"NUL environment name refuses");jyt_value_release(rejected);
  require(jyt_thread_errors.frames==NULL,"returned refusal leaves no loan frame");
}
static void text(void){
  const char input[]={'h','i',0,'{','x','}'},value[]={'a','b',0,'c'},expected[]={'h','i',0,'a','b',0,'c'};
  JytValue object=jyt_json_empty_object();object=jyt_json_put_key(object,"x",jyt_string_from_range(value,sizeof(value)));
  JytValue result=hey_text_format_builtin(jyt_string_from_range(input,sizeof(input)),object);bytes(&result,expected,sizeof(expected),"format counted data");jyt_value_release(result);
  const char *sizes[]={"","a","abcdefghijkl","abcdefghijklm"};
  for(size_t i=0;i<4;i++){
    JytValue response=jyt_web_error_response_value(200,"ok");response=jyt_json_put_key(response,"body",jyt_string(sizes[i]));
    JytBuffer header;const char *body;size_t length;
    require(hey_web_build_response_header(response,0,&header,&body,&length),"response builder");
    const JytValue *field=jyt_web_borrow_key_ref(response,"body");
    require(field&&body==jyt_string_value_data(field)&&length==strlen(sizes[i])&&!memcmp(body,sizes[i],length),"response bytes borrow stable actual field");
    free(header.data);jyt_value_release(response);
  }
}
static void process_message(void){
  JytValue args=jyt_json_empty_array();args=jyt_json_push(args,jyt_string("/bin/sh"));args=jyt_json_push(args,jyt_string("-c"));args=jyt_json_push(args,jyt_string("exit 9"));
  const char message[]={'b','a','d',0,'p','r','o','c'};
  JytValue result=hey_process_require_ok_argv_builtin(args,jyt_string_from_range(message,sizeof(message)));
  const JytValue *error=jyt_json_find_value(result.as.json_value,"error");
  bytes(error,message,sizeof(message),"process failure message is counted language data");jyt_value_release(result);
}
static void native_library(const char *path){
  const char *missing[]={"","x","abcdefghijkl","abcdefghijklm"};
  for(size_t i=0;i<4;i++){
    JytValue result=jyt_native_open_builtin(jyt_string(missing[i]),jyt_string("missing_name"));
    const JytValue *ok=jyt_json_find_value(result.as.json_value,"ok");
    require(ok&&ok->kind==JYT_BOOL&&!ok->as.bool_value,"missing native path closes leases");jyt_value_release(result);
    require(jyt_thread_errors.frames==NULL,"native open failure frame balance");
  }
  JytValue opened=jyt_native_open_builtin(jyt_string(path),jyt_string("hey_core_adapter_extension"));
  const JytValue *ok=jyt_json_find_value(opened.as.json_value,"ok"),*value=jyt_json_find_value(opened.as.json_value,"value");
  require(ok&&ok->kind==JYT_BOOL&&ok->as.bool_value&&value&&value->kind==JYT_JSON,"actual native library open");
  const JytValue *handle=jyt_json_find_value(value->as.json_value,"handle");require(handle&&handle->kind==JYT_INT,"native handle");long id=handle->as.int_value;
  JytValue args=jyt_json_empty_array();args=jyt_json_push(args,jyt_int(20));args=jyt_json_push(args,jyt_int(22));
  JytValue called=jyt_native_call_builtin(jyt_int(id),jyt_string("add"),args,jyt_bool(0));
  value=jyt_json_find_value(called.as.json_value,"value");require(value&&value->kind==JYT_INT&&value->as.int_value==42,"actual native function name loan");jyt_value_release(called);
  called=jyt_native_call_builtin(jyt_int(id),jyt_string("abcdefghijkl"),jyt_json_empty_array(),jyt_bool(0));
  ok=jyt_json_find_value(called.as.json_value,"ok");require(ok&&ok->kind==JYT_BOOL&&!ok->as.bool_value,"missing12byte native function name");jyt_value_release(called);
  require(jyt_thread_errors.frames==NULL,"native call frame balance");
  const char bad_name[]="native\0function longer than twelve";
  owned_inputs[0]=jyt_string_from_range(bad_name,sizeof(bad_name)-1);owned_observers[0]=jyt_sds_from_value(&owned_inputs[0]);
  JytRuntimeRecovery recovery;jyt_runtime_recovery_push(&recovery);
  if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){
    JytValue moved=owned_inputs[0];owned_inputs[0]=jyt_nil();
    JytValue result=jyt_native_call_builtin(jyt_int(id),moved,jyt_json_empty_array(),jyt_bool(0));jyt_value_release(result);require(0,"NUL native call unexpectedly returned");
  }else jyt_runtime_recovery_pop(&recovery,1);
  require(atomic_load(&hey_native_find(id)->active_calls)==0,"NUL name must not retain native active-call credit");
  require(jyt_sds_refs(owned_observers[0])==1,"NUL function source discharged");jyt_sds_release(owned_observers[0]);
  require(strstr(jyt_runtime_last_error_message(),"native function name")!=NULL,"NUL name remains first native failure");
  jyt_value_release(jyt_native_close_builtin(jyt_int(id)));jyt_value_release(opened);
}
static void public_owned_failure(int mode){
  JytValue first=owned_inputs[0],second=owned_inputs[1];owned_inputs[0]=jyt_nil();owned_inputs[1]=jyt_nil();
  /* Both slots are cleared BEFORE the ownership-consuming public C call. */
  JytValue result=mode==0?jyt_native_open_builtin(first,second):
    mode==1?jyt_env_get_builtin(first):hey_process_require_ok_argv_builtin(first,second);
  jyt_value_release(result);require(0,"owned NUL boundary unexpectedly returned");
}
static void public_owned_controls(void){
  const char bad[]="owned\0argument longer than twelve";
  for(int mode=0;mode<3;mode++){
    owned_inputs[0]=jyt_string_from_range(bad,sizeof(bad)-1);
    owned_inputs[1]=mode==1?jyt_nil():jyt_string("sibling owned descriptor");
    if(mode==2){
      JytValue array=jyt_json_empty_array();array=jyt_json_push(array,owned_inputs[0]);owned_inputs[0]=array;
      array_observer=jyt_value_clone(array);
    }else owned_observers[0]=jyt_sds_from_value(&owned_inputs[0]);
    if(mode!=1)owned_observers[1]=jyt_sds_from_value(&owned_inputs[1]);
    JytRuntimeRecovery recovery;jyt_runtime_recovery_push(&recovery);
    if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0)public_owned_failure(mode);
    else jyt_runtime_recovery_pop(&recovery,1);
    if(mode==2){require(array_observer.as.array_value->refs==1,"forwarded argv owner discharged");jyt_value_release(array_observer);}
    else{require(jyt_sds_refs(owned_observers[0])==1,"owned public String source discharged");jyt_sds_release(owned_observers[0]);}
    if(mode!=1){require(jyt_sds_refs(owned_observers[1])==1,"owned sibling discharged");jyt_sds_release(owned_observers[1]);}
    require(jyt_thread_errors.frames==NULL,"public failure leaves no frame");
  }
}
static void fault_order(int command){
  require(setenv("JYT_CAPABILITY_PROFILE","browser",1)==0,"set restricted profile");
  const char bad[]="bad\0owned String longer than twelve";
  owned_inputs[0]=jyt_string_from_range(bad,sizeof(bad)-1);owned_observers[0]=jyt_sds_from_value(&owned_inputs[0]);
  JytRuntimeRecovery recovery;jyt_runtime_recovery_push(&recovery);
  if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){
    JytValue moved=owned_inputs[0];owned_inputs[0]=jyt_nil();JytValue result=command?jyt_command_builtin(moved):jyt_env_get_builtin(moved);jyt_value_release(result);require(0,"restricted NUL unexpectedly returned");
  }else jyt_runtime_recovery_pop(&recovery,1);
  require(strstr(jyt_runtime_last_error_message(),"embedded NUL")!=NULL,"NUL refusal precedes capability denial");
  require(jyt_sds_refs(owned_observers[0])==1,"fault-order source discharged");jyt_sds_release(owned_observers[0]);
  require(jyt_thread_errors.frames==NULL,"fault-order frame balance");
}
int main(int argc,char **argv){jyt_runtime_init();if(argc>1&&!strcmp(argv[1],"owned-failure")){public_owned_controls();return 0;}if(argc>1&&!strcmp(argv[1],"fault-order-env")){fault_order(0);return 0;}if(argc>1&&!strcmp(argv[1],"fault-order-command")){fault_order(1);return 0;}envs();text();process_message();if(argc>1)native_library(argv[1]);public_owned_controls();jyt_runtime_shutdown();printf("readers low PASS checks=%d\n",checks);return 0;}
