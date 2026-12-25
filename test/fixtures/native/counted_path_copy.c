#include "copy_tree_runtime.c"
#include <stdio.h>
#include <string.h>
extern HeyValue *hey_fn_copy_paths(HeyValue *, HeyValue *);
extern HeyValue *hey_fn_copy_ordered(HeyValue *, HeyValue *);
extern HeyValue *hey_fn_copy_with_prefix(HeyValue *, HeyValue *);
static void check(int condition, const char *message) {
  if (!condition) { fprintf(stderr,"counted copy: %s\n",message);exit(91); }
}
static int result_ok(HeyValue *value) {
  HeyValue ok=hey_json_get_key_borrowed(value,"ok");int yes=ok.kind==HEY_BOOL&&ok.as.bool_value;hey_value_release(ok);return yes;
}
static size_t refs(HeyValue *value) { return atomic_load(&hey_str_sds_header_of(hey_string_value_data(value))->refs); }
static void fault(HeyValue *source, HeyValue *dest) {
  HeyRuntimeRecovery recovery;HeyFrameCleanup *before=hey_thread_errors.frames;volatile int returned=0;
  size_t a=refs(source),b=refs(dest);
  hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
  if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){HeyValue *out=hey_fn_copy_with_prefix(source,dest);hey_llvm_release_value_ptr(out);returned=1;}
  hey_runtime_recovery_pop(&recovery,returned?0:1);
  check(!returned&&hey_thread_errors.count==1,"requires one managed failure");
  check(strstr(hey_runtime_last_error_message(),"embedded NUL")!=NULL,"wrong counted path failure");
  check(hey_thread_errors.frames==before,"unwind frame changed");
  check(refs(source)==a&&refs(dest)==b,"consumed path clone escaped recovery");
  hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
int main(int argc,char **argv) {
  check(argc==4,"source/destination/missing paths required");hey_runtime_init();
  HeyValue source=hey_string(argv[1]),dest=hey_string(argv[2]);
  HeyValue *result=hey_fn_copy_ordered(&source,&dest);check(result_ok(result),"actual tree copy failed");
  check(refs(&source)==1&&refs(&dest)==1,"successful call consumed borrower");
  HeyValue path=hey_json_get_key_borrowed(result,"value");check(hey_value_equal_borrowed(path,dest),"owned Result path changed");
  hey_value_release(dest);hey_llvm_release_value_ptr(result);check(!strcmp(hey_string_value_data(&path),argv[2]),"Result path alias died");hey_value_release(path);
  dest=hey_string(argv[2]);HeyValue wrong=hey_bool(1);result=hey_fn_copy_paths(&wrong,&dest);check(!result_ok(result),"invalid source must return central Error");hey_llvm_release_value_ptr(result);
  HeyValue missing=hey_string(argv[3]);result=hey_fn_copy_paths(&missing,&dest);check(!result_ok(result),"missing source must return central Error");hey_llvm_release_value_ptr(result);hey_value_release(missing);
  const char bad_bytes[]="long counted path\0must not truncate";HeyValue bad=hey_string_from_range(bad_bytes,sizeof(bad_bytes)-1);
  fault(&bad,&dest);fault(&source,&bad);hey_value_release(bad);
  hey_value_release(source);hey_value_release(dest);hey_runtime_shutdown();puts("counted path copy PASS");return 0;
}
