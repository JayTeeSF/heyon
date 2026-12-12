#include "unary_core_runtime.c"
#include <stdio.h>
#include <string.h>
extern JytValue *hey_fn_metadata_value(JytValue *);
extern JytValue *hey_fn_request_value(JytValue *);
extern JytValue *hey_fn_remove_value(JytValue *);
extern JytValue *hey_fn_metadata_once(JytValue *);
extern JytValue *hey_fn_request_once(JytValue *);
extern JytValue *hey_fn_remove_once(JytValue *);
extern JytValue *hey_fn_metadata_prefix(JytValue *);
extern JytValue *hey_fn_request_prefix(JytValue *);
extern JytValue *hey_fn_remove_prefix(JytValue *);

static void check(int condition, const char *message) {
  if (!condition) { fprintf(stderr,"unary core: %s\n",message);exit(91); }
}
static int result_ok(JytValue *value) {
  JytValue ok=jyt_json_get_key_borrowed(value,"ok");int yes=ok.kind==JYT_BOOL&&ok.as.bool_value;jyt_value_release(ok);return yes;
}
static void text(JytValue value,const char *bytes,size_t length) {
  check(value.kind==JYT_STRING&&jyt_string_value_length(&value)==length&&!memcmp(jyt_string_value_data(&value),bytes,length),"counted result changed");
  jyt_value_release(value);
}
static size_t refs(JytValue *value) {
  return value->kind==JYT_STRING&&jyt_string_value_length(value)>JYT_STR_INLINE_MAX
    ? atomic_load(&jyt_str_sds_header_of(jyt_string_value_data(value))->refs):0;
}
static void fault(JytValue *(*call)(JytValue *),JytValue *value,const char *diagnostic) {
  JytRuntimeRecovery recovery;JytFrameCleanup *before=jyt_thread_errors.frames;volatile int returned=0;size_t owners=refs(value);
  jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
  if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){JytValue *out=call(value);jyt_llvm_release_value_ptr(out);returned=1;}
  jyt_runtime_recovery_pop(&recovery,returned?0:1);
  check(!returned&&jyt_thread_errors.count==1,"requires exactly one managed failure");
  check(strstr(jyt_runtime_last_error_message(),diagnostic)!=NULL,"wrong first diagnostic");
  check(jyt_thread_errors.frames==before&&refs(value)==owners,"borrower or caller-prefix unwind lost ownership");
  jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
}
static void request(JytValue *result,const char *query_bytes,size_t query_length) {
  check(result->kind==JYT_JSON,"request must be a Map");
  text(jyt_json_get_key_borrowed(result,"path"),"/counted",8);
  text(jyt_json_get_key_borrowed(result,"body"),"A\0B",3);
  JytValue query=jyt_json_get_key_borrowed(result,"query");
  text(jyt_json_get_key_borrowed(&query,"q"),query_bytes,query_length);jyt_value_release(query);
}
int main(int argc,char **argv) {
  check(argc==4,"metadata/remove/missing paths required");jyt_runtime_init();
  JytValue path=jyt_string(argv[1]);JytValue *result=hey_fn_metadata_once(&path);
  text(jyt_value_clone(path),argv[1],strlen(argv[1]));jyt_value_release(path);
  JytValue exists=jyt_json_get_key_borrowed(result,"exists");check(exists.kind==JYT_BOOL&&exists.as.bool_value,"metadata existence changed");jyt_value_release(exists);
  text(jyt_json_get_key_borrowed(result,"path"),argv[1],strlen(argv[1]));jyt_llvm_release_value_ptr(result);
  const char raw_bytes[]="POST /counted?q=A%00B HTTP/1.1\r\nHost: example\r\n\r\nA\0B";
  JytValue raw=jyt_string_from_range(raw_bytes,sizeof(raw_bytes)-1);result=hey_fn_request_once(&raw);text(jyt_value_clone(raw),raw_bytes,sizeof(raw_bytes)-1);
  jyt_value_release(raw);request(result,"A%00B",5);jyt_llvm_release_value_ptr(result);
  /* The preserved frozen facade row has the same reviewed core ABI. This is
   * native adapter proof, not a claim that source selects the old facade ID. */
  const char counted_query[]="POST /counted?q=A\0B HTTP/1.1\r\nHost: example\r\n\r\nA\0B";
  raw=jyt_string_from_range(counted_query,sizeof(counted_query)-1);result=hey_llvm_runtime_core_t1726356036_a1(&raw);
  jyt_value_release(raw);request(result,"A\0B",3);jyt_llvm_release_value_ptr(result);
  JytValue wrong=jyt_bool(1);result=hey_fn_request_value(&wrong);
  text(jyt_json_get_key_borrowed(result,"method"),"GET",3);text(jyt_json_get_key_borrowed(result,"path"),"/",1);jyt_llvm_release_value_ptr(result);
  fault(hey_fn_metadata_prefix,&wrong,"path_metadata expects a path string");
  result=hey_fn_remove_value(&wrong);check(!result_ok(result),"invalid removal must retain central Error result");jyt_llvm_release_value_ptr(result);
  const char nul_path[]="long counted filesystem path\0must not truncate";JytValue bad=jyt_string_from_range(nul_path,sizeof(nul_path)-1);
  fault(hey_fn_metadata_prefix,&bad,"embedded NUL");fault(hey_fn_remove_prefix,&bad,"embedded NUL");jyt_value_release(bad);
  const char bad_path[]="GET /bad\0path HTTP/1.1\r\n\r\n";bad=jyt_string_from_range(bad_path,sizeof(bad_path)-1);
  fault(hey_fn_request_prefix,&bad,"HTTP request path");jyt_value_release(bad);
  bad=jyt_string("GET /ok HTTP/1.1\r\nGood: allocated header\r\nmissing colon\r\n\r\n");
  fault(hey_fn_request_prefix,&bad,"HTTP header is missing a colon");jyt_value_release(bad);
  path=jyt_string(argv[2]);result=hey_fn_remove_once(&path);check(result_ok(result),"actual tree removal failed");text(jyt_value_clone(path),argv[2],strlen(argv[2]));
  jyt_value_release(path);text(jyt_json_get_key_borrowed(result,"value"),argv[2],strlen(argv[2]));jyt_llvm_release_value_ptr(result);
  path=jyt_string(argv[3]);result=hey_fn_remove_value(&path);check(result_ok(result),"missing tree must retain central success behavior");jyt_llvm_release_value_ptr(result);jyt_value_release(path);
  jyt_runtime_shutdown();puts("unary core transport PASS");return 0;
}
