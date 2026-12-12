#include "text_case_runtime.c"
extern JytStr hey_fn_lower_value(JytValue *),hey_fn_upper_value(JytValue *);
extern JytStr hey_fn_lower_once(JytValue *),hey_fn_upper_once(JytValue *);
extern JytStr hey_fn_lower_after(JytValue *),hey_fn_upper_after(JytValue *);
extern JytValue *hey_fn_lower_prefix(JytValue *),*hey_fn_upper_prefix(JytValue *);
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"text transport: %s\n",why);exit(91);}}
static JytStr convert(JytValue *input,int upper){return upper?hey_fn_upper_value(input):hey_fn_lower_value(input);}
static void text(JytStr result,const char *expected,size_t length){check(result.length==length&&!memcmp(jyt_str_data(&result),expected,length),"exact counted bytes");}
static void encode(const char *input,size_t length,const char *lower,const char *upper){
 for(int which=0;which<2;which++){
  JytValue source=jyt_string_from_range(input,length);JytValue alias=jyt_value_clone(source);
  JytStr result=convert(&source,which);text(result,which?upper:lower,length);jyt_str_release(&result);
  check(jyt_string_value_length(&source)==length&&!memcmp(jyt_string_value_data(&source),input,length),"input survives output retirement");
  result=convert(&source,which);jyt_value_release(source);jyt_value_release(alias);text(result,which?upper:lower,length);jyt_str_release(&result);
 }
}
static void failure(JytValue *input,int upper,int prefix,const char *message){
 JytFrameCleanup *before=jyt_thread_errors.frames;JytRuntimeRecovery recovery;volatile int returned=0;
 jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
 if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){if(prefix){JytValue *out=upper?hey_fn_upper_prefix(input):hey_fn_lower_prefix(input);jyt_llvm_release_value_ptr(out);}else{JytStr out=upper?hey_fn_upper_after(input):hey_fn_lower_after(input);jyt_str_release(&out);}returned=1;}
 jyt_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&jyt_thread_errors.count==1,"first managed failure");
 if(!strstr(jyt_runtime_last_error_message(),message))fprintf(stderr,"expected %s; got %s\n",message,jyt_runtime_last_error_message());
 check(strstr(jyt_runtime_last_error_message(),message)!=NULL,"original diagnostic");check(jyt_thread_errors.frames==before,"caller owners restored");
 jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
}
int main(void){
 jyt_runtime_init();
 encode("",0,"","");encode("aBzZ09!",7,"abzz09!","ABZZ09!");encode("A\0bZ",4,"a\0bz","A\0BZ");
 encode("\xc3\x89" "aZ" "\xe2\x98\x83",7,"\xc3\x89" "az" "\xe2\x98\x83","\xc3\x89" "AZ" "\xe2\x98\x83");
 encode("UNCHANGED UPPER LONG STORAGE",28,"unchanged upper long storage","UNCHANGED UPPER LONG STORAGE");
 encode("unchanged lower long storage",28,"unchanged lower long storage","UNCHANGED LOWER LONG STORAGE");
 JytValue observed=jyt_string("aB");JytStr result=hey_fn_lower_once(&observed);text(result,"ab",2);jyt_str_release(&result);result=hey_fn_upper_once(&observed);text(result,"AB",2);jyt_str_release(&result);
 case_wrong_result=1;failure(&observed,0,0,"String");failure(&observed,1,0,"String");case_wrong_result=0;jyt_value_release(observed);
 JytValue bads[]={jyt_nil(),jyt_int(7),jyt_float(2.5),jyt_bool(1),hey_json_from_cstr("{\"retained\":\"long invalid input map payload\"}"),jyt_secret_new_builtin(jyt_string("never render this secret"))};
 for(size_t b=0;b<sizeof(bads)/sizeof(bads[0]);b++){for(int repeat=0;repeat<20;repeat++){failure(&bads[b],0,0,"Text.lower expects a string");failure(&bads[b],1,0,"Text.upper expects a string");failure(&bads[b],0,1,"Text.lower expects a string");failure(&bads[b],1,1,"Text.upper expects a string");}jyt_value_release(bads[b]);}
 JytValue owned=jyt_string("compiler node borrow remains original");JytValue borrow=hey_compiler_node_borrow_handle_create(jyt_value_clone(owned),&owned);
 failure(&borrow,0,0,"Text.lower expects a string");failure(&borrow,1,0,"Text.upper expects a string");
 check(hey_compiler_node_borrow_peek(borrow).kind==JYT_STRING,"borrow usable");jyt_value_release(borrow);if(jyt_sds_refs(jyt_string_value_data(&owned))!=1)fprintf(stderr,"TEXT_BORROW_SOURCE refs=%zu expected=1\n",(size_t)jyt_sds_refs(jyt_string_value_data(&owned)));check(jyt_sds_refs(jyt_string_value_data(&owned))==1,"borrowed source credit restored");jyt_value_release(owned);
 check(case_sds_born==case_sds_dead,"all actual SDS backings retired");jyt_runtime_shutdown();printf("Text value transport PASS SDS=%llu/%llu\n",case_sds_born,case_sds_dead);return 0;
}
