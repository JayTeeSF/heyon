#include "json_canonical_runtime.c"
extern JytStr hey_fn_canonical_value(JytValue *),hey_fn_canonical_once(JytValue *),hey_fn_canonical_after(JytValue *);
extern JytValue *hey_fn_canonical_prefix(JytValue *);
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"canonical transport: %s\n",why);exit(91);}}
static void text(JytStr result,const char *expected){check(result.length==strlen(expected)&&!memcmp(jyt_str_data(&result),expected,result.length),"exact canonical data");}
static void encode(JytValue input,const char *expected){
 JytStr result=hey_fn_canonical_value(&input);text(result,expected);jyt_str_release(&result);
 result=hey_fn_canonical_value(&input);jyt_value_release(input);text(result,expected);jyt_str_release(&result);
}
static void failure(JytValue *input,int prefix,const char *message){
 JytFrameCleanup *before=jyt_thread_errors.frames;JytRuntimeRecovery recovery;volatile int returned=0;
 jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
 if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){if(prefix){JytValue *out=hey_fn_canonical_prefix(input);jyt_llvm_release_value_ptr(out);}else{JytStr out=hey_fn_canonical_after(input);jyt_str_release(&out);}returned=1;}
 jyt_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&jyt_thread_errors.count==1,"first managed failure");if(!strstr(jyt_runtime_last_error_message(),message))fprintf(stderr,"expected %s; got %s\n",message,jyt_runtime_last_error_message());check(strstr(jyt_runtime_last_error_message(),message)!=NULL,"original failure diagnostic");check(jyt_thread_errors.frames==before,"caller owners restored");
 jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
}
int main(void){
 jyt_runtime_init();
 encode(jyt_nil(),"null");encode(jyt_bool(0),"false");encode(jyt_bool(1),"true");encode(jyt_int(7),"7");encode(jyt_float(2.5),"2.5");
 encode(hey_json_from_cstr("9223372036854775808"),"9223372036854775808");
 encode(jyt_string(""),"\"\"");encode(jyt_string("short"),"\"short\"");encode(jyt_string_from_range("A\0B",3),"\"A\\u0000B\"");
 encode(jyt_string("a long allocated canonical input remains alive after result retirement"),"\"a long allocated canonical input remains alive after result retirement\"");
 JytValue map=hey_json_from_cstr("{\"z\": [1,true,null], \"a\": \"long retained text\"}");
 JytStr out=hey_fn_canonical_once(&map);text(out,"{\"a\":\"long retained text\",\"z\":[1,true,null]}");jyt_str_release(&out);
 encode(map,"{\"a\":\"long retained text\",\"z\":[1,true,null]}");
 encode(hey_json_from_cstr("{\"b\":1,\"a\\u0000z\":2,\"a\":3}"),"{\"a\":3,\"a\\u0000z\":2,\"b\":1}");
 JytValue valid=jyt_int(7);json_wrong_result=1;failure(&valid,0,"String");json_wrong_result=0;
 JytValue secret=jyt_secret_new_builtin(jyt_string("never render this secret"));
 for(int i=0;i<20;i++){failure(&secret,0,"Json.encode refuses a Secret");failure(&secret,1,"Json.encode refuses a Secret");}jyt_value_release(secret);
 JytValue owned=jyt_string("compiler node borrow source must remain original");JytValue borrow=hey_compiler_node_borrow_handle_create(jyt_value_clone(owned),&owned);
 failure(&borrow,0,"compiler-node borrow cannot be serialized");failure(&borrow,1,"compiler-node borrow cannot be stored in an array");
 check(hey_compiler_node_borrow_peek(borrow).kind==JYT_STRING,"borrow remains usable");jyt_value_release(borrow);check(jyt_sds_refs(jyt_string_value_data(&owned))==1,"borrowed source not promoted");jyt_value_release(owned);
 check(json_sds_born==json_sds_dead,"all actual SDS backings retired");jyt_runtime_shutdown();printf("JSON canonical transport PASS SDS=%llu/%llu\n",json_sds_born,json_sds_dead);return 0;
}
