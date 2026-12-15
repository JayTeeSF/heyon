#include "../../../runtime/hey_runtime_bundle.c"
#include "value_cell_symbols.h"
extern HeyValue *CELL_FAILURE(int64_t,HeyValue *,HeyValue *);
static HeyValue *input,*next;
static int flag,continued,calls;
HeyValue *CELL_FAILURE_VALUE(HeyValue *value){(void)value;calls++;const char message[]="Value cell failure\0tail";hey_runtime_fail_range(HEY_FAILURE_ARITHMETIC,message,sizeof message-1);continued++;return NULL;}
static int64_t exercise(void){HeyValue *result=CELL_FAILURE(flag,input,next);continued++;hey_llvm_release_value_ptr(result);return 0;}
int main(void){
  hey_runtime_init();hey_runtime_error_silence_push();const char text[]="long\0borrowed caller survives";
  for(int n=0;n<100;n++)for(flag=0;flag<2;flag++){
    input=hey_llvm_box_value(hey_string_from_range(text,sizeof text-1));next=hey_llvm_box_value(hey_json_from_cstr("{\"next\":[true,7]}"));
    HeyValue *alias=hey_llvm_value_clone_ptr(input);size_t refs=hey_sds_refs(hey_str_data(&input->as.str));unsigned heap_refs=next->as.json_value->refs;
    HeyFrameCleanup *before=hey_thread_errors.frames;int errors=hey_runtime_error_probe_begin();if(hey_runtime_error_probe_end(errors))return 2;continued=calls=0;
    int64_t result=hey_runtime_run_entry(exercise);
    if(result!=70||continued||calls!=1||hey_thread_errors.frames!=before||hey_runtime_last_failure_kind()!=HEY_FAILURE_ARITHMETIC)return 3;
    if(hey_sds_refs(hey_str_data(&input->as.str))!=refs||next->as.json_value->refs!=heap_refs||!hey_value_equal_borrowed(*input,*alias))return 4;
    HeyValue reason=hey_runtime_last_error_value();const char expected[]="arithmetic: Value cell failure\0tail";if(hey_string_length(&reason)!=sizeof expected-1||memcmp(hey_string_value_data(&reason),expected,sizeof expected-1))return 5;hey_value_release(reason);
    hey_llvm_release_value_ptr(alias);hey_llvm_release_value_ptr(input);hey_llvm_release_value_ptr(next);hey_runtime_clear_error();
  }
  hey_runtime_error_silence_pop();hey_runtime_shutdown();return 0;
}
