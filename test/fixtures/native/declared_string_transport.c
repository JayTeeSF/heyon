#include "declared_string_transport_runtime.c"
#include "declared_string_transport_symbols.h"
extern HeyStr CALL_ENV(HeyStr),CALL_DEFAULT(HeyStr,HeyStr),CALL_CWD(void),CALL_OS(void),CALL_ARCH(void),CALL_UTC(void),CALL_JSON(HeyStr),CALL_SHA(HeyStr),CALL_READ(HeyStr),CALL_READ_TYPE(HeyStr),CALL_JOIN(HeyStr,HeyStr),CALL_EFFECTS(HeyStr,HeyStr),CALL_AFTER_FAILURE(HeyStr),CALL_KERNEL_AFTER_PREFIX(HeyStr,HeyStr,HeyStr);
extern HeyStr CALL_JOIN_VALUES(HeyValue*,HeyValue*);
extern HeyValue *CALL_READ_VALUE(HeyStr);
extern int64_t CALL_NONEMPTY(HeyStr);
static int failed;
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"String transport: %s\n",why);failed=1;}}
static void text_is(HeyStr value,const char *bytes,size_t count){check(value.length==count&&!memcmp(hey_str_data(&value),bytes,count),"counted result bytes");}
static size_t refs(HeyStr value){return hey_str_class(&value)==HEY_STR_OWNED?hey_sds_refs(hey_str_data(&value)):0;}
static void read_failure(HeyStr path,int twin,const char *message){
 HeyFrameCleanup *frame=hey_thread_errors.frames;HeyRuntimeRecovery recovery;volatile int returned=0;size_t before=refs(path);
 hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
 if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){
  HeyValue input={.kind=HEY_STRING,.as.str=hey_str_to_owned(&path)};
  HeyValue result=twin==0?hey_read_consume(input):twin==1?hey_read_bytes_builtin(input):hey_read_text_builtin(input);
  hey_value_release(result);returned=1;
 }
 hey_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&hey_thread_errors.count==1,"consuming read twin first failure");check(strstr(hey_runtime_last_error_message(),message)!=NULL,"consuming read twin diagnostic");check(hey_thread_errors.frames==frame,"consuming read twin restores frame");check(refs(path)==before,"consuming read twin releases transferred path while preserving alias");
 hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
static void env_failure(HeyStr name,int after,const char *message){
 HeyFrameCleanup *frame=hey_thread_errors.frames;HeyRuntimeRecovery recovery;volatile int returned=0;
 hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
 if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){HeyStr value=after==3?CALL_READ_TYPE(name):after==2?CALL_READ(name):after==1?CALL_AFTER_FAILURE(name):CALL_ENV(name);hey_str_release(&value);returned=1;}
 hey_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&hey_thread_errors.count==1,"single first failure");check(strstr(hey_runtime_last_error_message(),message)!=NULL,"first diagnostic");check(hey_thread_errors.frames==frame,"owner frame restored");
 hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
static void join_failure(HeyStr name,HeyStr dir,HeyStr leaf,int mode){
 HeyFrameCleanup *frame=hey_thread_errors.frames;HeyRuntimeRecovery recovery;volatile int returned=0;
 hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
 if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){HeyStr value=mode==1?CALL_EFFECTS(dir,leaf):mode==2?CALL_KERNEL_AFTER_PREFIX(name,dir,leaf):CALL_JOIN(dir,leaf);hey_str_release(&value);returned=1;}
 hey_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&hey_thread_errors.count==1,"single path failure");check(strstr(hey_runtime_last_error_message(),"NUL")!=NULL,"path refuses counted NUL");check(hey_thread_errors.frames==frame,"path owner frames restored");
 hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
static void finish_transport(void){
 check(transport_sds_born==transport_sds_dead,"balanced String backing owners");printf("String transport %s SDS=%llu/%llu\n",failed?"FAIL":"PASS",transport_sds_born,transport_sds_dead);if(failed)_Exit(91);
}
__attribute__((constructor)) static void exercise_transport(void){
 atexit(finish_transport);
 hey_runtime_init();
 const char *key="HEY_DECLARED_STRING_TRANSPORT";const char long_value[]="a long environment value retained after its source and input name are retired";
 check(setenv(key,long_value,1)==0,"environment fixture");unsetenv("HEY_DECLARED_STRING_MISSING");
 HeyStr name=hey_str_from_bytes(key,strlen(key)),missing=hey_str_from_bytes("HEY_DECLARED_STRING_MISSING",strlen("HEY_DECLARED_STRING_MISSING")),fallback=hey_str_from_bytes("a counted fallback including\0the tail",sizeof("a counted fallback including\0the tail")-1);
 for(int i=0;i<100;i++){HeyStr value=CALL_ENV(name);text_is(value,long_value,strlen(long_value));hey_str_release(&value);check(CALL_NONEMPTY(name),"String comparison after declared transport");check(!CALL_NONEMPTY(missing),"missing environment is empty");}
 HeyStr value=CALL_ENV(name);check(setenv(key,"replacement",1)==0,"environment replacement");hey_str_release(&name);text_is(value,long_value,strlen(long_value));hey_str_release(&value);name=hey_str_from_bytes(key,strlen(key));
 HeyStr saved_fallback=fallback;hey_str_retain(&saved_fallback);value=CALL_DEFAULT(missing,fallback);hey_str_release(&fallback);hey_str_release(&saved_fallback);text_is(value,"a counted fallback including\0the tail",sizeof("a counted fallback including\0the tail")-1);hey_str_release(&value);
 HeyStr empty=hey_str_empty(),dir=hey_str_from_bytes("a long ordinary path prefix",strlen("a long ordinary path prefix")),leaf=hey_str_from_bytes("a long ordinary leaf suffix",strlen("a long ordinary leaf suffix"));size_t dir_refs=refs(dir),leaf_refs=refs(leaf);
 value=CALL_JOIN(dir,leaf);text_is(value,"a long ordinary path prefix/a long ordinary leaf suffix",strlen("a long ordinary path prefix/a long ordinary leaf suffix"));hey_str_release(&value);check(refs(dir)==dir_refs&&refs(leaf)==leaf_refs,"borrowed join inputs unchanged");
 value=CALL_EFFECTS(dir,leaf);hey_str_release(&value);
 value=CALL_CWD();HeyValue expected=hey_env_cwd_builtin();text_is(value,hey_string_value_data(&expected),hey_string_value_length(&expected));hey_str_release(&value);hey_value_release(expected);
 value=CALL_OS();expected=hey_env_os_builtin();text_is(value,hey_string_value_data(&expected),hey_string_value_length(&expected));hey_str_release(&value);hey_value_release(expected);
 value=CALL_ARCH();expected=hey_env_arch_builtin();text_is(value,hey_string_value_data(&expected),hey_string_value_length(&expected));hey_str_release(&value);hey_value_release(expected);
 value=CALL_UTC();check(value.length>=20&&hey_str_data(&value)[10]=='T'&&hey_str_data(&value)[value.length-1]=='Z',"owned UTC String result");hey_str_release(&value);
 HeyStr counted=hey_str_from_bytes("text\0data",9);HeyValue input={.kind=HEY_STRING,.as.str=hey_str_to_owned(&counted)};
 value=CALL_JSON(counted);expected=hey_json_stringify(hey_value_clone(input));text_is(value,hey_string_value_data(&expected),hey_string_value_length(&expected));hey_str_release(&value);hey_value_release(expected);
 value=CALL_SHA(counted);expected=hey_crypto_sha256_text_builtin(hey_value_clone(input));text_is(value,hey_string_value_data(&expected),hey_string_value_length(&expected));hey_str_release(&value);hey_value_release(expected);hey_value_release(input);
 char file_path[4096];snprintf(file_path,sizeof(file_path),"%s/file.XXXXXX",getenv("HEY_TRANSPORT_FIXTURE_DIRECTORY"));int file=mkstemp(file_path);check(file>=0,"owned file fixture");check(write(file,"read data",9)==9,"text file bytes");close(file);HeyStr path=hey_str_from_bytes(file_path,strlen(file_path));value=CALL_READ(path);text_is(value,"read data",9);hey_str_release(&value);value=CALL_READ_TYPE(path);text_is(value,"string",6);hey_str_release(&value);
 transport_wrong_result=2;env_failure(path,3,"boxed String");transport_wrong_result=0;
 file=open(file_path,O_WRONLY|O_TRUNC);check(file>=0&&write(file,"read\0data",9)==9,"NUL refusal fixture");close(file);HeyValue *full=CALL_READ_VALUE(path);check(full&&full->kind==HEY_STRING&&hey_string_value_length(full)==9&&!memcmp(hey_string_value_data(full),"read\0data",9),"Files.read preserves every byte through original Value ABI");hey_llvm_release_value_ptr(full);HeyValue binary=hey_read_bytes_builtin(hey_string(file_path));check(binary.kind==HEY_BYTES&&binary.as.bytes_value.length==9&&!memcmp(binary.as.bytes_value.data,"read\0data",9),"read_bytes semantic counted byte contract");hey_value_release(binary);env_failure(path,2,"found a NUL byte");read_failure(path,2,"found a NUL byte");unlink(file_path);for(int twin=0;twin<3;twin++)read_failure(path,twin,"could not open read file");hey_str_release(&path);
 HeyStr bad_name=hey_str_from_bytes("HEY_DECLARED_STRING_TRANSPORT\0suffix",sizeof("HEY_DECLARED_STRING_TRANSPORT\0suffix")-1),bad_path=hey_str_from_bytes("long path\0unretained tail",sizeof("long path\0unretained tail")-1);
 size_t bad_path_refs=refs(bad_path);
 for(int i=0;i<20;i++){
  for(int twin=0;twin<3;twin++)read_failure(bad_path,twin,"NUL");
  env_failure(bad_name,0,"NUL");env_failure(name,1,"arithmetic: / by zero");env_failure(bad_path,2,"NUL");check(refs(bad_path)==bad_path_refs,"owned read_text argument credit survives NUL-path failure");join_failure(name,dir,bad_path,2);
  check(refs(dir)==dir_refs&&refs(leaf)==leaf_refs,"borrowed arguments survive failure");value=CALL_JOIN(empty,leaf);text_is(value,hey_str_data(&leaf),leaf.length);hey_str_release(&value);
 }
 join_failure(name,bad_path,leaf,1);
 transport_wrong_result=1;env_failure(name,0,"boxed String");transport_wrong_result=0;value=CALL_ENV(name);text_is(value,"replacement",11);hey_str_release(&value);
 HeyValue owner=hey_string("compiler-handle owner remains borrowed across the path kernel refusal");HeyValue handle=hey_compiler_node_borrow_handle_create(hey_value_clone(owner),&owner);HeyCompilerNodeBorrowHandleSlot *slot=hey_compiler_node_borrow_handle_slot(&handle);size_t handle_refs=slot->refs;unsigned long long promotions=atomic_load_explicit(&hey_alloc_stats.node_borrow_promotions,memory_order_relaxed);
 HeyValue *a=hey_llvm_box_value(hey_value_clone(handle)),*b=hey_llvm_box_value(hey_string("leaf"));HeyFrameCleanup *frame=hey_thread_errors.frames;HeyRuntimeRecovery recovery;volatile int returned=0;
 hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){value=CALL_JOIN_VALUES(a,b);hey_str_release(&value);returned=1;}hey_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&strstr(hey_runtime_last_error_message(),"path_join expects string, string")!=NULL,"compiler handle rejected without reinterpretation");check(hey_thread_errors.frames==frame,"dynamic input failure frame restored");check(slot->refs==handle_refs+1,"borrow credit preserved");check(atomic_load_explicit(&hey_alloc_stats.node_borrow_promotions,memory_order_relaxed)==promotions,"no compiler handle promotion");hey_runtime_error_silence_pop();hey_runtime_clear_error();hey_llvm_release_value_ptr(a);hey_llvm_release_value_ptr(b);check(slot->refs==handle_refs,"caller retains handle owner");hey_value_release(handle);hey_value_release(owner);
 hey_str_release(&name);hey_str_release(&missing);hey_str_release(&dir);hey_str_release(&leaf);hey_str_release(&counted);hey_str_release(&bad_name);hey_str_release(&bad_path);
 unsigned long long made=hey_alloc_shard_total(HEY_SHARD_BOXES_MADE),retired=hey_alloc_shard_total(HEY_SHARD_BOXES_RETIRED);
 fprintf(stderr,"TRANSPORT_PREMAIN_BOXES %llu %llu\n",made,retired);check(made==retired,"pre-main source/native box credits balanced before main resets counters");
}
