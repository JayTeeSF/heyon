#include "mixed_runtime.c"
#include "mixed_symbols.h"
extern JytStr MIX_PREFIX(JytValue*),MIX_SUFFIX(JytValue*),MIX_ONCE(JytValue*,JytValue*),MIX_FIRST(JytValue*,JytValue*),MIX_LATER(JytValue*,JytValue*);
static int failed;
static void check(int ok,const char *message){if(!ok){fprintf(stderr,"mixed String: %s\n",message);failed=1;}}
static void same(JytStr actual,JytValue expected){
 check(expected.kind==JYT_STRING&&jyt_str_length(&actual)==jyt_string_value_length(&expected)&&!memcmp(jyt_str_data(&actual),jyt_string_value_data(&expected),jyt_str_length(&actual)),"counted output");
 jyt_value_release(expected);
#ifndef WITHDRAW_MIXED_RESULT_RELEASE
 jyt_str_release(&actual);
#endif
}
static void fault(JytValue *value,int mode){
 JytFrameCleanup *frame=jyt_thread_errors.frames;unsigned long long live=mixed_sds_born-mixed_sds_dead;
 JytValue zero=jyt_int(0);JytRuntimeRecovery recovery;volatile int returned=0;
 jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
 if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){if(mode==0)(void)MIX_FIRST(&zero,value);else if(mode==1)(void)MIX_LATER(value,&zero);else(void)MIX_PREFIX(value);returned=1;}
 jyt_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&jyt_thread_errors.count==1,"one first error");
 check(strstr(jyt_runtime_last_error_message(),mode==3?"compiler-node borrow":"/ by zero")!=NULL,"original error");
 check(jyt_thread_errors.frames==frame,"frame restoration");check(mixed_sds_born-mixed_sds_dead==live,"fault backing lifetime");
 jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
}
int main(void){
 jyt_runtime_init();JytValue big=jyt_nil();check(jyt_bigint_parse_decimal("184467440737095516160",21,&big),"BigInt setup");
 const char data[]="long counted String with\0tail and UTF8 \xc3\xa9";
 JytValue values[]={jyt_nil(),jyt_bool(1),jyt_int(42),big,jyt_float(1.5),jyt_string_from_range("a\0b",3),jyt_string_from_range(data,sizeof(data)-1),jyt_json_empty_array(),jyt_json_value_take(jyt_json_object_new())};
 for(int n=0;n<50;n++)for(size_t k=0;k<sizeof values/sizeof values[0];k++){
  JytValue alias=jyt_value_clone(values[k]);
  same(MIX_PREFIX(&values[k]),jyt_add(jyt_string_from_range("P\0:",3),jyt_value_clone(values[k])));
  same(MIX_SUFFIX(&values[k]),jyt_add(jyt_value_clone(values[k]),jyt_string_from_range(":\0S",3)));
  check(jyt_value_equal_borrowed(values[k],alias),"input alias changed");jyt_value_release(alias);
 }
 JytValue view=hey_compiler_node_borrow_handle_create(jyt_nil(),&values[6]);fault(&view,3);check(hey_compiler_node_borrow_handle_value(&view)==&values[6],"borrow survives refused rendering");jyt_value_release(view);
 JytValue expected=jyt_add(jyt_add(jyt_add(jyt_string("["),jyt_value_clone(values[2])),jyt_value_clone(values[6])),jyt_string("]"));same(MIX_ONCE(&values[2],&values[6]),expected);
 for(int n=0;n<100;n++){fault(&values[6],0);fault(&values[6],1);}
 JytValue secret=jyt_secret_new_builtin(jyt_string("long owned Secret which cannot be revealed accidentally"));same(MIX_PREFIX(&secret),jyt_string_from_range("P\0:[secret]",11));jyt_value_release(secret);
 same(MIX_PREFIX(&values[6]),jyt_add(jyt_string_from_range("P\0:",3),jyt_value_clone(values[6])));
 for(size_t k=0;k<sizeof values/sizeof values[0];k++)jyt_value_release(values[k]);jyt_runtime_shutdown();
 check(mixed_sds_born>0&&mixed_sds_born==mixed_sds_dead,"final backing balance");
 printf("mixed %s SDS=%llu/%llu\n",failed?"FAIL":"PASS",mixed_sds_born,mixed_sds_dead);return failed?91:0;
}
