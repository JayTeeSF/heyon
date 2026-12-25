#include "json_canonical_owners_runtime.c"
static void *json_live[4096];
static int failed,handoff,after_failure,injections;
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"JSON owners: %s\n",why);failed=1;}}
static void json_observe(void *p){if(!p)return;for(size_t i=0;i<4096;i++)if(!json_live[i]){json_live[i]=p;return;}abort();}
static void json_observed_free(void *p){if(p)for(size_t i=0;i<4096;i++)if(json_live[i]==p){json_live[i]=NULL;break;}free(p);}
static void *json_observed_realloc(void *p,size_t n){size_t found=4096;for(size_t i=0;i<4096;i++)if(p&&json_live[i]==p){found=i;break;}void *out=realloc(p,n);if(out&&found<4096)json_live[found]=out;return out;}
static size_t live(void){size_t n=0;for(size_t i=0;i<4096;i++)if(json_live[i])n++;return n;}
static void json_handoff_fault(void){if(handoff){injections++;hey_runtime_fail(HEY_FAILURE_USER,"canonical handoff first USER");after_failure++;}}
static HeyValue invoke(HeyValue input,int canonical){return canonical?hey_json_stringify_canonical(input):hey_json_stringify(input);}
static void failure(HeyValue input,int canonical,const char *message){
 HeyRuntimeRecovery recovery;HeyFrameCleanup *before=hey_thread_errors.frames;volatile int returned=0;
 hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
 if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){HeyValue out=invoke(hey_value_clone(input),canonical);hey_value_release(out);returned=1;}
 hey_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&hey_thread_errors.count==1,"exactly one managed failure");check(strstr(hey_runtime_last_error_message(),message)!=NULL,"first diagnostic");
 check(hey_thread_errors.frames==before,"frame restored");check(live()==0,"all actual malloc buffers and sorted views retired");
 if(handoff)check(hey_runtime_last_failure_kind()==HEY_FAILURE_USER,"USER category preserved");
 hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
int main(int argc,char **argv){
 hey_runtime_init();const char *scenario=argc>1?argv[1]:"data";int canonical=argc>2?atoi(argv[2]):1;
 HeyValue owner=hey_string("long borrowed compiler-node owner remains live");
 HeyValue input=hey_json_empty_object();
 input=hey_json_put_key(input,"a",hey_string("long prefix before actual failing child with enough bytes to realloc serializer output beyond its initial capacity: 012345678901234567890123456789012345678901234567890123456789"));
 if(!strcmp(scenario,"secret"))input=hey_json_put_key(input,"z",hey_secret_new_builtin(hey_string("must never appear")));
 else if(!strcmp(scenario,"borrow")){hey_value_release(input);input=hey_compiler_node_borrow_handle_create(hey_value_clone(owner),&owner);}
 else input=hey_json_put_key(input,"z",hey_string_from_range("A\0B",3));
 handoff=!strcmp(scenario,"handoff");
 for(int i=0;i<20;i++){
  long refs=input.kind==HEY_JSON?input.as.json_value->refs:hey_compiler_node_borrow_handle_slot(&input)->refs;
  if(handoff)failure(input,canonical,"canonical handoff first USER");
  else if(!strcmp(scenario,"secret"))failure(input,canonical,"Json.encode refuses a Secret");
  else if(!strcmp(scenario,"borrow"))failure(input,canonical,"compiler-node borrow cannot be serialized");
  else {HeyValue out=invoke(hey_value_clone(input),canonical);check(out.kind==HEY_STRING&&strstr(hey_string_value_data(&out),"A\\u0000B")!=NULL,"counted NUL encoded as JSON data");hey_value_release(out);check(live()==0,"normal buffers retired");}
  check((input.kind==HEY_JSON?input.as.json_value->refs:hey_compiler_node_borrow_handle_slot(&input)->refs)==refs,"original input remains borrowed");
 }
 if(handoff)check(injections==20&&after_failure==0,"once and no effect after failure");
 hey_value_release(input);check(hey_sds_refs(hey_string_value_data(&owner))==1,"borrow handle retired without promoting source");hey_value_release(owner);
 check(live()==0,"final actual resource balance");printf("JSON canonical owners %s live=%zu\n",failed?"FAIL":"PASS",live());hey_runtime_shutdown();return failed?91:0;
}
