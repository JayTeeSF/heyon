#include "effect_records_runtime.c"
#include "effect_records_symbols.h"
extern JytValue *CALL_ALL(JytValue *), *CALL_FAILURE(JytValue *);
static int failed;
static void check(int ok,const char *message){if(!ok){fprintf(stderr,"effect: %s\n",message);failed=1;}}
static void drop(JytValue *value){jyt_llvm_release_value_ptr(value);}
static void fault(JytValue *value){
  JytFrameCleanup *frames=jyt_thread_errors.frames;
  unsigned long long s=effect_sds_born-effect_sds_dead;
  JytRuntimeRecovery recovery;volatile int returned=0;
  jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
  if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){drop(CALL_FAILURE(value));returned=1;}
  jyt_runtime_recovery_pop(&recovery,returned?0:1);
  check(!returned&&jyt_thread_errors.count==1,"one original failure");
  check(strcmp(jyt_runtime_last_error_message(),"discarded call first failure with an owned String")==0,"exact diagnostic");
  check(jyt_thread_errors.frames==frames,"caller frame restored");
  check(effect_sds_born-effect_sds_dead==s,"failure backing balance");
  jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
}
int main(void){
  jyt_runtime_init();
  static const char bytes[]="borrowed immutable String \0 UTF8 \xc3\xa9 kept across discarded calls";
  JytValue text=jyt_string_from_range(bytes,sizeof(bytes)-1),alias=jyt_value_clone(text);
  for(int n=0;n<20;n++){
    JytValue *result=CALL_ALL(&text);check(result&&jyt_value_equal_borrowed(*result,alias),"borrowed input survived discarded alias");drop(result);
    fault(&text);check(jyt_value_equal_borrowed(text,alias),"borrowed input survived caller unwind");
  }
  jyt_value_release(text);JytValue *result=CALL_ALL(&alias);jyt_value_release(alias);
  check(result&&result->kind==JYT_STRING&&jyt_string_length(result)==sizeof(bytes)-1&&memcmp(jyt_string_value_data(result),bytes,sizeof(bytes)-1)==0,"returned alias survives original retirement");drop(result);
  jyt_runtime_shutdown();
  check(effect_sds_born>0&&effect_sds_born==effect_sds_dead,"SDS final retirements");
  fprintf(stderr,"EFFECT_SDS %llu/%llu\n",effect_sds_born,effect_sds_dead);
  return failed?91:0;
}
