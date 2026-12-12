#include "fail_runtime.c"
#include "fail_symbols.h"
extern JytValue *FAIL_BORROWED(JytValue *, _Bool);
extern JytValue *FAIL_OWNED(JytValue *, _Bool);
extern JytValue *FAIL_FIRST(JytValue *, _Bool);
extern JytValue *FAIL_MUTABLE(JytValue *, _Bool);
extern JytValue *FAIL_TERMINAL(JytValue *);
extern JytValue *FAIL_TERMINAL_OWNED(JytValue *);
extern JytValue *FAIL_MIXED(JytValue *, _Bool);
extern JytValue *FAIL_LOOP(JytValue *, _Bool);
static int failed;
static void expect(int ok,const char *message) {
  if (!ok) { fprintf(stderr,"fail contract: %s\n",message); failed=1; }
}
static void fault(JytValue *message,int mode) {
  JytFrameCleanup *before=jyt_thread_errors.frames;
  unsigned long long live=fail_sds_born-fail_sds_dead, calls=fail_user_calls;
  JytBuffer wanted;
  if (mode==2) { jyt_buffer_init(&wanted); jyt_buffer_append(&wanted,"arithmetic: / by zero"); }
  else if (mode==1||mode==3||mode==7) {
    JytJsonArray *a=jyt_json_array_new();
    jyt_json_array_append_take(a,jyt_value_clone(*message));
    jyt_json_array_append_take(a,jyt_string("retained counted owned message"));
    JytValue held=jyt_json_array_value_take(a);wanted=jyt_fail_message(held);jyt_value_release(held);
  } else wanted=jyt_fail_message(*message);
  JytRuntimeRecovery recovery;volatile int returned=0;
  jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery)==0) {
    if(mode==7)(void)FAIL_TERMINAL_OWNED(message);
    else if(mode==4)(void)FAIL_TERMINAL(message);
    else if(mode==5)(void)FAIL_MIXED(message,1);
    else if(mode==6)(void)FAIL_LOOP(message,1);
    else if(mode==2)(void)FAIL_FIRST(message,1);
    else if(mode==3)(void)FAIL_MUTABLE(message,1);
    else if(mode==1)(void)FAIL_OWNED(message,1);
    else (void)FAIL_BORROWED(message,1);
    returned=1;
  }
  jyt_runtime_recovery_pop(&recovery,returned?0:1);
  expect(!returned,"failure returned");
  expect(jyt_thread_errors.count==1,"failure published more than once");
  expect(jyt_runtime_last_failure_kind()==(mode==2?JYT_FAILURE_ARITHMETIC:JYT_FAILURE_USER),"first failure kind changed");
  expect(jyt_thread_error_length==wanted.length,"counted diagnostic length changed");
  expect(memcmp(jyt_thread_error_full,wanted.data,wanted.length)==0,"counted diagnostic changed");
  expect(fail_user_calls==calls+(mode==2?0:1),"user failure ran after operand error");
  expect(jyt_thread_errors.frames==before,"recovery frame survived");
  expect(fail_sds_born-fail_sds_dead==live,"recovered backing leaked");
  free(wanted.data);jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
}
int main(void) {
  jyt_runtime_init();JytValue big=jyt_nil();
  expect(jyt_bigint_parse_decimal("184467440737095516160",21,&big),"BigInt setup");
  const char text[]="long counted text with NUL\0and trailing bytes";
  JytValue values[]={jyt_nil(),jyt_bool(1),jyt_int(42),big,jyt_float(1.5),jyt_string_from_range(text,sizeof(text)-1)};
  for(int n=0;n<100;n++)for(size_t k=0;k<sizeof values/sizeof values[0];k++) {
    fault(&values[k],0);fault(&values[k],1);fault(&values[k],3);
    JytValue *returned=FAIL_BORROWED(&values[k],0);
    expect(returned&&jyt_value_equal_borrowed(*returned,values[k]),"continuing alias changed");
    jyt_llvm_release_value_ptr(returned);
  }
  JytValue zero=jyt_int(0);fault(&zero,2);
  fault(&values[5],4);fault(&values[5],5);fault(&values[5],6);
  fault(&values[5],7);
  JytValue *mixed=FAIL_MIXED(&zero,0),*loop=FAIL_LOOP(&zero,0);
  expect(mixed&&mixed->kind==JYT_INT&&mixed->as.int_value==7,"mixed normal branch");
  expect(loop&&loop->kind==JYT_INT&&loop->as.int_value==7,"loop normal exit");
  jyt_llvm_release_value_ptr(mixed);jyt_llvm_release_value_ptr(loop);
  JytValue *normal=FAIL_FIRST(&values[2],0);
  expect(normal&&normal->kind==JYT_INT&&normal->as.int_value==42,"normal Int continuation changed");
  jyt_llvm_release_value_ptr(normal);
  for(size_t k=0;k<sizeof values/sizeof values[0];k++)jyt_value_release(values[k]);
  jyt_runtime_shutdown();
  expect(fail_sds_born>0&&fail_sds_born==fail_sds_dead,"final backing balance");
  printf("fail %s SDS=%llu/%llu USER=%llu\n",failed?"FAIL":"PASS",fail_sds_born,fail_sds_dead,fail_user_calls);
  return failed?91:0;
}
