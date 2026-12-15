#include "../../../runtime/hey_runtime_bundle.c"
#ifdef HEY_RUNTIME_NO_OPENSSL
#error "Explicit host OpenSSL headers required"
#endif
#include "native_string_symbol.h"
extern HeyStr CALL_TO_S(HeyValue *);
extern HeyStr CALL_FAIL(HeyValue *, HeyValue *);
static int failed;
static HeyValue *failure_input;
static int continued;
static int64_t failure_entry(void) {
  HeyValue zero=hey_int(0);
  HeyStr impossible=CALL_FAIL(failure_input,&zero);
  continued=1;hey_str_release(&impossible);return 0;
}
static void same(const HeyStr *result, const char *expected, size_t length) {
  if (hey_str_length(result)!=length || memcmp(hey_str_data(result),expected,length)) failed=1;
}
static void display(HeyValue *value,const char *expected) {
  HeyFrameCleanup *before=hey_thread_errors.frames;
  HeyStr result=CALL_TO_S(value);same(&result,expected,strlen(expected));hey_str_release(&result);
  if(hey_thread_errors.frames!=before)failed=1;
}
static void string_lifetimes(const char *bytes,size_t length) {
  HeyValue *original=hey_llvm_box_value(hey_string_from_range(bytes,length));
  const char *data=hey_string_value_data(original);
  size_t references=length>HEY_STR_INLINE_MAX?hey_sds_refs(data):0;
  HeyStr result=CALL_TO_S(original);same(&result,bytes,length);
  if(length>HEY_STR_INLINE_MAX && (hey_str_data(&result)!=data || hey_sds_refs(data)!=references+1))failed=1;
  hey_str_release(&result);
  if(hey_string_value_length(original)!=length || memcmp(hey_string_value_data(original),bytes,length))failed=1;
  if(length>HEY_STR_INLINE_MAX && hey_sds_refs(data)!=references)failed=1;
  result=CALL_TO_S(original);hey_llvm_release_value_ptr(original);
  same(&result,bytes,length);
  if(length>HEY_STR_INLINE_MAX && hey_sds_refs(hey_str_data(&result))!=1)failed=1;
  hey_str_release(&result);
}
int main(void) {
 hey_runtime_init();
 const char counted[]="long\0counted input String keeps every byte";
 for(int i=0;i<1000;++i){
  string_lifetimes("",0);string_lifetimes("short",5);string_lifetimes("a\0b",3);
  string_lifetimes(counted,sizeof counted-1);string_lifetimes("ordinary long input String",26);
  HeyValue integer=hey_int(7),boolean=hey_bool(1),absent=hey_nil(),floating=hey_float(1.5);
  display(&integer,"7");display(&boolean,"true");display(&absent,"nil");display(&floating,"1.5");
  HeyValue bigint=hey_to_i_builtin(hey_string("184467440737095516160000000000000000000"));
  display(&bigint,"184467440737095516160000000000000000000");hey_value_release(bigint);
 }
 failure_input=hey_llvm_box_value(hey_string_from_range(counted,sizeof counted-1));
 const char *backing=hey_string_value_data(failure_input);
 size_t references=hey_sds_refs(backing);
 hey_runtime_error_silence_push();
 for(int i=0;i<20;++i){
  HeyFrameCleanup *before=hey_thread_errors.frames;
  if(hey_runtime_run_entry(failure_entry)!=70 || continued || hey_runtime_last_failure_kind()!=HEY_FAILURE_ARITHMETIC)failed=1;
  if(hey_thread_errors.frames!=before || hey_sds_refs(backing)!=references)failed=1;
  HeyStr recovered=CALL_TO_S(failure_input); /* A fresh call works after every unwind. */
  same(&recovered,counted,sizeof counted-1);hey_str_release(&recovered);
 }
 hey_runtime_error_silence_pop();hey_llvm_release_value_ptr(failure_input);
 hey_runtime_shutdown();puts(failed?"native String conversion FAIL":"native String conversion PASS");return failed?91:0;
}
