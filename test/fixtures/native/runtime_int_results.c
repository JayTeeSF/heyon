#include "int_result_runtime.c"
extern HeyValue *hey_fn_strict_value(HeyValue *),*hey_fn_public_value(HeyValue *),*hey_fn_public_checked(HeyValue *),*hey_fn_original_int(HeyValue *),*hey_fn_strict_once(HeyValue *),*hey_fn_strict_prefix(HeyValue *),*hey_fn_strict_after(HeyValue *);
extern HeyValue *hey_fn_divided(HeyValue *,HeyValue *),*hey_fn_divided_checked(HeyValue *,HeyValue *),*hey_fn_div_once(HeyValue *,HeyValue *),*hey_fn_div_prefix(HeyValue *,HeyValue *),*hey_fn_div_after(HeyValue *,HeyValue *);
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"runtime Int result: %s\n",why);exit(91);}}
static HeyValue number(const char *s){HeyValue v=hey_nil();check(hey_bigint_parse_decimal(s,strlen(s),&v),"test integer");return v;}
static void equal(HeyValue *v,const char *s){HeyValue expected=number(s);check(v&&hey_value_is_int(*v)&&hey_int_compare_any(*v,expected)==0,"exact Int result");hey_value_release(expected);}
static void parse(const char *s,const char *expected,int strict){
 HeyValue input=hey_string(s);HeyValue *r=strict?hey_fn_strict_value(&input):hey_fn_public_checked(&input);equal(r,expected);hey_llvm_release_value_ptr(r);
 check(hey_string_value_length(&input)==strlen(s)&&!memcmp(hey_string_value_data(&input),s,strlen(s)),"parser input preserved");
 r=strict?hey_fn_strict_value(&input):hey_fn_public_checked(&input);hey_value_release(input);equal(r,expected);hey_llvm_release_value_ptr(r);
}
static void divide(const char *a,const char *b,const char *expected){
 HeyValue left=number(a),right=number(b);HeyValue *r=hey_fn_divided(&left,&right);equal(r,expected);hey_llvm_release_value_ptr(r);
 r=hey_fn_divided_checked(&left,&right);hey_value_release(left);hey_value_release(right);equal(r,expected);hey_llvm_release_value_ptr(r);
}
static void failure(HeyValue *left,HeyValue *right,int operation,int prefix,const char *message){
 HeyFrameCleanup *before=hey_thread_errors.frames;HeyRuntimeRecovery recovery;volatile int returned=0;hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
 if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){HeyValue *out=operation?(prefix?hey_fn_div_prefix(left,right):hey_fn_div_after(left,right)):(prefix?hey_fn_strict_prefix(left):hey_fn_strict_after(left));hey_llvm_release_value_ptr(out);returned=1;}
 hey_runtime_recovery_pop(&recovery,returned?0:1);check(!returned&&hey_thread_errors.count==1,"first managed error");if(!strstr(hey_runtime_last_error_message(),message))fprintf(stderr,"expected %s got %s\n",message,hey_runtime_last_error_message());check(strstr(hey_runtime_last_error_message(),message)!=NULL,"original error");check(hey_thread_errors.frames==before,"outer owners restored");hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
int main(void){
 hey_runtime_init();
 parse("0","0",1);parse("-7","-7",1);parse("9223372036854775807","9223372036854775807",1);parse("-9223372036854775808","-9223372036854775808",1);
 parse("9223372036854775808","9223372036854775808",0);parse("-184467440737095516160000000000","-184467440737095516160000000000",0);
 HeyValue big=number("184467440737095516160000000000");HeyValue *out=hey_fn_original_int(&big);hey_value_release(big);equal(out,"184467440737095516160000000000");hey_llvm_release_value_ptr(out);
 divide("-7","2","-3");divide("7","-2","-3");divide("-7","-2","3");divide("-9223372036854775808","-1","9223372036854775808");divide("18446744073709551616","2","9223372036854775808");divide("-18446744073709551616","3","-6148914691236517205");
 HeyValue text=hey_string("42"),left=hey_int(-7),right=hey_int(2);out=hey_fn_strict_once(&text);equal(out,"42");hey_llvm_release_value_ptr(out);hey_value_release(text);out=hey_fn_div_once(&left,&right);equal(out,"-3");hey_llvm_release_value_ptr(out);
 const char *bad_texts[]={"", " 42", "42 ", "1x"};for(size_t i=0;i<sizeof(bad_texts)/sizeof(bad_texts[0]);i++){HeyValue v=hey_string(bad_texts[i]);failure(&v,NULL,0,0,"parse_int found invalid integer text");hey_value_release(v);}
 HeyValue nul=hey_string_from_range("1\0x",3);failure(&nul,NULL,0,1,"parse_int found invalid integer text");hey_value_release(nul);
 HeyValue too_big=hey_string("9223372036854775808");failure(&too_big,NULL,0,1,"outside the 64-bit range");hey_value_release(too_big);
 HeyValue invalid=hey_string("not an integer"),nil_result_input=hey_string("not-an-int");out=hey_fn_public_value(&nil_result_input);check(out->kind==HEY_NIL,"public invalid parser returns nil");hey_llvm_release_value_ptr(out);hey_value_release(nil_result_input);
 HeyValue secret=hey_secret_new_builtin(hey_string("never render this secret"));HeyValue zero=hey_int(0),one=hey_int(1),float_value=hey_float(2.5);
 for(int i=0;i<20;i++){failure(&secret,NULL,0,1,"parse_int expects a string");failure(&invalid,&secret,1,1,"div expects two integers");failure(&float_value,&one,1,0,"div expects two integers");failure(&one,&zero,1,1,"div by zero");}
 check(hey_sds_refs(hey_string_value_data(&invalid))==1,"div invalid source credit");hey_value_release(invalid);hey_value_release(secret);
 HeyValue owned=hey_string("compiler borrow lifetime source");HeyValue borrow=hey_compiler_node_borrow_handle_create(hey_value_clone(owned),&owned);failure(&borrow,NULL,0,0,"parse_int expects a string");failure(&borrow,&one,1,0,"div expects two integers");check(hey_compiler_node_borrow_peek(borrow).kind==HEY_STRING,"borrow usable");hey_value_release(borrow);check(hey_sds_refs(hey_string_value_data(&owned))==1,"borrow credit restored");hey_value_release(owned);
 check(int_sds_born==int_sds_dead,"all SDS owners retired");hey_runtime_shutdown();printf("Runtime Int results PASS SDS=%llu/%llu\n",int_sds_born,int_sds_dead);return 0;
}
