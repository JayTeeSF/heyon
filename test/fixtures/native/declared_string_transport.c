#include "declared_string_transport_runtime.c"
#include "declared_string_transport_symbols.h"
extern JytStr CALL_ENV(JytStr),CALL_DEFAULT(JytStr,JytStr),CALL_CWD(void),CALL_OS(void),CALL_ARCH(void),CALL_UTC(void),CALL_JSON(JytStr),CALL_SHA(JytStr),CALL_READ(JytStr),CALL_READ_TYPE(JytStr),CALL_JOIN(JytStr,JytStr),CALL_EFFECTS(JytStr,JytStr),CALL_AFTER_FAILURE(JytStr),CALL_KERNEL_AFTER_PREFIX(JytStr,JytStr,JytStr);
extern JytStr CALL_JOIN_VALUES(JytValue*,JytValue*);
extern JytValue *CALL_READ_VALUE(JytStr);
extern int64_t CALL_NONEMPTY(JytStr);
static int failed;
static void check(int ok,const char *why){if(!ok){fprintf(stderr,"String transport: %s\n",why);failed=1;}}
static void text_is(JytStr value,const char *bytes,size_t count){check(value.length==count&&!memcmp(jyt_str_data(&value),bytes,count),"counted result bytes");}
static size_t refs(JytStr value){return jyt_str_class(&value)==JYT_STR_OWNED?jyt_sds_refs(jyt_str_data(&value)):0;}
static void read_failure(JytStr path,int twin,const char *message){
 JytFrameCleanup *frame=jyt_thread_errors.frames;JytRuntimeRecovery recovery;volatile int returned=0;size_t before=refs(path);
 jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
 if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){
  JytValue input={.kind=JYT_STRING,.as.str=jyt_str_to_owned(&path)};
  JytValue result=twin==0?hey_read_consume(input):twin==1?jyt_read_bytes_builtin(input):jyt_read_text_builtin(input);
  jyt_value_release(result);returned=1;
 }
 jyt_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&jyt_thread_errors.count==1,"consuming read twin first failure");check(strstr(jyt_runtime_last_error_message(),message)!=NULL,"consuming read twin diagnostic");check(jyt_thread_errors.frames==frame,"consuming read twin restores frame");check(refs(path)==before,"consuming read twin releases transferred path while preserving alias");
 jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
}
static void env_failure(JytStr name,int after,const char *message){
 JytFrameCleanup *frame=jyt_thread_errors.frames;JytRuntimeRecovery recovery;volatile int returned=0;
 jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
 if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){JytStr value=after==3?CALL_READ_TYPE(name):after==2?CALL_READ(name):after==1?CALL_AFTER_FAILURE(name):CALL_ENV(name);jyt_str_release(&value);returned=1;}
 jyt_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&jyt_thread_errors.count==1,"single first failure");check(strstr(jyt_runtime_last_error_message(),message)!=NULL,"first diagnostic");check(jyt_thread_errors.frames==frame,"owner frame restored");
 jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
}
static void join_failure(JytStr name,JytStr dir,JytStr leaf,int mode){
 JytFrameCleanup *frame=jyt_thread_errors.frames;JytRuntimeRecovery recovery;volatile int returned=0;
 jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
 if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){JytStr value=mode==1?CALL_EFFECTS(dir,leaf):mode==2?CALL_KERNEL_AFTER_PREFIX(name,dir,leaf):CALL_JOIN(dir,leaf);jyt_str_release(&value);returned=1;}
 jyt_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&jyt_thread_errors.count==1,"single path failure");check(strstr(jyt_runtime_last_error_message(),"NUL")!=NULL,"path refuses counted NUL");check(jyt_thread_errors.frames==frame,"path owner frames restored");
 jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
}
static void finish_transport(void){
 check(transport_sds_born==transport_sds_dead,"balanced String backing owners");printf("String transport %s SDS=%llu/%llu\n",failed?"FAIL":"PASS",transport_sds_born,transport_sds_dead);if(failed)_Exit(91);
}
__attribute__((constructor)) static void exercise_transport(void){
 atexit(finish_transport);
 jyt_runtime_init();
 const char *key="HEY_DECLARED_STRING_TRANSPORT";const char long_value[]="a long environment value retained after its source and input name are retired";
 check(setenv(key,long_value,1)==0,"environment fixture");unsetenv("HEY_DECLARED_STRING_MISSING");
 JytStr name=jyt_str_from_bytes(key,strlen(key)),missing=jyt_str_from_bytes("HEY_DECLARED_STRING_MISSING",strlen("HEY_DECLARED_STRING_MISSING")),fallback=jyt_str_from_bytes("a counted fallback including\0the tail",sizeof("a counted fallback including\0the tail")-1);
 for(int i=0;i<100;i++){JytStr value=CALL_ENV(name);text_is(value,long_value,strlen(long_value));jyt_str_release(&value);check(CALL_NONEMPTY(name),"String comparison after declared transport");check(!CALL_NONEMPTY(missing),"missing environment is empty");}
 JytStr value=CALL_ENV(name);check(setenv(key,"replacement",1)==0,"environment replacement");jyt_str_release(&name);text_is(value,long_value,strlen(long_value));jyt_str_release(&value);name=jyt_str_from_bytes(key,strlen(key));
 JytStr saved_fallback=fallback;jyt_str_retain(&saved_fallback);value=CALL_DEFAULT(missing,fallback);jyt_str_release(&fallback);jyt_str_release(&saved_fallback);text_is(value,"a counted fallback including\0the tail",sizeof("a counted fallback including\0the tail")-1);jyt_str_release(&value);
 JytStr empty=jyt_str_empty(),dir=jyt_str_from_bytes("a long ordinary path prefix",strlen("a long ordinary path prefix")),leaf=jyt_str_from_bytes("a long ordinary leaf suffix",strlen("a long ordinary leaf suffix"));size_t dir_refs=refs(dir),leaf_refs=refs(leaf);
 value=CALL_JOIN(dir,leaf);text_is(value,"a long ordinary path prefix/a long ordinary leaf suffix",strlen("a long ordinary path prefix/a long ordinary leaf suffix"));jyt_str_release(&value);check(refs(dir)==dir_refs&&refs(leaf)==leaf_refs,"borrowed join inputs unchanged");
 value=CALL_EFFECTS(dir,leaf);jyt_str_release(&value);
 value=CALL_CWD();JytValue expected=jyt_env_cwd_builtin();text_is(value,jyt_string_value_data(&expected),jyt_string_value_length(&expected));jyt_str_release(&value);jyt_value_release(expected);
 value=CALL_OS();expected=jyt_env_os_builtin();text_is(value,jyt_string_value_data(&expected),jyt_string_value_length(&expected));jyt_str_release(&value);jyt_value_release(expected);
 value=CALL_ARCH();expected=jyt_env_arch_builtin();text_is(value,jyt_string_value_data(&expected),jyt_string_value_length(&expected));jyt_str_release(&value);jyt_value_release(expected);
 value=CALL_UTC();check(value.length>=20&&jyt_str_data(&value)[10]=='T'&&jyt_str_data(&value)[value.length-1]=='Z',"owned UTC String result");jyt_str_release(&value);
 JytStr counted=jyt_str_from_bytes("text\0data",9);JytValue input={.kind=JYT_STRING,.as.str=jyt_str_to_owned(&counted)};
 value=CALL_JSON(counted);expected=jyt_json_stringify(jyt_value_clone(input));text_is(value,jyt_string_value_data(&expected),jyt_string_value_length(&expected));jyt_str_release(&value);jyt_value_release(expected);
 value=CALL_SHA(counted);expected=jyt_crypto_sha256_text_builtin(jyt_value_clone(input));text_is(value,jyt_string_value_data(&expected),jyt_string_value_length(&expected));jyt_str_release(&value);jyt_value_release(expected);jyt_value_release(input);
 char file_path[4096];snprintf(file_path,sizeof(file_path),"%s/file.XXXXXX",getenv("HEY_TRANSPORT_FIXTURE_DIRECTORY"));int file=mkstemp(file_path);check(file>=0,"owned file fixture");check(write(file,"read data",9)==9,"text file bytes");close(file);JytStr path=jyt_str_from_bytes(file_path,strlen(file_path));value=CALL_READ(path);text_is(value,"read data",9);jyt_str_release(&value);value=CALL_READ_TYPE(path);text_is(value,"string",6);jyt_str_release(&value);
 transport_wrong_result=2;env_failure(path,3,"boxed String");transport_wrong_result=0;
 file=open(file_path,O_WRONLY|O_TRUNC);check(file>=0&&write(file,"read\0data",9)==9,"NUL refusal fixture");close(file);JytValue *full=CALL_READ_VALUE(path);check(full&&full->kind==JYT_STRING&&jyt_string_value_length(full)==9&&!memcmp(jyt_string_value_data(full),"read\0data",9),"Files.read preserves every byte through original Value ABI");jyt_llvm_release_value_ptr(full);JytValue binary=jyt_read_bytes_builtin(jyt_string(file_path));check(binary.kind==JYT_BYTES&&binary.as.bytes_value.length==9&&!memcmp(binary.as.bytes_value.data,"read\0data",9),"read_bytes semantic counted byte contract");jyt_value_release(binary);env_failure(path,2,"found a NUL byte");read_failure(path,2,"found a NUL byte");unlink(file_path);for(int twin=0;twin<3;twin++)read_failure(path,twin,"could not open read file");jyt_str_release(&path);
 JytStr bad_name=jyt_str_from_bytes("HEY_DECLARED_STRING_TRANSPORT\0suffix",sizeof("HEY_DECLARED_STRING_TRANSPORT\0suffix")-1),bad_path=jyt_str_from_bytes("long path\0unretained tail",sizeof("long path\0unretained tail")-1);
 size_t bad_path_refs=refs(bad_path);
 for(int i=0;i<20;i++){
  for(int twin=0;twin<3;twin++)read_failure(bad_path,twin,"NUL");
  env_failure(bad_name,0,"NUL");env_failure(name,1,"arithmetic: / by zero");env_failure(bad_path,2,"NUL");check(refs(bad_path)==bad_path_refs,"owned read_text argument credit survives NUL-path failure");join_failure(name,dir,bad_path,2);
  check(refs(dir)==dir_refs&&refs(leaf)==leaf_refs,"borrowed arguments survive failure");value=CALL_JOIN(empty,leaf);text_is(value,jyt_str_data(&leaf),leaf.length);jyt_str_release(&value);
 }
 join_failure(name,bad_path,leaf,1);
 transport_wrong_result=1;env_failure(name,0,"boxed String");transport_wrong_result=0;value=CALL_ENV(name);text_is(value,"replacement",11);jyt_str_release(&value);
 JytValue owner=jyt_string("compiler-handle owner remains borrowed across the path kernel refusal");JytValue handle=hey_compiler_node_borrow_handle_create(jyt_value_clone(owner),&owner);HeyCompilerNodeBorrowHandleSlot *slot=hey_compiler_node_borrow_handle_slot(&handle);size_t handle_refs=slot->refs;unsigned long long promotions=atomic_load_explicit(&jyt_alloc_stats.node_borrow_promotions,memory_order_relaxed);
 JytValue *a=jyt_llvm_box_value(jyt_value_clone(handle)),*b=jyt_llvm_box_value(jyt_string("leaf"));JytFrameCleanup *frame=jyt_thread_errors.frames;JytRuntimeRecovery recovery;volatile int returned=0;
 jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){value=CALL_JOIN_VALUES(a,b);jyt_str_release(&value);returned=1;}jyt_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&strstr(jyt_runtime_last_error_message(),"path_join expects string, string")!=NULL,"compiler handle rejected without reinterpretation");check(jyt_thread_errors.frames==frame,"dynamic input failure frame restored");check(slot->refs==handle_refs+1,"borrow credit preserved");check(atomic_load_explicit(&jyt_alloc_stats.node_borrow_promotions,memory_order_relaxed)==promotions,"no compiler handle promotion");jyt_runtime_error_silence_pop();jyt_runtime_clear_error();jyt_llvm_release_value_ptr(a);jyt_llvm_release_value_ptr(b);check(slot->refs==handle_refs,"caller retains handle owner");jyt_value_release(handle);jyt_value_release(owner);
 jyt_str_release(&name);jyt_str_release(&missing);jyt_str_release(&dir);jyt_str_release(&leaf);jyt_str_release(&counted);jyt_str_release(&bad_name);jyt_str_release(&bad_path);
 unsigned long long made=jyt_alloc_shard_total(JYT_SHARD_BOXES_MADE),retired=jyt_alloc_shard_total(JYT_SHARD_BOXES_RETIRED);
 fprintf(stderr,"TRANSPORT_PREMAIN_BOXES %llu %llu\n",made,retired);check(made==retired,"pre-main source/native box credits balanced before main resets counters");
}
