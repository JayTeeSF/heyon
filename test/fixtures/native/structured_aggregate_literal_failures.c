#include "../../../runtime/hey_runtime_bundle.c"
extern HeyValue *hey_fn_failure_list(HeyValue*),*hey_fn_failure_record(HeyValue*);
extern HeyValue *hey_fn_computed_failure(HeyValue*,HeyValue*);
static HeyValue *input,*key_input;
static HeyValue borrow_owner;
static int selected,calls,storage,map,continued;
HeyValue *hey_fn_fault_field(HeyValue *value){
  calls++;
  if(calls!=selected)return hey_llvm_value_clone_ptr(value);
  if(storage){borrow_owner=hey_string("borrow field owns a long String during rejected construction");return hey_llvm_box_value(hey_compiler_node_borrow_handle_create(borrow_owner,&borrow_owner));}
  const char message[]="aggregate field failure\0tail";hey_runtime_fail_range(HEY_FAILURE_ARITHMETIC,message,sizeof message-1);continued++;return NULL;
}
static int64_t exercise(void){HeyValue *result=map?hey_fn_failure_record(input):hey_fn_failure_list(input);continued++;hey_llvm_release_value_ptr(result);return 0;}
static int64_t computed_exercise(void){HeyValue *v=hey_fn_computed_failure(key_input,input);continued++;hey_llvm_release_value_ptr(v);return 0;}
static int64_t restored(void){HeyValue *v=hey_llvm_nil_value();hey_llvm_release_value_ptr(v);return 0;}
int main(void){
  hey_runtime_init();hey_runtime_error_silence_push();
  for(int n=0;n<100;n++)for(map=0;map<2;map++)for(storage=0;storage<2;storage++)for(selected=1;selected<=3;selected++){
    input=hey_llvm_box_value(hey_string_from_range("caller\0owns a heap String across aggregate failure",49));HeyValue *alias=hey_llvm_value_clone_ptr(input);
    size_t refs=hey_sds_refs(hey_str_data(&input->as.str));HeyFrameCleanup *before=hey_thread_errors.frames;calls=continued=0;
    if(hey_runtime_run_entry(exercise)!=70||continued||calls!=selected||hey_thread_errors.frames!=before)abort();
    if(hey_sds_refs(hey_str_data(&input->as.str))!=refs||!hey_value_equal_borrowed(*input,*alias))abort();
    if(storage){if(!strstr(hey_runtime_last_error_message(),"compiler-node borrow cannot be stored"))abort();}
    else{HeyValue reason=hey_runtime_last_error_value();const char expected[]="arithmetic: aggregate field failure\0tail";if(hey_runtime_last_failure_kind()!=HEY_FAILURE_ARITHMETIC||hey_string_length(&reason)!=sizeof expected-1||memcmp(hey_string_value_data(&reason),expected,sizeof expected-1))abort();hey_value_release(reason);}
    if(hey_runtime_run_entry(restored)!=0)abort();hey_runtime_clear_error();hey_llvm_release_value_ptr(alias);hey_llvm_release_value_ptr(input);
  }
  for(int n=0;n<100;n++)for(int kind=0;kind<5;kind++){
    input=hey_llvm_box_value(hey_string("caller owns the value across invalid computed key"));
    HeyValue key=kind==0?hey_bool(1):kind==1?hey_nil():kind==2?hey_float(1.5):kind==3?hey_json_empty_array():hey_json_empty_object();
    key_input=hey_llvm_box_value(key);HeyValue *alias=hey_llvm_value_clone_ptr(input);size_t refs=hey_sds_refs(hey_str_data(&input->as.str));HeyFrameCleanup *before=hey_thread_errors.frames;
    selected=0;calls=continued=0;if(hey_runtime_run_entry(computed_exercise)!=70||continued||calls!=2||hey_thread_errors.frames!=before)abort();
    if(!strstr(hey_runtime_last_error_message(),"a Map key must be a String or an Int")||hey_sds_refs(hey_str_data(&input->as.str))!=refs||!hey_value_equal_borrowed(*input,*alias))abort();
    hey_llvm_release_value_ptr(alias);hey_llvm_release_value_ptr(key_input);hey_llvm_release_value_ptr(input);hey_runtime_clear_error();
  }
  hey_runtime_error_silence_pop();hey_runtime_shutdown();return 0;
}
