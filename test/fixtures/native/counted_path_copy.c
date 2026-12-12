#include "copy_tree_runtime.c"
#include <stdio.h>
#include <string.h>
extern JytValue *hey_fn_copy_paths(JytValue *, JytValue *);
extern JytValue *hey_fn_copy_ordered(JytValue *, JytValue *);
extern JytValue *hey_fn_copy_with_prefix(JytValue *, JytValue *);
static void check(int condition, const char *message) {
  if (!condition) { fprintf(stderr,"counted copy: %s\n",message);exit(91); }
}
static int result_ok(JytValue *value) {
  JytValue ok=jyt_json_get_key_borrowed(value,"ok");int yes=ok.kind==JYT_BOOL&&ok.as.bool_value;jyt_value_release(ok);return yes;
}
static size_t refs(JytValue *value) { return atomic_load(&jyt_str_sds_header_of(jyt_string_value_data(value))->refs); }
static void fault(JytValue *source, JytValue *dest) {
  JytRuntimeRecovery recovery;JytFrameCleanup *before=jyt_thread_errors.frames;volatile int returned=0;
  size_t a=refs(source),b=refs(dest);
  jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
  if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){JytValue *out=hey_fn_copy_with_prefix(source,dest);jyt_llvm_release_value_ptr(out);returned=1;}
  jyt_runtime_recovery_pop(&recovery,returned?0:1);
  check(!returned&&jyt_thread_errors.count==1,"requires one managed failure");
  check(strstr(jyt_runtime_last_error_message(),"embedded NUL")!=NULL,"wrong counted path failure");
  check(jyt_thread_errors.frames==before,"unwind frame changed");
  check(refs(source)==a&&refs(dest)==b,"consumed path clone escaped recovery");
  jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
}
int main(int argc,char **argv) {
  check(argc==4,"source/destination/missing paths required");jyt_runtime_init();
  JytValue source=jyt_string(argv[1]),dest=jyt_string(argv[2]);
  JytValue *result=hey_fn_copy_ordered(&source,&dest);check(result_ok(result),"actual tree copy failed");
  check(refs(&source)==1&&refs(&dest)==1,"successful call consumed borrower");
  JytValue path=jyt_json_get_key_borrowed(result,"value");check(jyt_value_equal_borrowed(path,dest),"owned Result path changed");
  jyt_value_release(dest);jyt_llvm_release_value_ptr(result);check(!strcmp(jyt_string_value_data(&path),argv[2]),"Result path alias died");jyt_value_release(path);
  dest=jyt_string(argv[2]);JytValue wrong=jyt_bool(1);result=hey_fn_copy_paths(&wrong,&dest);check(!result_ok(result),"invalid source must return central Error");jyt_llvm_release_value_ptr(result);
  JytValue missing=jyt_string(argv[3]);result=hey_fn_copy_paths(&missing,&dest);check(!result_ok(result),"missing source must return central Error");jyt_llvm_release_value_ptr(result);jyt_value_release(missing);
  const char bad_bytes[]="long counted path\0must not truncate";JytValue bad=jyt_string_from_range(bad_bytes,sizeof(bad_bytes)-1);
  fault(&bad,&dest);fault(&source,&bad);jyt_value_release(bad);
  jyt_value_release(source);jyt_value_release(dest);jyt_runtime_shutdown();puts("counted path copy PASS");return 0;
}
