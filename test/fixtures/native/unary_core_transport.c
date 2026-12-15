#include "unary_core_runtime.c"
#include <stdio.h>
#include <string.h>
extern HeyValue *hey_fn_metadata_value(HeyValue *);
extern HeyValue *hey_fn_request_value(HeyValue *);
extern HeyValue *hey_fn_remove_value(HeyValue *);
extern HeyValue *hey_fn_metadata_once(HeyValue *);
extern HeyValue *hey_fn_request_once(HeyValue *);
extern HeyValue *hey_fn_remove_once(HeyValue *);
extern HeyValue *hey_fn_metadata_prefix(HeyValue *);
extern HeyValue *hey_fn_request_prefix(HeyValue *);
extern HeyValue *hey_fn_remove_prefix(HeyValue *);

static void check(int condition, const char *message) {
  if (!condition) { fprintf(stderr,"unary core: %s\n",message);exit(91); }
}
static int result_ok(HeyValue *value) {
  HeyValue ok=hey_json_get_key_borrowed(value,"ok");int yes=ok.kind==HEY_BOOL&&ok.as.bool_value;hey_value_release(ok);return yes;
}
static void text(HeyValue value,const char *bytes,size_t length) {
  check(value.kind==HEY_STRING&&hey_string_value_length(&value)==length&&!memcmp(hey_string_value_data(&value),bytes,length),"counted result changed");
  hey_value_release(value);
}
static size_t refs(HeyValue *value) {
  return value->kind==HEY_STRING&&hey_string_value_length(value)>HEY_STR_INLINE_MAX
    ? atomic_load(&hey_str_sds_header_of(hey_string_value_data(value))->refs):0;
}
static void fault(HeyValue *(*call)(HeyValue *),HeyValue *value,const char *diagnostic) {
  HeyRuntimeRecovery recovery;HeyFrameCleanup *before=hey_thread_errors.frames;volatile int returned=0;size_t owners=refs(value);
  hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
  if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){HeyValue *out=call(value);hey_llvm_release_value_ptr(out);returned=1;}
  hey_runtime_recovery_pop(&recovery,returned?0:1);
  check(!returned&&hey_thread_errors.count==1,"requires exactly one managed failure");
  check(strstr(hey_runtime_last_error_message(),diagnostic)!=NULL,"wrong first diagnostic");
  check(hey_thread_errors.frames==before&&refs(value)==owners,"borrower or caller-prefix unwind lost ownership");
  hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
static void request(HeyValue *result,const char *query_bytes,size_t query_length) {
  check(result->kind==HEY_JSON,"request must be a Map");
  text(hey_json_get_key_borrowed(result,"path"),"/counted",8);
  text(hey_json_get_key_borrowed(result,"body"),"A\0B",3);
  HeyValue query=hey_json_get_key_borrowed(result,"query");
  text(hey_json_get_key_borrowed(&query,"q"),query_bytes,query_length);hey_value_release(query);
}
int main(int argc,char **argv) {
  check(argc==4,"metadata/remove/missing paths required");hey_runtime_init();
  HeyValue path=hey_string(argv[1]);HeyValue *result=hey_fn_metadata_once(&path);
  text(hey_value_clone(path),argv[1],strlen(argv[1]));hey_value_release(path);
  HeyValue exists=hey_json_get_key_borrowed(result,"exists");check(exists.kind==HEY_BOOL&&exists.as.bool_value,"metadata existence changed");hey_value_release(exists);
  text(hey_json_get_key_borrowed(result,"path"),argv[1],strlen(argv[1]));hey_llvm_release_value_ptr(result);
  const char raw_bytes[]="POST /counted?q=A%00B HTTP/1.1\r\nHost: example\r\n\r\nA\0B";
  HeyValue raw=hey_string_from_range(raw_bytes,sizeof(raw_bytes)-1);result=hey_fn_request_once(&raw);text(hey_value_clone(raw),raw_bytes,sizeof(raw_bytes)-1);
  hey_value_release(raw);request(result,"A%00B",5);hey_llvm_release_value_ptr(result);
  /* The preserved frozen facade row has the same reviewed core ABI. This is
   * native adapter proof, not a claim that source selects the old facade ID. */
  const char counted_query[]="POST /counted?q=A\0B HTTP/1.1\r\nHost: example\r\n\r\nA\0B";
  raw=hey_string_from_range(counted_query,sizeof(counted_query)-1);result=hey_llvm_runtime_core_t1726356036_a1(&raw);
  hey_value_release(raw);request(result,"A\0B",3);hey_llvm_release_value_ptr(result);
  HeyValue wrong=hey_bool(1);result=hey_fn_request_value(&wrong);
  text(hey_json_get_key_borrowed(result,"method"),"GET",3);text(hey_json_get_key_borrowed(result,"path"),"/",1);hey_llvm_release_value_ptr(result);
  fault(hey_fn_metadata_prefix,&wrong,"path_metadata expects a path string");
  result=hey_fn_remove_value(&wrong);check(!result_ok(result),"invalid removal must retain central Error result");hey_llvm_release_value_ptr(result);
  const char nul_path[]="long counted filesystem path\0must not truncate";HeyValue bad=hey_string_from_range(nul_path,sizeof(nul_path)-1);
  fault(hey_fn_metadata_prefix,&bad,"embedded NUL");fault(hey_fn_remove_prefix,&bad,"embedded NUL");hey_value_release(bad);
  const char bad_path[]="GET /bad\0path HTTP/1.1\r\n\r\n";bad=hey_string_from_range(bad_path,sizeof(bad_path)-1);
  fault(hey_fn_request_prefix,&bad,"HTTP request path");hey_value_release(bad);
  bad=hey_string("GET /ok HTTP/1.1\r\nGood: allocated header\r\nmissing colon\r\n\r\n");
  fault(hey_fn_request_prefix,&bad,"HTTP header is missing a colon");hey_value_release(bad);
  path=hey_string(argv[2]);result=hey_fn_remove_once(&path);check(result_ok(result),"actual tree removal failed");text(hey_value_clone(path),argv[2],strlen(argv[2]));
  hey_value_release(path);text(hey_json_get_key_borrowed(result,"value"),argv[2],strlen(argv[2]));hey_llvm_release_value_ptr(result);
  path=hey_string(argv[3]);result=hey_fn_remove_value(&path);check(result_ok(result),"missing tree must retain central success behavior");hey_llvm_release_value_ptr(result);hey_value_release(path);
  hey_runtime_shutdown();puts("unary core transport PASS");return 0;
}
