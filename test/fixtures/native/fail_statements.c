#include "fail_runtime.c"
#include "fail_symbols.h"
extern HeyValue *FAIL_BORROWED(HeyValue *, _Bool);
extern HeyValue *FAIL_OWNED(HeyValue *, _Bool);
extern HeyValue *FAIL_FIRST(HeyValue *, _Bool);
extern HeyValue *FAIL_MUTABLE(HeyValue *, _Bool);
extern HeyValue *FAIL_TERMINAL(HeyValue *);
extern HeyValue *FAIL_TERMINAL_OWNED(HeyValue *);
extern HeyValue *FAIL_MIXED(HeyValue *, _Bool);
extern HeyValue *FAIL_LOOP(HeyValue *, _Bool);
static int failed;
static void expect(int ok,const char *message) {
  if (!ok) { fprintf(stderr,"fail contract: %s\n",message); failed=1; }
}
static void fault(HeyValue *message,int mode) {
  HeyFrameCleanup *before=hey_thread_errors.frames;
  unsigned long long live=fail_sds_born-fail_sds_dead, calls=fail_user_calls;
  HeyBuffer wanted;
  if (mode==2) { hey_buffer_init(&wanted); hey_buffer_append(&wanted,"arithmetic: / by zero"); }
  else if (mode==1||mode==3||mode==7) {
    HeyJsonArray *a=hey_json_array_new();
    hey_json_array_append_take(a,hey_value_clone(*message));
    hey_json_array_append_take(a,hey_string("retained counted owned message"));
    HeyValue held=hey_json_array_value_take(a);wanted=hey_fail_message(held);hey_value_release(held);
  } else wanted=hey_fail_message(*message);
  HeyRuntimeRecovery recovery;volatile int returned=0;
  hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery)==0) {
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
  hey_runtime_recovery_pop(&recovery,returned?0:1);
  expect(!returned,"failure returned");
  expect(hey_thread_errors.count==1,"failure published more than once");
  expect(hey_runtime_last_failure_kind()==(mode==2?HEY_FAILURE_ARITHMETIC:HEY_FAILURE_USER),"first failure kind changed");
  expect(hey_thread_error_length==wanted.length,"counted diagnostic length changed");
  expect(memcmp(hey_thread_error_full,wanted.data,wanted.length)==0,"counted diagnostic changed");
  expect(fail_user_calls==calls+(mode==2?0:1),"user failure ran after operand error");
  expect(hey_thread_errors.frames==before,"recovery frame survived");
  expect(fail_sds_born-fail_sds_dead==live,"recovered backing leaked");
  free(wanted.data);hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
int main(void) {
  hey_runtime_init();HeyValue big=hey_nil();
  expect(hey_bigint_parse_decimal("184467440737095516160",21,&big),"BigInt setup");
  const char text[]="long counted text with NUL\0and trailing bytes";
  HeyValue values[]={hey_nil(),hey_bool(1),hey_int(42),big,hey_float(1.5),hey_string_from_range(text,sizeof(text)-1)};
  for(int n=0;n<100;n++)for(size_t k=0;k<sizeof values/sizeof values[0];k++) {
    fault(&values[k],0);fault(&values[k],1);fault(&values[k],3);
    HeyValue *returned=FAIL_BORROWED(&values[k],0);
    expect(returned&&hey_value_equal_borrowed(*returned,values[k]),"continuing alias changed");
    hey_llvm_release_value_ptr(returned);
  }
  HeyValue zero=hey_int(0);fault(&zero,2);
  fault(&values[5],4);fault(&values[5],5);fault(&values[5],6);
  fault(&values[5],7);
  HeyValue *mixed=FAIL_MIXED(&zero,0),*loop=FAIL_LOOP(&zero,0);
  expect(mixed&&mixed->kind==HEY_INT&&mixed->as.int_value==7,"mixed normal branch");
  expect(loop&&loop->kind==HEY_INT&&loop->as.int_value==7,"loop normal exit");
  hey_llvm_release_value_ptr(mixed);hey_llvm_release_value_ptr(loop);
  HeyValue *normal=FAIL_FIRST(&values[2],0);
  expect(normal&&normal->kind==HEY_INT&&normal->as.int_value==42,"normal Int continuation changed");
  hey_llvm_release_value_ptr(normal);
  for(size_t k=0;k<sizeof values/sizeof values[0];k++)hey_value_release(values[k]);
  hey_runtime_shutdown();
  expect(fail_sds_born>0&&fail_sds_born==fail_sds_dead,"final backing balance");
  printf("fail %s SDS=%llu/%llu USER=%llu\n",failed?"FAIL":"PASS",fail_sds_born,fail_sds_dead,fail_user_calls);
  return failed?91:0;
}
