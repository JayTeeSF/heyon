#include "json_canonical_runtime.c"
extern HeyStr hey_fn_canonical_value(HeyValue *),hey_fn_canonical_once(HeyValue *),hey_fn_canonical_after(HeyValue *);
extern HeyValue *hey_fn_canonical_prefix(HeyValue *);
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"canonical transport: %s\n",why);exit(91);}}
static void text(HeyStr result,const char *expected){check(result.length==strlen(expected)&&!memcmp(hey_str_data(&result),expected,result.length),"exact canonical data");}
static void encode(HeyValue input,const char *expected){
 HeyStr result=hey_fn_canonical_value(&input);text(result,expected);hey_str_release(&result);
 result=hey_fn_canonical_value(&input);hey_value_release(input);text(result,expected);hey_str_release(&result);
}
static void failure(HeyValue *input,int prefix,const char *message){
 HeyFrameCleanup *before=hey_thread_errors.frames;HeyRuntimeRecovery recovery;volatile int returned=0;
 hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
 if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){if(prefix){HeyValue *out=hey_fn_canonical_prefix(input);hey_llvm_release_value_ptr(out);}else{HeyStr out=hey_fn_canonical_after(input);hey_str_release(&out);}returned=1;}
 hey_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&hey_thread_errors.count==1,"first managed failure");if(!strstr(hey_runtime_last_error_message(),message))fprintf(stderr,"expected %s; got %s\n",message,hey_runtime_last_error_message());check(strstr(hey_runtime_last_error_message(),message)!=NULL,"original failure diagnostic");check(hey_thread_errors.frames==before,"caller owners restored");
 hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
int main(void){
 hey_runtime_init();
 encode(hey_nil(),"null");encode(hey_bool(0),"false");encode(hey_bool(1),"true");encode(hey_int(7),"7");encode(hey_float(2.5),"2.5");
 encode(hey_json_from_cstr("9223372036854775808"),"9223372036854775808");
 encode(hey_string(""),"\"\"");encode(hey_string("short"),"\"short\"");encode(hey_string_from_range("A\0B",3),"\"A\\u0000B\"");
 encode(hey_string("a long allocated canonical input remains alive after result retirement"),"\"a long allocated canonical input remains alive after result retirement\"");
 HeyValue map=hey_json_from_cstr("{\"z\": [1,true,null], \"a\": \"long retained text\"}");
 HeyStr out=hey_fn_canonical_once(&map);text(out,"{\"a\":\"long retained text\",\"z\":[1,true,null]}");hey_str_release(&out);
 encode(map,"{\"a\":\"long retained text\",\"z\":[1,true,null]}");
 encode(hey_json_from_cstr("{\"b\":1,\"a\\u0000z\":2,\"a\":3}"),"{\"a\":3,\"a\\u0000z\":2,\"b\":1}");
 HeyValue valid=hey_int(7);json_wrong_result=1;failure(&valid,0,"String");json_wrong_result=0;
 HeyValue secret=hey_secret_new_builtin(hey_string("never render this secret"));
 for(int i=0;i<20;i++){failure(&secret,0,"Json.encode refuses a Secret");failure(&secret,1,"Json.encode refuses a Secret");}hey_value_release(secret);
 HeyValue owned=hey_string("compiler node borrow source must remain original");HeyValue borrow=hey_compiler_node_borrow_handle_create(hey_value_clone(owned),&owned);
 failure(&borrow,0,"compiler-node borrow cannot be serialized");failure(&borrow,1,"compiler-node borrow cannot be stored in an array");
 check(hey_compiler_node_borrow_peek(borrow).kind==HEY_STRING,"borrow remains usable");hey_value_release(borrow);check(hey_sds_refs(hey_string_value_data(&owned))==1,"borrowed source not promoted");hey_value_release(owned);
 check(json_sds_born==json_sds_dead,"all actual SDS backings retired");hey_runtime_shutdown();printf("JSON canonical transport PASS SDS=%llu/%llu\n",json_sds_born,json_sds_dead);return 0;
}
