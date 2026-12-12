#include "../../../runtime/jyt_runtime_bundle.c"
#ifdef JYT_RUNTIME_NO_OPENSSL
#error "Explicit host OpenSSL headers required"
#endif
#include "native_string_symbol.h"
extern JytStr CALL_TO_S(JytValue *);
extern JytStr CALL_FAIL(JytValue *, JytValue *);
static int failed;
static JytValue *failure_input;
static int continued;
static int64_t failure_entry(void) {
  JytValue zero=jyt_int(0);
  JytStr impossible=CALL_FAIL(failure_input,&zero);
  continued=1;jyt_str_release(&impossible);return 0;
}
static void same(const JytStr *result, const char *expected, size_t length) {
  if (jyt_str_length(result)!=length || memcmp(jyt_str_data(result),expected,length)) failed=1;
}
static void display(JytValue *value,const char *expected) {
  JytFrameCleanup *before=jyt_thread_errors.frames;
  JytStr result=CALL_TO_S(value);same(&result,expected,strlen(expected));jyt_str_release(&result);
  if(jyt_thread_errors.frames!=before)failed=1;
}
static void string_lifetimes(const char *bytes,size_t length) {
  JytValue *original=jyt_llvm_box_value(jyt_string_from_range(bytes,length));
  const char *data=jyt_string_value_data(original);
  size_t references=length>JYT_STR_INLINE_MAX?jyt_sds_refs(data):0;
  JytStr result=CALL_TO_S(original);same(&result,bytes,length);
  if(length>JYT_STR_INLINE_MAX && (jyt_str_data(&result)!=data || jyt_sds_refs(data)!=references+1))failed=1;
  jyt_str_release(&result);
  if(jyt_string_value_length(original)!=length || memcmp(jyt_string_value_data(original),bytes,length))failed=1;
  if(length>JYT_STR_INLINE_MAX && jyt_sds_refs(data)!=references)failed=1;
  result=CALL_TO_S(original);jyt_llvm_release_value_ptr(original);
  same(&result,bytes,length);
  if(length>JYT_STR_INLINE_MAX && jyt_sds_refs(jyt_str_data(&result))!=1)failed=1;
  jyt_str_release(&result);
}
int main(void) {
 jyt_runtime_init();
 const char counted[]="long\0counted input String keeps every byte";
 for(int i=0;i<1000;++i){
  string_lifetimes("",0);string_lifetimes("short",5);string_lifetimes("a\0b",3);
  string_lifetimes(counted,sizeof counted-1);string_lifetimes("ordinary long input String",26);
  JytValue integer=jyt_int(7),boolean=jyt_bool(1),absent=jyt_nil(),floating=jyt_float(1.5);
  display(&integer,"7");display(&boolean,"true");display(&absent,"nil");display(&floating,"1.5");
  JytValue bigint=jyt_to_i_builtin(jyt_string("184467440737095516160000000000000000000"));
  display(&bigint,"184467440737095516160000000000000000000");jyt_value_release(bigint);
 }
 failure_input=jyt_llvm_box_value(jyt_string_from_range(counted,sizeof counted-1));
 const char *backing=jyt_string_value_data(failure_input);
 size_t references=jyt_sds_refs(backing);
 jyt_runtime_error_silence_push();
 for(int i=0;i<20;++i){
  JytFrameCleanup *before=jyt_thread_errors.frames;
  if(jyt_runtime_run_entry(failure_entry)!=70 || continued || jyt_runtime_last_failure_kind()!=JYT_FAILURE_ARITHMETIC)failed=1;
  if(jyt_thread_errors.frames!=before || jyt_sds_refs(backing)!=references)failed=1;
  JytStr recovered=CALL_TO_S(failure_input); /* A fresh call works after every unwind. */
  same(&recovered,counted,sizeof counted-1);jyt_str_release(&recovered);
 }
 jyt_runtime_error_silence_pop();jyt_llvm_release_value_ptr(failure_input);
 jyt_runtime_shutdown();puts(failed?"native String conversion FAIL":"native String conversion PASS");return failed?91:0;
}
