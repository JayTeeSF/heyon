#include "json_canonical_owners_runtime.c"
static void *json_live[4096];
static int failed,handoff,after_failure,injections;
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"JSON owners: %s\n",why);failed=1;}}
static void json_observe(void *p){if(!p)return;for(size_t i=0;i<4096;i++)if(!json_live[i]){json_live[i]=p;return;}abort();}
static void json_observed_free(void *p){if(p)for(size_t i=0;i<4096;i++)if(json_live[i]==p){json_live[i]=NULL;break;}free(p);}
static void *json_observed_realloc(void *p,size_t n){size_t found=4096;for(size_t i=0;i<4096;i++)if(p&&json_live[i]==p){found=i;break;}void *out=realloc(p,n);if(out&&found<4096)json_live[found]=out;return out;}
static size_t live(void){size_t n=0;for(size_t i=0;i<4096;i++)if(json_live[i])n++;return n;}
static void json_handoff_fault(void){if(handoff){injections++;jyt_runtime_fail(JYT_FAILURE_USER,"canonical handoff first USER");after_failure++;}}
static JytValue invoke(JytValue input,int canonical){return canonical?jyt_json_stringify_canonical(input):jyt_json_stringify(input);}
static void failure(JytValue input,int canonical,const char *message){
 JytRuntimeRecovery recovery;JytFrameCleanup *before=jyt_thread_errors.frames;volatile int returned=0;
 jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
 if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){JytValue out=invoke(jyt_value_clone(input),canonical);jyt_value_release(out);returned=1;}
 jyt_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&jyt_thread_errors.count==1,"exactly one managed failure");check(strstr(jyt_runtime_last_error_message(),message)!=NULL,"first diagnostic");
 check(jyt_thread_errors.frames==before,"frame restored");check(live()==0,"all actual malloc buffers and sorted views retired");
 if(handoff)check(jyt_runtime_last_failure_kind()==JYT_FAILURE_USER,"USER category preserved");
 jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
}
int main(int argc,char **argv){
 jyt_runtime_init();const char *scenario=argc>1?argv[1]:"data";int canonical=argc>2?atoi(argv[2]):1;
 JytValue owner=jyt_string("long borrowed compiler-node owner remains live");
 JytValue input=jyt_json_empty_object();
 input=jyt_json_put_key(input,"a",jyt_string("long prefix before actual failing child with enough bytes to realloc serializer output beyond its initial capacity: 012345678901234567890123456789012345678901234567890123456789"));
 if(!strcmp(scenario,"secret"))input=jyt_json_put_key(input,"z",jyt_secret_new_builtin(jyt_string("must never appear")));
 else if(!strcmp(scenario,"borrow")){jyt_value_release(input);input=hey_compiler_node_borrow_handle_create(jyt_value_clone(owner),&owner);}
 else input=jyt_json_put_key(input,"z",jyt_string_from_range("A\0B",3));
 handoff=!strcmp(scenario,"handoff");
 for(int i=0;i<20;i++){
  long refs=input.kind==JYT_JSON?input.as.json_value->refs:hey_compiler_node_borrow_handle_slot(&input)->refs;
  if(handoff)failure(input,canonical,"canonical handoff first USER");
  else if(!strcmp(scenario,"secret"))failure(input,canonical,"Json.encode refuses a Secret");
  else if(!strcmp(scenario,"borrow"))failure(input,canonical,"compiler-node borrow cannot be serialized");
  else {JytValue out=invoke(jyt_value_clone(input),canonical);check(out.kind==JYT_STRING&&strstr(jyt_string_value_data(&out),"A\\u0000B")!=NULL,"counted NUL encoded as JSON data");jyt_value_release(out);check(live()==0,"normal buffers retired");}
  check((input.kind==JYT_JSON?input.as.json_value->refs:hey_compiler_node_borrow_handle_slot(&input)->refs)==refs,"original input remains borrowed");
 }
 if(handoff)check(injections==20&&after_failure==0,"once and no effect after failure");
 jyt_value_release(input);check(jyt_sds_refs(jyt_string_value_data(&owner))==1,"borrow handle retired without promoting source");jyt_value_release(owner);
 check(live()==0,"final actual resource balance");printf("JSON canonical owners %s live=%zu\n",failed?"FAIL":"PASS",live());jyt_runtime_shutdown();return failed?91:0;
}
