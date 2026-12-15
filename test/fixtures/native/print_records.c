#include "print_records_runtime.c"
#include "print_records_symbols.h"
extern HeyValue *CALL_DYNAMIC(HeyValue *), *CALL_SCALARS(void), *CALL_FAILURE(void);
static int failed;
static void check(int ok,const char *message){if(!ok){fprintf(stderr,"print: %s\n",message);failed=1;}}
static void drop(HeyValue *value){hey_llvm_release_value_ptr(value);}
static void fault(HeyValue *node,int operand){
  HeyFrameCleanup *frames=hey_thread_errors.frames;
  unsigned long long s=print_sds_born-print_sds_dead;
  HeyRuntimeRecovery recovery;volatile int returned=0;
  hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
  if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){drop(operand?CALL_FAILURE():CALL_DYNAMIC(node));returned=1;}
  hey_runtime_recovery_pop(&recovery,returned?0:1);
  check(!returned&&hey_thread_errors.count==1,"one original failure");
  check(strcmp(hey_runtime_last_error_message(),operand?"the first print operand failure with an owned String":"compiler-node borrow cannot be rendered or serialized; promote it to owned first")==0,"exact first diagnostic");
  check(hey_thread_errors.frames==frames,"caller frame restored");
  check(print_sds_born-print_sds_dead==s,"unwind backing balance");
  hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
int main(void){
  hey_runtime_init();
  static const char bytes[]="long borrowed counted String \0 UTF8 \xc3\xa9"; HeyValue text=hey_string_from_range(bytes,sizeof(bytes)-1);
  HeyValue alias=hey_value_clone(text),secret=hey_secret_new_builtin(hey_string("private")),nil=hey_nil();
  drop(CALL_SCALARS());
  for(int n=0;n<20;n++){
    drop(CALL_DYNAMIC(&text));check(hey_value_equal_borrowed(text,alias),"borrowed source survives print");
    HeyValue node=hey_compiler_node_borrow_handle_create(hey_nil(),&text);
    fault(&node,0);check(hey_compiler_node_borrow_handle_value(&node)==&text,"node handle survives refusal");hey_value_release(node);
  }
  hey_value_release(text);drop(CALL_DYNAMIC(&alias));drop(CALL_DYNAMIC(&secret));drop(CALL_DYNAMIC(&nil));
  fault(NULL,1);
  hey_value_release(alias);hey_value_release(secret);
  hey_runtime_shutdown();
  check(print_sds_born>0&&print_sds_born==print_sds_dead,"SDS final retirements");
  fprintf(stderr,"PRINT_SDS %llu/%llu\n",print_sds_born,print_sds_dead);
  return failed?91:0;
}
