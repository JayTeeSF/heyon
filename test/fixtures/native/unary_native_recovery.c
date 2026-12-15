/* Observe actual semantic owners and recoverable lifetime intervals. */
#include "unary_native_recovery_runtime.c"
static int failed, transport;
static void unary_fault(int stage) {
  if(unary_fault_stage==stage) {unary_injected++;hey_runtime_fail(HEY_FAILURE_USER, "unary recovery first USER failure");unary_after_failure++;}
}
static void check(int condition, const char *why) {
  if (!condition) { fprintf(stderr, "unary recovery: %s\n", why); failed=1; }
}
static size_t refs(HeyValue value) {
  if (value.kind==HEY_STRING && hey_str_class(&value.as.str)==HEY_STR_OWNED) return hey_sds_refs(hey_string_value_data(&value));
  if (value.kind==HEY_JSON) return value.as.json_value->refs;
  return 0;
}
static HeyValue invoke(int metadata, HeyValue input) {
  if(metadata) return hey_path_metadata_builtin(input);
  if(!transport) return hey_web_request_from_raw(input);
  void *slots[]={&input};HeyFrameCleanup frame;hey_frame_cleanup_push(&frame,slots,"V",1);
  HeyValue *boxed=transport==1 ? hey_llvm_runtime_core_t1014060753_a1(&input) : hey_llvm_runtime_core_t1726356036_a1(&input);
  HeyValue result=hey_runtime_take_boxed_value(boxed,hey_nil());
  hey_owned_values_close(&frame);return result;
}
static void fault(int metadata, HeyValue input, const char *diagnostic) {
  size_t before=refs(input);
  HeyValue prefix=hey_string("parent owned prefix must survive inner recovery");
  void *slots[]={&prefix};HeyFrameCleanup parent;hey_frame_cleanup_push(&parent,slots,"V",1);
  HeyFrameCleanup *frame=hey_thread_errors.frames;
  HeyRuntimeRecovery recovery;volatile int returned=0;
  hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery)==0) {
    HeyValue result=invoke(metadata,hey_value_clone(input));hey_value_release(result);returned=1;
  }
  hey_runtime_recovery_pop(&recovery,returned?0:1);
  check(!returned,"expected managed failure");check(hey_thread_errors.count==1,"one first error");
  check(!strcmp(hey_runtime_last_error_message(),diagnostic),"exact first diagnostic");
  check(hey_thread_errors.frames==frame,"parent frame restored");if(unary_fault_stage)check(hey_runtime_last_failure_kind()==HEY_FAILURE_USER,"first USER category preserved");
  check(refs(input)==before,"consumed input credit retired; alias retained");
  check(prefix.kind==HEY_STRING&&refs(prefix)==1,"parent owner survived");
  hey_runtime_error_silence_pop();hey_runtime_clear_error();hey_owned_values_close(&parent);
}
static void text_field(HeyValue record,const char *key,const char *bytes,size_t length) {
  HeyValue *field=record.kind==HEY_JSON?hey_json_find_value(record.as.json_value,key):NULL;
  check(field&&field->kind==HEY_STRING&&hey_string_value_length(field)==length&&!memcmp(hey_string_value_data(field),bytes,length),key);
}
int main(int argc,char **argv) {
  hey_runtime_init();const char *mode=argc>1?argv[1]:"metadata-invalid";
  transport=argc>2?atoi(argv[2]):0;
  if(!strcmp(mode,"metadata-user"))unary_fault_stage=1;
  if(!strcmp(mode,"web-headers-user"))unary_fault_stage=2;
  if(!strcmp(mode,"web-request-user"))unary_fault_stage=3;
  if(!strcmp(mode,"web-query-user"))unary_fault_stage=4;
  if(!strcmp(mode,"web-transferred-user"))unary_fault_stage=5;
  HeyValue input=hey_nil();
  if(!strcmp(mode,"metadata-invalid")||!strcmp(mode,"metadata-probe")) input=hey_json_empty_object();
  else if(!strcmp(mode,"web-header")) input=hey_string("GET / HTTP/1.1\r\nValid-Header: an-allocated-long-header-field\r\nMissing-colon-line\r\n\r\n");
  else if(!strcmp(mode,"web-path")) input=hey_string("GET /bad\tpath HTTP/1.1\r\n\r\n");
  else if(!strcmp(mode,"metadata-nul")){const char bytes[]="long-path-with\0retained-tail";input=hey_string_from_range(bytes,sizeof(bytes)-1);}
  else if(!strcmp(mode,"web-data")||!strcmp(mode,"web-retire-input")||(strstr(mode,"web-")==mode&&strstr(mode,"-user"))){const char bytes[]="POST /p?k=a\0b HTTP/1.1\r\nLong-Header: an-allocated-long-header-field\r\n\r\nhé\0tail";input=hey_string_from_range(bytes,sizeof(bytes)-1);}
  else if(!strcmp(mode,"web-default")) input=hey_int(7);
  else if(!strcmp(mode,"metadata-missing")||!strcmp(mode,"metadata-user")) input=hey_string("a-long-missing-metadata-path");
  else if(!strcmp(mode,"web-short")) input=hey_string("");
  else {check(0,"unknown scenario");}
  for(int index=0;index<20;index++) {
    if(unary_fault_stage) fault(!strcmp(mode,"metadata-user"),input,"unary recovery first USER failure");
    else if(!strcmp(mode,"metadata-invalid")) fault(1,input,"path_metadata expects a path string");
    else if(!strcmp(mode,"metadata-nul")) fault(1,input,"path_metadata path_value: embedded NUL cannot cross a C-string boundary");
    else if(!strcmp(mode,"web-header")) fault(0,input,"HTTP header is missing a colon");
    else if(!strcmp(mode,"web-path")) fault(0,input,"HTTP request path contains an invalid control byte");
    else if(!strcmp(mode,"metadata-probe")) {
      int before=hey_runtime_error_probe_begin();hey_runtime_error_silence_push();
      HeyValue result=invoke(1,hey_value_clone(input));
      check(hey_runtime_error_probe_end(before)==1,"returning error still reported");
      text_field(result,"kind","path_metadata",13);text_field(result,"type","missing",7);
      hey_value_release(result);hey_runtime_error_silence_pop();hey_runtime_clear_error();
    }
    else {
      size_t before=refs(input);HeyFrameCleanup *frame=hey_thread_errors.frames;
      HeyValue result=invoke(!strcmp(mode,"metadata-missing"),hey_value_clone(input));
      check(hey_thread_errors.frames==frame,"normal frame restored");
      if(!strcmp(mode,"metadata-missing")) {text_field(result,"type","missing",7);text_field(result,"path","a-long-missing-metadata-path",28);}
      else if(!strcmp(mode,"web-data")||!strcmp(mode,"web-retire-input")) {
        const char body[]="hé\0tail";text_field(result,"body",body,sizeof(body)-1);
        const char query[]="k=a\0b";text_field(result,"query_string",query,sizeof(query)-1);text_field(result,"path","/p",2);
        HeyValue *params=hey_json_find_value(result.as.json_value,"query");check(params!=NULL,"query map");if(params)text_field(*params,"k","a\0b",3);
      } else {text_field(result,"method","GET",3);text_field(result,"path","/",1);}
      hey_value_release(result);check(refs(input)==before,"normal alias preserved");
    }
  }
  if(unary_fault_stage){check(unary_injected==20,"exactly one USER per invocation");check(unary_after_failure==0,"no effect after first USER failure");}
  if(!strcmp(mode,"web-retire-input")){
    HeyValue result=invoke(0,hey_value_clone(input));hey_value_release(input);input=hey_nil();
    const char body[]="hé\0tail";text_field(result,"body",body,sizeof(body)-1);hey_value_release(result);
  }
  hey_value_release(input);hey_runtime_clear_error();
  check(unary_sds_born==unary_sds_dead,"all SDS backings retired");
  check(unary_maps_born==unary_maps_dead,"all map owners retired");
  printf("unary recovery %s %s SDS=%llu/%llu maps=%llu/%llu\n",mode,failed?"FAIL":"PASS",unary_sds_born,unary_sds_dead,unary_maps_born,unary_maps_dead);
  hey_runtime_shutdown();return failed?91:0;
}
