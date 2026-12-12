/* Observe actual semantic owners and recoverable lifetime intervals. */
#include "unary_native_recovery_runtime.c"
static int failed, transport;
static void unary_fault(int stage) {
  if(unary_fault_stage==stage) {unary_injected++;jyt_runtime_fail(JYT_FAILURE_USER, "unary recovery first USER failure");unary_after_failure++;}
}
static void check(int condition, const char *why) {
  if (!condition) { fprintf(stderr, "unary recovery: %s\n", why); failed=1; }
}
static size_t refs(JytValue value) {
  if (value.kind==JYT_STRING && jyt_str_class(&value.as.str)==JYT_STR_OWNED) return jyt_sds_refs(jyt_string_value_data(&value));
  if (value.kind==JYT_JSON) return value.as.json_value->refs;
  return 0;
}
static JytValue invoke(int metadata, JytValue input) {
  if(metadata) return jyt_path_metadata_builtin(input);
  if(!transport) return hey_web_request_from_raw(input);
  void *slots[]={&input};JytFrameCleanup frame;jyt_frame_cleanup_push(&frame,slots,"V",1);
  JytValue *boxed=transport==1 ? hey_llvm_runtime_core_t1014060753_a1(&input) : hey_llvm_runtime_core_t1726356036_a1(&input);
  JytValue result=jyt_runtime_take_boxed_value(boxed,jyt_nil());
  jyt_owned_values_close(&frame);return result;
}
static void fault(int metadata, JytValue input, const char *diagnostic) {
  size_t before=refs(input);
  JytValue prefix=jyt_string("parent owned prefix must survive inner recovery");
  void *slots[]={&prefix};JytFrameCleanup parent;jyt_frame_cleanup_push(&parent,slots,"V",1);
  JytFrameCleanup *frame=jyt_thread_errors.frames;
  JytRuntimeRecovery recovery;volatile int returned=0;
  jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery)==0) {
    JytValue result=invoke(metadata,jyt_value_clone(input));jyt_value_release(result);returned=1;
  }
  jyt_runtime_recovery_pop(&recovery,returned?0:1);
  check(!returned,"expected managed failure");check(jyt_thread_errors.count==1,"one first error");
  check(!strcmp(jyt_runtime_last_error_message(),diagnostic),"exact first diagnostic");
  check(jyt_thread_errors.frames==frame,"parent frame restored");if(unary_fault_stage)check(jyt_runtime_last_failure_kind()==JYT_FAILURE_USER,"first USER category preserved");
  check(refs(input)==before,"consumed input credit retired; alias retained");
  check(prefix.kind==JYT_STRING&&refs(prefix)==1,"parent owner survived");
  jyt_runtime_error_silence_pop();jyt_runtime_clear_error();jyt_owned_values_close(&parent);
}
static void text_field(JytValue record,const char *key,const char *bytes,size_t length) {
  JytValue *field=record.kind==JYT_JSON?jyt_json_find_value(record.as.json_value,key):NULL;
  check(field&&field->kind==JYT_STRING&&jyt_string_value_length(field)==length&&!memcmp(jyt_string_value_data(field),bytes,length),key);
}
int main(int argc,char **argv) {
  jyt_runtime_init();const char *mode=argc>1?argv[1]:"metadata-invalid";
  transport=argc>2?atoi(argv[2]):0;
  if(!strcmp(mode,"metadata-user"))unary_fault_stage=1;
  if(!strcmp(mode,"web-headers-user"))unary_fault_stage=2;
  if(!strcmp(mode,"web-request-user"))unary_fault_stage=3;
  if(!strcmp(mode,"web-query-user"))unary_fault_stage=4;
  if(!strcmp(mode,"web-transferred-user"))unary_fault_stage=5;
  JytValue input=jyt_nil();
  if(!strcmp(mode,"metadata-invalid")||!strcmp(mode,"metadata-probe")) input=jyt_json_empty_object();
  else if(!strcmp(mode,"web-header")) input=jyt_string("GET / HTTP/1.1\r\nValid-Header: an-allocated-long-header-field\r\nMissing-colon-line\r\n\r\n");
  else if(!strcmp(mode,"web-path")) input=jyt_string("GET /bad\tpath HTTP/1.1\r\n\r\n");
  else if(!strcmp(mode,"metadata-nul")){const char bytes[]="long-path-with\0retained-tail";input=jyt_string_from_range(bytes,sizeof(bytes)-1);}
  else if(!strcmp(mode,"web-data")||!strcmp(mode,"web-retire-input")||(strstr(mode,"web-")==mode&&strstr(mode,"-user"))){const char bytes[]="POST /p?k=a\0b HTTP/1.1\r\nLong-Header: an-allocated-long-header-field\r\n\r\nhé\0tail";input=jyt_string_from_range(bytes,sizeof(bytes)-1);}
  else if(!strcmp(mode,"web-default")) input=jyt_int(7);
  else if(!strcmp(mode,"metadata-missing")||!strcmp(mode,"metadata-user")) input=jyt_string("a-long-missing-metadata-path");
  else if(!strcmp(mode,"web-short")) input=jyt_string("");
  else {check(0,"unknown scenario");}
  for(int index=0;index<20;index++) {
    if(unary_fault_stage) fault(!strcmp(mode,"metadata-user"),input,"unary recovery first USER failure");
    else if(!strcmp(mode,"metadata-invalid")) fault(1,input,"path_metadata expects a path string");
    else if(!strcmp(mode,"metadata-nul")) fault(1,input,"path_metadata path_value: embedded NUL cannot cross a C-string boundary");
    else if(!strcmp(mode,"web-header")) fault(0,input,"HTTP header is missing a colon");
    else if(!strcmp(mode,"web-path")) fault(0,input,"HTTP request path contains an invalid control byte");
    else if(!strcmp(mode,"metadata-probe")) {
      int before=hey_runtime_error_probe_begin();jyt_runtime_error_silence_push();
      JytValue result=invoke(1,jyt_value_clone(input));
      check(hey_runtime_error_probe_end(before)==1,"returning error still reported");
      text_field(result,"kind","path_metadata",13);text_field(result,"type","missing",7);
      jyt_value_release(result);jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
    }
    else {
      size_t before=refs(input);JytFrameCleanup *frame=jyt_thread_errors.frames;
      JytValue result=invoke(!strcmp(mode,"metadata-missing"),jyt_value_clone(input));
      check(jyt_thread_errors.frames==frame,"normal frame restored");
      if(!strcmp(mode,"metadata-missing")) {text_field(result,"type","missing",7);text_field(result,"path","a-long-missing-metadata-path",28);}
      else if(!strcmp(mode,"web-data")||!strcmp(mode,"web-retire-input")) {
        const char body[]="hé\0tail";text_field(result,"body",body,sizeof(body)-1);
        const char query[]="k=a\0b";text_field(result,"query_string",query,sizeof(query)-1);text_field(result,"path","/p",2);
        JytValue *params=jyt_json_find_value(result.as.json_value,"query");check(params!=NULL,"query map");if(params)text_field(*params,"k","a\0b",3);
      } else {text_field(result,"method","GET",3);text_field(result,"path","/",1);}
      jyt_value_release(result);check(refs(input)==before,"normal alias preserved");
    }
  }
  if(unary_fault_stage){check(unary_injected==20,"exactly one USER per invocation");check(unary_after_failure==0,"no effect after first USER failure");}
  if(!strcmp(mode,"web-retire-input")){
    JytValue result=invoke(0,jyt_value_clone(input));jyt_value_release(input);input=jyt_nil();
    const char body[]="hé\0tail";text_field(result,"body",body,sizeof(body)-1);jyt_value_release(result);
  }
  jyt_value_release(input);jyt_runtime_clear_error();
  check(unary_sds_born==unary_sds_dead,"all SDS backings retired");
  check(unary_maps_born==unary_maps_dead,"all map owners retired");
  printf("unary recovery %s %s SDS=%llu/%llu maps=%llu/%llu\n",mode,failed?"FAIL":"PASS",unary_sds_born,unary_sds_dead,unary_maps_born,unary_maps_dead);
  jyt_runtime_shutdown();return failed?91:0;
}
