#include "text_case_runtime.c"
extern HeyStr hey_fn_lower_value(HeyValue *),hey_fn_upper_value(HeyValue *);
extern HeyStr hey_fn_lower_once(HeyValue *),hey_fn_upper_once(HeyValue *);
extern HeyStr hey_fn_lower_after(HeyValue *),hey_fn_upper_after(HeyValue *);
extern HeyValue *hey_fn_lower_prefix(HeyValue *),*hey_fn_upper_prefix(HeyValue *);
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"text transport: %s\n",why);exit(91);}}
static HeyStr convert(HeyValue *input,int upper){return upper?hey_fn_upper_value(input):hey_fn_lower_value(input);}
static void text(HeyStr result,const char *expected,size_t length){check(result.length==length&&!memcmp(hey_str_data(&result),expected,length),"exact counted bytes");}
static void encode(const char *input,size_t length,const char *lower,const char *upper){
 for(int which=0;which<2;which++){
  HeyValue source=hey_string_from_range(input,length);HeyValue alias=hey_value_clone(source);
  HeyStr result=convert(&source,which);text(result,which?upper:lower,length);hey_str_release(&result);
  check(hey_string_value_length(&source)==length&&!memcmp(hey_string_value_data(&source),input,length),"input survives output retirement");
  result=convert(&source,which);hey_value_release(source);hey_value_release(alias);text(result,which?upper:lower,length);hey_str_release(&result);
 }
}
static void failure(HeyValue *input,int upper,int prefix,const char *message){
 HeyFrameCleanup *before=hey_thread_errors.frames;HeyRuntimeRecovery recovery;volatile int returned=0;
 hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
 if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){if(prefix){HeyValue *out=upper?hey_fn_upper_prefix(input):hey_fn_lower_prefix(input);hey_llvm_release_value_ptr(out);}else{HeyStr out=upper?hey_fn_upper_after(input):hey_fn_lower_after(input);hey_str_release(&out);}returned=1;}
 hey_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&hey_thread_errors.count==1,"first managed failure");
 if(!strstr(hey_runtime_last_error_message(),message))fprintf(stderr,"expected %s; got %s\n",message,hey_runtime_last_error_message());
 check(strstr(hey_runtime_last_error_message(),message)!=NULL,"original diagnostic");check(hey_thread_errors.frames==before,"caller owners restored");
 hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
int main(void){
 hey_runtime_init();
 encode("",0,"","");encode("aBzZ09!",7,"abzz09!","ABZZ09!");encode("A\0bZ",4,"a\0bz","A\0BZ");
 encode("\xc3\x89" "aZ" "\xe2\x98\x83",7,"\xc3\x89" "az" "\xe2\x98\x83","\xc3\x89" "AZ" "\xe2\x98\x83");
 encode("UNCHANGED UPPER LONG STORAGE",28,"unchanged upper long storage","UNCHANGED UPPER LONG STORAGE");
 encode("unchanged lower long storage",28,"unchanged lower long storage","UNCHANGED LOWER LONG STORAGE");
 HeyValue observed=hey_string("aB");HeyStr result=hey_fn_lower_once(&observed);text(result,"ab",2);hey_str_release(&result);result=hey_fn_upper_once(&observed);text(result,"AB",2);hey_str_release(&result);
 case_wrong_result=1;failure(&observed,0,0,"String");failure(&observed,1,0,"String");case_wrong_result=0;hey_value_release(observed);
 HeyValue bads[]={hey_nil(),hey_int(7),hey_float(2.5),hey_bool(1),hey_json_from_cstr("{\"retained\":\"long invalid input map payload\"}"),hey_secret_new_builtin(hey_string("never render this secret"))};
 for(size_t b=0;b<sizeof(bads)/sizeof(bads[0]);b++){for(int repeat=0;repeat<20;repeat++){failure(&bads[b],0,0,"Text.lower expects a string");failure(&bads[b],1,0,"Text.upper expects a string");failure(&bads[b],0,1,"Text.lower expects a string");failure(&bads[b],1,1,"Text.upper expects a string");}hey_value_release(bads[b]);}
 HeyValue owned=hey_string("compiler node borrow remains original");HeyValue borrow=hey_compiler_node_borrow_handle_create(hey_value_clone(owned),&owned);
 failure(&borrow,0,0,"Text.lower expects a string");failure(&borrow,1,0,"Text.upper expects a string");
 check(hey_compiler_node_borrow_peek(borrow).kind==HEY_STRING,"borrow usable");hey_value_release(borrow);if(hey_sds_refs(hey_string_value_data(&owned))!=1)fprintf(stderr,"TEXT_BORROW_SOURCE refs=%zu expected=1\n",(size_t)hey_sds_refs(hey_string_value_data(&owned)));check(hey_sds_refs(hey_string_value_data(&owned))==1,"borrowed source credit restored");hey_value_release(owned);
 check(case_sds_born==case_sds_dead,"all actual SDS backings retired");hey_runtime_shutdown();printf("Text value transport PASS SDS=%llu/%llu\n",case_sds_born,case_sds_dead);return 0;
}
