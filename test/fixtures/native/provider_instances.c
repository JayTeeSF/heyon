#include "provider_runtime.c"
#include <stdio.h>
#include <string.h>
extern HeyValue *hey_fn_InstanceRoot__sample(HeyValue *), *hey_fn_InstanceRoot__ordered(HeyValue *);
static void check(int ok, const char *message) { if(!ok) { fprintf(stderr,"provider instance: %s\n",message); exit(91); } }
static HeyValue field(HeyValue value,const char *name) { return hey_json_get_key(hey_value_clone(value),name); }
static void contents(HeyValue result, HeyValue original) {
  HeyValue dynamic=field(result,"dynamic"), held=field(dynamic,"value");
  check(hey_value_equal_borrowed(held,original),"dynamic generic result");
  hey_value_release(held); hey_value_release(dynamic);
  HeyValue boolean=field(result,"boolean"), b=field(boolean,"value");
  check(b.kind==HEY_BOOL && b.as.bool_value,"Bool adapted into published Value");
  hey_value_release(b);hey_value_release(boolean);
  HeyValue text=field(result,"text"), s=field(text,"value");
  HeyValue expected=hey_string_from_range("long counted provider String\0tail",33);
  check(hey_value_equal_borrowed(s,expected),"counted String adapted into published Value");
  hey_value_release(expected);hey_value_release(s);hey_value_release(text);
  HeyValue integer=field(result,"integer"), n=field(integer,"value");
  check(n.kind==HEY_BIGINT,"unbounded Int survives provider ABI");
  hey_value_release(n);hey_value_release(integer);
  HeyValue floating=field(result,"floating"), f=field(floating,"value");
  check(f.kind==HEY_FLOAT && f.as.float_value==2.5,"Float survives provider ABI");
  hey_value_release(f);hey_value_release(floating);
}
int main(void) {
  hey_runtime_init();
  for(int i=0;i<100;i++) {
    HeyValue original=hey_string_from_range("borrowed input with long backing\0tail",36);
    HeyValue *result=hey_fn_InstanceRoot__sample(&original);
    check(result!=NULL,"native provider call succeeded"); contents(*result,original);
    if(i&1) { HeyValue alias=hey_value_clone(original);hey_value_release(original);contents(*result,alias);hey_value_release(alias);hey_llvm_release_value_ptr(result); }
    else { hey_llvm_release_value_ptr(result);check(original.kind==HEY_STRING,"borrow survives result retirement");hey_value_release(original); }
  }
  HeyValue good=hey_int(7);HeyValue *ordered=hey_fn_InstanceRoot__ordered(&good);check(ordered!=NULL,"once ordered success");hey_llvm_release_value_ptr(ordered);
  for(int mode=0;mode<2;mode++) {
    HeyValue absent=hey_nil();HeyFrameCleanup *frame=hey_thread_errors.frames;
    unsigned long long live=provider_births-provider_retirements;
    HeyRuntimeRecovery recovery;volatile int returned=0;
    hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
    if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0) {
      HeyValue *v=mode?hey_fn_InstanceRoot__ordered(&absent):hey_fn_InstanceRoot__sample(&absent);
      hey_llvm_release_value_ptr(v);returned=1;
    }
    hey_runtime_recovery_pop(&recovery,returned?0:1);
    check(!returned && hey_thread_errors.count==1,"one first provider failure");
    check(hey_runtime_last_failure_kind()==HEY_FAILURE_USER && strstr(hey_runtime_last_error_message(),"provider_nil"),"provider diagnostic retained");
    check(hey_thread_errors.frames==frame,"provider/caller frame cleanup");
    check(provider_births-provider_retirements==live,"provider error backing cleanup");
    hey_runtime_error_silence_pop();hey_runtime_clear_error();
  }
  hey_runtime_shutdown();

  check(provider_births>0 && provider_births==provider_retirements,"actual String backing credits balanced");
  puts("provider instance native PASS");return 0;
}
