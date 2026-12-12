#include "json_borrowed_recovery_runtime.c"
static void *json_live[4096];
static int failed,handoff,after_failure,injections,caller_fault_stage;
static size_t observed,retired,reallocated,moved;
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"JSON borrowed: %s\n",why);failed=1;}}
static void json_observe(void *p){if(!p)return;for(size_t i=0;i<4096;i++)if(!json_live[i]){json_live[i]=p;observed++;return;}abort();}
static void json_observed_free(void *p){if(p)for(size_t i=0;i<4096;i++)if(json_live[i]==p){json_live[i]=NULL;retired++;break;}free(p);}
static void *json_observed_realloc(void *p,size_t n){size_t found=4096;for(size_t i=0;i<4096;i++)if(p&&json_live[i]==p){found=i;break;}uintptr_t old=(uintptr_t)p;void *out=realloc(p,n);if(out&&found<4096){json_live[found]=out;reallocated++;if((uintptr_t)out!=old)moved++;}return out;}
static size_t live(void){size_t n=0;for(size_t i=0;i<4096;i++)if(json_live[i])n++;return n;}
static void json_handoff_fault(void){if(handoff){injections++;jyt_runtime_fail(JYT_FAILURE_USER,"borrowed JSON first USER");after_failure++;}}
static void json_caller_fault(int stage){if(caller_fault_stage==stage){injections++;jyt_runtime_fail(JYT_FAILURE_USER,"borrowed JSON first USER");after_failure++;}}
static size_t refs(JytValue value){
 if(value.kind==JYT_JSON)return value.as.json_value->refs;
 if(value.kind==HEY_COMPILER_NODE_BORROW)return hey_compiler_node_borrow_handle_slot(&value)->refs;
 if(value.kind==JYT_STRING&&jyt_str_class(&value.as.str)==JYT_STR_OWNED)return jyt_sds_refs(jyt_string_value_data(&value));
 return 0;
}
static char *invoke(JytValue *input,int canonical,int sds){
 if(sds==2)return hey_llvm_debug_log_line_string(input);
 if(sds==3)return hey_llvm_debug_inspect_alloc(input);
 if(!sds)return hey_json_owned_text_borrowed(input,canonical);
 return canonical?hey_llvm_json_stringify_canonical_cstr(input):hey_llvm_json_stringify_cstr(input);
}
static void output_free(char *output,int sds){if(sds==1||sds==2)jyt_llvm_release_string_ptr(output);else json_observed_free(output);}
static void failure(JytValue *input,int canonical,int sds,const char *message){
 JytValue prefix=jyt_string("owned outer prefix must survive inner work unit");void *slots[]={&prefix};JytFrameCleanup parent;jyt_frame_cleanup_push(&parent,slots,"V",1);
 JytRuntimeRecovery recovery;JytFrameCleanup *before=jyt_thread_errors.frames;volatile int returned=0;size_t credits=refs(*input);JytValue *fields=sds==2&&input->kind==JYT_JSON?jyt_json_find_value(input->as.json_value,"fields"):NULL;size_t field_credits=fields?refs(*fields):0;
 jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
 if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){char *out=invoke(input,canonical,sds);output_free(out,sds);returned=1;}
 jyt_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&jyt_thread_errors.count==1,"exactly one managed failure");check(strstr(jyt_runtime_last_error_message(),message)!=NULL,"first diagnostic");
 check(jyt_thread_errors.frames==before,"frame restored");check(live()==0,"all actual malloc buffers and sorted views retired");check(refs(*input)==credits,"borrowed input credit unchanged");if(fields)check(refs(*fields)==field_credits,"caller fields credit unchanged");check(refs(prefix)==1,"outer owner preserved");
 if(handoff||caller_fault_stage)check(jyt_runtime_last_failure_kind()==JYT_FAILURE_USER,"USER category preserved");
 jyt_runtime_error_silence_pop();jyt_runtime_clear_error();jyt_owned_values_close(&parent);
}
static void data(JytValue input,int canonical,int sds,const char *ordinary,const char *sorted){
 size_t credits=refs(input);const char *expected=canonical?sorted:ordinary;char *out=invoke(&input,canonical,sds);
 check(strlen(out)==strlen(expected)&&!memcmp(out,expected,strlen(expected)),"unchanged JSON data bytes");if(sds)check(jyt_sds_length(out)==strlen(expected),"finished SDS counted length");
 output_free(out,sds);check(refs(input)==credits,"borrowed input after output retirement");
 out=invoke(&input,canonical,sds);jyt_value_release(input);check(!strcmp(out,expected),"output survives input retirement");output_free(out,sds);check(live()==0,"normal output ownership retired");
}
static void builder(int sds,int growing){
 JytRuntimeRecovery recovery;JytFrameCleanup *before=jyt_thread_errors.frames;volatile int returned=0;
 jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
 if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){
  JytBuffer buffer;if(sds)jyt_buffer_init_sds(&buffer);else jyt_buffer_init(&buffer);void *slots[]={&buffer};JytFrameCleanup frame;jyt_frame_cleanup_push(&frame,slots,"b",1);
  if(growing)for(int i=0;i<1024;i++)jyt_buffer_append_char(&buffer,'x');
  jyt_runtime_fail(JYT_FAILURE_USER,"builder first USER");returned=1;
 }
 jyt_runtime_recovery_pop(&recovery,returned?0:1);check(!returned&&jyt_thread_errors.count==1,"builder first failure");check(jyt_thread_errors.frames==before&&live()==0,"builder allocation base released");jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
 /* Finished SDS storage has detached from the builder and stays live after its
  * empty owner is closed. No finished String destructor is used by b. */
 if(sds){JytBuffer buffer;jyt_buffer_init_sds(&buffer);void *slots[]={&buffer};JytFrameCleanup frame;jyt_frame_cleanup_push(&frame,slots,"b",1);if(growing)jyt_buffer_append(&buffer,"finished allocated SDS payload");char *out=jyt_buffer_finish_sds(&buffer);jyt_frame_cleanup_pop(&frame);check(buffer.data==NULL,"SDS finish detaches builder");check(jyt_sds_length(out)==(growing?30u:0u),"finished SDS retains bytes");jyt_llvm_release_string_ptr(out);}
}
int main(int argc,char **argv){
 jyt_runtime_init();const char *scenario=argc>1?argv[1]:"data";int canonical=argc>2?atoi(argv[2]):1,sds=argc>3?atoi(argv[3]):1;
 JytValue owner=jyt_string("long borrowed compiler-node owner remains live");
 if(!strcmp(scenario,"data")){
  data(jyt_nil(),canonical,sds,"null","null");data(jyt_string(""),canonical,sds,"\"\"","\"\"");data(jyt_string("é💫"),canonical,sds,"\"é💫\"","\"é💫\"");data(jyt_string_from_range("A\0B",3),canonical,sds,"\"A\\u0000B\"","\"A\\u0000B\"");
  data(hey_json_from_cstr("{\"z\":9223372036854775808,\"a\\u0000z\":[true,null,2.5]}"),canonical,sds,"{\"z\":9223372036854775808,\"a\\u0000z\":[true,null,2.5]}","{\"a\\u0000z\":[true,null,2.5],\"z\":9223372036854775808}");
  char *empty=invoke(NULL,canonical,sds);check(!strcmp(empty,"null"),"NULL borrowed input");output_free(empty,sds);
 }else if(!strcmp(scenario,"builder")){for(int i=0;i<20;i++){builder(sds,canonical);}}
 else if(!strcmp(scenario,"callers")){
  JytValue input=hey_json_from_cstr("{\"z\":1,\"a\":\"é\\u0000tail\"}");char *inspect=hey_llvm_debug_inspect_alloc(&input);check(!strcmp(inspect,"{\"z\":1,\"a\":\"é\\u0000tail\"}"),"debug inspect retains data semantics");json_observed_free(inspect);
  JytValue event=jyt_json_empty_object();event=jyt_json_put_key(event,"name",jyt_string("event"));event=jyt_json_put_key(event,"fields",jyt_value_clone(input));char *line=hey_llvm_debug_log_line_string(&event);check(!strcmp(line,"event {\"z\":1,\"a\":\"é\\u0000tail\"}"),"debug log data semantics");jyt_llvm_release_string_ptr(line);jyt_value_release(event);
  const char *directory=getenv("JSON_RECOVERY_OUT");check(directory!=NULL,"explicit job output directory");if(!directory)return 91;char path[512];snprintf(path,sizeof(path),"%s/package-%d-%d.json",directory,sds,canonical);char error[512]={0};check(hpkg_write_json_atomic(path,input,error,sizeof(error)),"live package JSON publication");FILE *file=fopen(path,"rb");check(file!=NULL,"package output exists");char bytes[256]={0};if(file){size_t n=fread(bytes,1,sizeof(bytes)-1,file);bytes[n]=0;fclose(file);}check(!strcmp(bytes,"{\"a\":\"é\\u0000tail\",\"z\":1}\n"),"canonical package data bytes");jyt_value_release(input);
 }else{
  JytValue input=jyt_json_empty_object();input=jyt_json_put_key(input,"a",jyt_string("long prefix before failing child ensures actual output grows beyond initial capacity: 01234567890123456789012345678901234567890123456789012345678901234567890123456789"));
  if(!strcmp(scenario,"secret")||!strcmp(scenario,"log-secret"))input=jyt_json_put_key(input,"z",jyt_secret_new_builtin(jyt_string("must not render")));
  else if(strstr(scenario,"borrow")){jyt_value_release(input);input=hey_compiler_node_borrow_handle_create(jyt_value_clone(owner),&owner);}
else {check(!strcmp(scenario,"handoff")||strstr(scenario,"-user"),"known scenario");input=jyt_json_put_key(input,"z",jyt_string_from_range("A\0B",3));handoff=!strcmp(scenario,"handoff");}
if(!strcmp(scenario,"log-name-user"))caller_fault_stage=1;
if(!strcmp(scenario,"log-fields-user"))caller_fault_stage=2;
if(!strcmp(scenario,"log-json-user"))caller_fault_stage=3;
if(sds==2&&input.kind!=HEY_COMPILER_NODE_BORROW){JytValue event=jyt_json_empty_object();event=jyt_json_put_key(event,"name",jyt_string("allocated long debug event name"));event=jyt_json_put_key(event,"fields",input);input=event;}
  for(int i=0;i<20;i++)failure(&input,canonical,sds,(handoff||caller_fault_stage)?"borrowed JSON first USER":strstr(scenario,"secret")?"Json.encode refuses a Secret":sds==2?"expects a JSON object":"compiler-node borrow cannot be serialized");
  jyt_value_release(input);if(!strstr(scenario,"borrow")&&caller_fault_stage!=1&&caller_fault_stage!=2)check(reallocated>=20,"actual buffer growth exercised");
  if(handoff||caller_fault_stage)check(injections==20&&after_failure==0,"once and no effect after failure");
 }
 check(refs(owner)==1,"borrow source never promoted");jyt_value_release(owner);check(live()==0&&observed==retired,"final native resources balanced");printf("JSON borrowed %s live=%zu resources=%zu/%zu realloc=%zu moved=%zu\n",failed?"FAIL":"PASS",live(),observed,retired,reallocated,moved);jyt_runtime_shutdown();return failed?91:0;
}
