#include "effect_records_runtime.c"
#include "effect_records_symbols.h"
extern HeyValue *CALL_ALL(HeyValue *), *CALL_FAILURE(HeyValue *);
static int failed;
static void check(int ok,const char *message){if(!ok){fprintf(stderr,"effect: %s\n",message);failed=1;}}
static void drop(HeyValue *value){hey_llvm_release_value_ptr(value);}
static void fault(HeyValue *value){
  HeyFrameCleanup *frames=hey_thread_errors.frames;
  unsigned long long s=effect_sds_born-effect_sds_dead;
  HeyRuntimeRecovery recovery;volatile int returned=0;
  hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
  if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){drop(CALL_FAILURE(value));returned=1;}
  hey_runtime_recovery_pop(&recovery,returned?0:1);
  check(!returned&&hey_thread_errors.count==1,"one original failure");
  check(strcmp(hey_runtime_last_error_message(),"discarded call first failure with an owned String")==0,"exact diagnostic");
  check(hey_thread_errors.frames==frames,"caller frame restored");
  check(effect_sds_born-effect_sds_dead==s,"failure backing balance");
  hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
int main(void){
  hey_runtime_init();
  static const char bytes[]="borrowed immutable String \0 UTF8 \xc3\xa9 kept across discarded calls";
  HeyValue text=hey_string_from_range(bytes,sizeof(bytes)-1),alias=hey_value_clone(text);
  for(int n=0;n<20;n++){
    HeyValue *result=CALL_ALL(&text);check(result&&hey_value_equal_borrowed(*result,alias),"borrowed input survived discarded alias");drop(result);
    fault(&text);check(hey_value_equal_borrowed(text,alias),"borrowed input survived caller unwind");
  }
  hey_value_release(text);HeyValue *result=CALL_ALL(&alias);hey_value_release(alias);
  check(result&&result->kind==HEY_STRING&&hey_string_length(result)==sizeof(bytes)-1&&memcmp(hey_string_value_data(result),bytes,sizeof(bytes)-1)==0,"returned alias survives original retirement");drop(result);
  hey_runtime_shutdown();
  check(effect_sds_born>0&&effect_sds_born==effect_sds_dead,"SDS final retirements");
  fprintf(stderr,"EFFECT_SDS %llu/%llu\n",effect_sds_born,effect_sds_dead);
  return failed?91:0;
}
