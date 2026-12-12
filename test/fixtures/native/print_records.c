#include "print_records_runtime.c"
#include "print_records_symbols.h"
extern JytValue *CALL_DYNAMIC(JytValue *), *CALL_SCALARS(void), *CALL_FAILURE(void);
static int failed;
static void check(int ok,const char *message){if(!ok){fprintf(stderr,"print: %s\n",message);failed=1;}}
static void drop(JytValue *value){jyt_llvm_release_value_ptr(value);}
static void fault(JytValue *node,int operand){
  JytFrameCleanup *frames=jyt_thread_errors.frames;
  unsigned long long s=print_sds_born-print_sds_dead;
  JytRuntimeRecovery recovery;volatile int returned=0;
  jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
  if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){drop(operand?CALL_FAILURE():CALL_DYNAMIC(node));returned=1;}
  jyt_runtime_recovery_pop(&recovery,returned?0:1);
  check(!returned&&jyt_thread_errors.count==1,"one original failure");
  check(strcmp(jyt_runtime_last_error_message(),operand?"the first print operand failure with an owned String":"compiler-node borrow cannot be rendered or serialized; promote it to owned first")==0,"exact first diagnostic");
  check(jyt_thread_errors.frames==frames,"caller frame restored");
  check(print_sds_born-print_sds_dead==s,"unwind backing balance");
  jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
}
int main(void){
  jyt_runtime_init();
  static const char bytes[]="long borrowed counted String \0 UTF8 \xc3\xa9"; JytValue text=jyt_string_from_range(bytes,sizeof(bytes)-1);
  JytValue alias=jyt_value_clone(text),secret=jyt_secret_new_builtin(jyt_string("private")),nil=jyt_nil();
  drop(CALL_SCALARS());
  for(int n=0;n<20;n++){
    drop(CALL_DYNAMIC(&text));check(jyt_value_equal_borrowed(text,alias),"borrowed source survives print");
    JytValue node=hey_compiler_node_borrow_handle_create(jyt_nil(),&text);
    fault(&node,0);check(hey_compiler_node_borrow_handle_value(&node)==&text,"node handle survives refusal");jyt_value_release(node);
  }
  jyt_value_release(text);drop(CALL_DYNAMIC(&alias));drop(CALL_DYNAMIC(&secret));drop(CALL_DYNAMIC(&nil));
  fault(NULL,1);
  jyt_value_release(alias);jyt_value_release(secret);
  jyt_runtime_shutdown();
  check(print_sds_born>0&&print_sds_born==print_sds_dead,"SDS final retirements");
  fprintf(stderr,"PRINT_SDS %llu/%llu\n",print_sds_born,print_sds_dead);
  return failed?91:0;
}
