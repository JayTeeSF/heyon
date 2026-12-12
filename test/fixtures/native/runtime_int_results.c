#include "int_result_runtime.c"
extern JytValue *hey_fn_strict_value(JytValue *),*hey_fn_public_value(JytValue *),*hey_fn_public_checked(JytValue *),*hey_fn_original_int(JytValue *),*hey_fn_strict_once(JytValue *),*hey_fn_strict_prefix(JytValue *),*hey_fn_strict_after(JytValue *);
extern JytValue *hey_fn_divided(JytValue *,JytValue *),*hey_fn_divided_checked(JytValue *,JytValue *),*hey_fn_div_once(JytValue *,JytValue *),*hey_fn_div_prefix(JytValue *,JytValue *),*hey_fn_div_after(JytValue *,JytValue *);
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"runtime Int result: %s\n",why);exit(91);}}
static JytValue number(const char *s){JytValue v=jyt_nil();check(jyt_bigint_parse_decimal(s,strlen(s),&v),"test integer");return v;}
static void equal(JytValue *v,const char *s){JytValue expected=number(s);check(v&&jyt_value_is_int(*v)&&jyt_int_compare_any(*v,expected)==0,"exact Int result");jyt_value_release(expected);}
static void parse(const char *s,const char *expected,int strict){
 JytValue input=jyt_string(s);JytValue *r=strict?hey_fn_strict_value(&input):hey_fn_public_checked(&input);equal(r,expected);jyt_llvm_release_value_ptr(r);
 check(jyt_string_value_length(&input)==strlen(s)&&!memcmp(jyt_string_value_data(&input),s,strlen(s)),"parser input preserved");
 r=strict?hey_fn_strict_value(&input):hey_fn_public_checked(&input);jyt_value_release(input);equal(r,expected);jyt_llvm_release_value_ptr(r);
}
static void divide(const char *a,const char *b,const char *expected){
 JytValue left=number(a),right=number(b);JytValue *r=hey_fn_divided(&left,&right);equal(r,expected);jyt_llvm_release_value_ptr(r);
 r=hey_fn_divided_checked(&left,&right);jyt_value_release(left);jyt_value_release(right);equal(r,expected);jyt_llvm_release_value_ptr(r);
}
static void failure(JytValue *left,JytValue *right,int operation,int prefix,const char *message){
 JytFrameCleanup *before=jyt_thread_errors.frames;JytRuntimeRecovery recovery;volatile int returned=0;jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
 if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){JytValue *out=operation?(prefix?hey_fn_div_prefix(left,right):hey_fn_div_after(left,right)):(prefix?hey_fn_strict_prefix(left):hey_fn_strict_after(left));jyt_llvm_release_value_ptr(out);returned=1;}
 jyt_runtime_recovery_pop(&recovery,returned?0:1);check(!returned&&jyt_thread_errors.count==1,"first managed error");if(!strstr(jyt_runtime_last_error_message(),message))fprintf(stderr,"expected %s got %s\n",message,jyt_runtime_last_error_message());check(strstr(jyt_runtime_last_error_message(),message)!=NULL,"original error");check(jyt_thread_errors.frames==before,"outer owners restored");jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
}
int main(void){
 jyt_runtime_init();
 parse("0","0",1);parse("-7","-7",1);parse("9223372036854775807","9223372036854775807",1);parse("-9223372036854775808","-9223372036854775808",1);
 parse("9223372036854775808","9223372036854775808",0);parse("-184467440737095516160000000000","-184467440737095516160000000000",0);
 JytValue big=number("184467440737095516160000000000");JytValue *out=hey_fn_original_int(&big);jyt_value_release(big);equal(out,"184467440737095516160000000000");jyt_llvm_release_value_ptr(out);
 divide("-7","2","-3");divide("7","-2","-3");divide("-7","-2","3");divide("-9223372036854775808","-1","9223372036854775808");divide("18446744073709551616","2","9223372036854775808");divide("-18446744073709551616","3","-6148914691236517205");
 JytValue text=jyt_string("42"),left=jyt_int(-7),right=jyt_int(2);out=hey_fn_strict_once(&text);equal(out,"42");jyt_llvm_release_value_ptr(out);jyt_value_release(text);out=hey_fn_div_once(&left,&right);equal(out,"-3");jyt_llvm_release_value_ptr(out);
 const char *bad_texts[]={"", " 42", "42 ", "1x"};for(size_t i=0;i<sizeof(bad_texts)/sizeof(bad_texts[0]);i++){JytValue v=jyt_string(bad_texts[i]);failure(&v,NULL,0,0,"parse_int found invalid integer text");jyt_value_release(v);}
 JytValue nul=jyt_string_from_range("1\0x",3);failure(&nul,NULL,0,1,"parse_int found invalid integer text");jyt_value_release(nul);
 JytValue too_big=jyt_string("9223372036854775808");failure(&too_big,NULL,0,1,"outside the 64-bit range");jyt_value_release(too_big);
 JytValue invalid=jyt_string("not an integer"),nil_result_input=jyt_string("not-an-int");out=hey_fn_public_value(&nil_result_input);check(out->kind==JYT_NIL,"public invalid parser returns nil");jyt_llvm_release_value_ptr(out);jyt_value_release(nil_result_input);
 JytValue secret=jyt_secret_new_builtin(jyt_string("never render this secret"));JytValue zero=jyt_int(0),one=jyt_int(1),float_value=jyt_float(2.5);
 for(int i=0;i<20;i++){failure(&secret,NULL,0,1,"parse_int expects a string");failure(&invalid,&secret,1,1,"div expects two integers");failure(&float_value,&one,1,0,"div expects two integers");failure(&one,&zero,1,1,"div by zero");}
 check(jyt_sds_refs(jyt_string_value_data(&invalid))==1,"div invalid source credit");jyt_value_release(invalid);jyt_value_release(secret);
 JytValue owned=jyt_string("compiler borrow lifetime source");JytValue borrow=hey_compiler_node_borrow_handle_create(jyt_value_clone(owned),&owned);failure(&borrow,NULL,0,0,"parse_int expects a string");failure(&borrow,&one,1,0,"div expects two integers");check(hey_compiler_node_borrow_peek(borrow).kind==JYT_STRING,"borrow usable");jyt_value_release(borrow);check(jyt_sds_refs(jyt_string_value_data(&owned))==1,"borrow credit restored");jyt_value_release(owned);
 check(int_sds_born==int_sds_dead,"all SDS owners retired");jyt_runtime_shutdown();printf("Runtime Int results PASS SDS=%llu/%llu\n",int_sds_born,int_sds_dead);return 0;
}
