#include "provider_runtime.c"
#include <stdio.h>
#include <string.h>
extern JytValue *hey_fn_InstanceRoot__sample(JytValue *), *hey_fn_InstanceRoot__ordered(JytValue *);
static void check(int ok, const char *message) { if(!ok) { fprintf(stderr,"provider instance: %s\n",message); exit(91); } }
static JytValue field(JytValue value,const char *name) { return jyt_json_get_key(jyt_value_clone(value),name); }
static void contents(JytValue result, JytValue original) {
  JytValue dynamic=field(result,"dynamic"), held=field(dynamic,"value");
  check(jyt_value_equal_borrowed(held,original),"dynamic generic result");
  jyt_value_release(held); jyt_value_release(dynamic);
  JytValue boolean=field(result,"boolean"), b=field(boolean,"value");
  check(b.kind==JYT_BOOL && b.as.bool_value,"Bool adapted into published Value");
  jyt_value_release(b);jyt_value_release(boolean);
  JytValue text=field(result,"text"), s=field(text,"value");
  JytValue expected=jyt_string_from_range("long counted provider String\0tail",33);
  check(jyt_value_equal_borrowed(s,expected),"counted String adapted into published Value");
  jyt_value_release(expected);jyt_value_release(s);jyt_value_release(text);
  JytValue integer=field(result,"integer"), n=field(integer,"value");
  check(n.kind==JYT_BIGINT,"unbounded Int survives provider ABI");
  jyt_value_release(n);jyt_value_release(integer);
  JytValue floating=field(result,"floating"), f=field(floating,"value");
  check(f.kind==JYT_FLOAT && f.as.float_value==2.5,"Float survives provider ABI");
  jyt_value_release(f);jyt_value_release(floating);
}
int main(void) {
  jyt_runtime_init();
  for(int i=0;i<100;i++) {
    JytValue original=jyt_string_from_range("borrowed input with long backing\0tail",36);
    JytValue *result=hey_fn_InstanceRoot__sample(&original);
    check(result!=NULL,"native provider call succeeded"); contents(*result,original);
    if(i&1) { JytValue alias=jyt_value_clone(original);jyt_value_release(original);contents(*result,alias);jyt_value_release(alias);jyt_llvm_release_value_ptr(result); }
    else { jyt_llvm_release_value_ptr(result);check(original.kind==JYT_STRING,"borrow survives result retirement");jyt_value_release(original); }
  }
  JytValue good=jyt_int(7);JytValue *ordered=hey_fn_InstanceRoot__ordered(&good);check(ordered!=NULL,"once ordered success");jyt_llvm_release_value_ptr(ordered);
  for(int mode=0;mode<2;mode++) {
    JytValue absent=jyt_nil();JytFrameCleanup *frame=jyt_thread_errors.frames;
    unsigned long long live=provider_births-provider_retirements;
    JytRuntimeRecovery recovery;volatile int returned=0;
    jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
    if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0) {
      JytValue *v=mode?hey_fn_InstanceRoot__ordered(&absent):hey_fn_InstanceRoot__sample(&absent);
      jyt_llvm_release_value_ptr(v);returned=1;
    }
    jyt_runtime_recovery_pop(&recovery,returned?0:1);
    check(!returned && jyt_thread_errors.count==1,"one first provider failure");
    check(jyt_runtime_last_failure_kind()==JYT_FAILURE_USER && strstr(jyt_runtime_last_error_message(),"provider_nil"),"provider diagnostic retained");
    check(jyt_thread_errors.frames==frame,"provider/caller frame cleanup");
    check(provider_births-provider_retirements==live,"provider error backing cleanup");
    jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
  }
  jyt_runtime_shutdown();

  check(provider_births>0 && provider_births==provider_retirements,"actual String backing credits balanced");
  puts("provider instance native PASS");return 0;
}
