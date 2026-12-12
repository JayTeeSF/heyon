#include "../../../runtime/jyt_runtime_bundle.c"
#include "value_cell_symbols.h"
extern JytValue *CELL_FAILURE(int64_t,JytValue *,JytValue *);
static JytValue *input,*next;
static int flag,continued,calls;
JytValue *CELL_FAILURE_VALUE(JytValue *value){(void)value;calls++;const char message[]="Value cell failure\0tail";jyt_runtime_fail_range(JYT_FAILURE_ARITHMETIC,message,sizeof message-1);continued++;return NULL;}
static int64_t exercise(void){JytValue *result=CELL_FAILURE(flag,input,next);continued++;jyt_llvm_release_value_ptr(result);return 0;}
int main(void){
  jyt_runtime_init();jyt_runtime_error_silence_push();const char text[]="long\0borrowed caller survives";
  for(int n=0;n<100;n++)for(flag=0;flag<2;flag++){
    input=jyt_llvm_box_value(jyt_string_from_range(text,sizeof text-1));next=jyt_llvm_box_value(hey_json_from_cstr("{\"next\":[true,7]}"));
    JytValue *alias=jyt_llvm_value_clone_ptr(input);size_t refs=jyt_sds_refs(jyt_str_data(&input->as.str));unsigned heap_refs=next->as.json_value->refs;
    JytFrameCleanup *before=jyt_thread_errors.frames;int errors=hey_runtime_error_probe_begin();if(hey_runtime_error_probe_end(errors))return 2;continued=calls=0;
    int64_t result=jyt_runtime_run_entry(exercise);
    if(result!=70||continued||calls!=1||jyt_thread_errors.frames!=before||jyt_runtime_last_failure_kind()!=JYT_FAILURE_ARITHMETIC)return 3;
    if(jyt_sds_refs(jyt_str_data(&input->as.str))!=refs||next->as.json_value->refs!=heap_refs||!jyt_value_equal_borrowed(*input,*alias))return 4;
    JytValue reason=hey_runtime_last_error_value();const char expected[]="arithmetic: Value cell failure\0tail";if(jyt_string_length(&reason)!=sizeof expected-1||memcmp(jyt_string_value_data(&reason),expected,sizeof expected-1))return 5;jyt_value_release(reason);
    jyt_llvm_release_value_ptr(alias);jyt_llvm_release_value_ptr(input);jyt_llvm_release_value_ptr(next);jyt_runtime_clear_error();
  }
  jyt_runtime_error_silence_pop();jyt_runtime_shutdown();return 0;
}
