#include "mixed_runtime.c"
#include "mixed_symbols.h"
extern HeyStr MIX_PREFIX(HeyValue*),MIX_SUFFIX(HeyValue*),MIX_ONCE(HeyValue*,HeyValue*),MIX_FIRST(HeyValue*,HeyValue*),MIX_LATER(HeyValue*,HeyValue*);
static int failed;
static void check(int ok,const char *message){if(!ok){fprintf(stderr,"mixed String: %s\n",message);failed=1;}}
static void same(HeyStr actual,HeyValue expected){
 check(expected.kind==HEY_STRING&&hey_str_length(&actual)==hey_string_value_length(&expected)&&!memcmp(hey_str_data(&actual),hey_string_value_data(&expected),hey_str_length(&actual)),"counted output");
 hey_value_release(expected);
#ifndef WITHDRAW_MIXED_RESULT_RELEASE
 hey_str_release(&actual);
#endif
}
static void fault(HeyValue *value,int mode){
 HeyFrameCleanup *frame=hey_thread_errors.frames;unsigned long long live=mixed_sds_born-mixed_sds_dead;
 HeyValue zero=hey_int(0);HeyRuntimeRecovery recovery;volatile int returned=0;
 hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
 if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){if(mode==0)(void)MIX_FIRST(&zero,value);else if(mode==1)(void)MIX_LATER(value,&zero);else(void)MIX_PREFIX(value);returned=1;}
 hey_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&hey_thread_errors.count==1,"one first error");
 check(strstr(hey_runtime_last_error_message(),mode==3?"compiler-node borrow":"/ by zero")!=NULL,"original error");
 check(hey_thread_errors.frames==frame,"frame restoration");check(mixed_sds_born-mixed_sds_dead==live,"fault backing lifetime");
 hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
int main(void){
 hey_runtime_init();HeyValue big=hey_nil();check(hey_bigint_parse_decimal("184467440737095516160",21,&big),"BigInt setup");
 const char data[]="long counted String with\0tail and UTF8 \xc3\xa9";
 HeyValue values[]={hey_nil(),hey_bool(1),hey_int(42),big,hey_float(1.5),hey_string_from_range("a\0b",3),hey_string_from_range(data,sizeof(data)-1),hey_json_empty_array(),hey_json_value_take(hey_json_object_new())};
 for(int n=0;n<50;n++)for(size_t k=0;k<sizeof values/sizeof values[0];k++){
  HeyValue alias=hey_value_clone(values[k]);
  same(MIX_PREFIX(&values[k]),hey_add(hey_string_from_range("P\0:",3),hey_value_clone(values[k])));
  same(MIX_SUFFIX(&values[k]),hey_add(hey_value_clone(values[k]),hey_string_from_range(":\0S",3)));
  check(hey_value_equal_borrowed(values[k],alias),"input alias changed");hey_value_release(alias);
 }
 HeyValue view=hey_compiler_node_borrow_handle_create(hey_nil(),&values[6]);fault(&view,3);check(hey_compiler_node_borrow_handle_value(&view)==&values[6],"borrow survives refused rendering");hey_value_release(view);
 HeyValue expected=hey_add(hey_add(hey_add(hey_string("["),hey_value_clone(values[2])),hey_value_clone(values[6])),hey_string("]"));same(MIX_ONCE(&values[2],&values[6]),expected);
 for(int n=0;n<100;n++){fault(&values[6],0);fault(&values[6],1);}
 HeyValue secret=hey_secret_new_builtin(hey_string("long owned Secret which cannot be revealed accidentally"));same(MIX_PREFIX(&secret),hey_string_from_range("P\0:[secret]",11));hey_value_release(secret);
 same(MIX_PREFIX(&values[6]),hey_add(hey_string_from_range("P\0:",3),hey_value_clone(values[6])));
 for(size_t k=0;k<sizeof values/sizeof values[0];k++)hey_value_release(values[k]);hey_runtime_shutdown();
 check(mixed_sds_born>0&&mixed_sds_born==mixed_sds_dead,"final backing balance");
 printf("mixed %s SDS=%llu/%llu\n",failed?"FAIL":"PASS",mixed_sds_born,mixed_sds_dead);return failed?91:0;
}
