#include "../../../runtime/jyt_runtime_bundle.c"
extern JytValue *hey_fn_failure_list(JytValue*),*hey_fn_failure_record(JytValue*);
extern JytValue *hey_fn_computed_failure(JytValue*,JytValue*);
static JytValue *input,*key_input;
static JytValue borrow_owner;
static int selected,calls,storage,map,continued;
JytValue *hey_fn_fault_field(JytValue *value){
  calls++;
  if(calls!=selected)return jyt_llvm_value_clone_ptr(value);
  if(storage){borrow_owner=jyt_string("borrow field owns a long String during rejected construction");return jyt_llvm_box_value(hey_compiler_node_borrow_handle_create(borrow_owner,&borrow_owner));}
  const char message[]="aggregate field failure\0tail";jyt_runtime_fail_range(JYT_FAILURE_ARITHMETIC,message,sizeof message-1);continued++;return NULL;
}
static int64_t exercise(void){JytValue *result=map?hey_fn_failure_record(input):hey_fn_failure_list(input);continued++;jyt_llvm_release_value_ptr(result);return 0;}
static int64_t computed_exercise(void){JytValue *v=hey_fn_computed_failure(key_input,input);continued++;jyt_llvm_release_value_ptr(v);return 0;}
static int64_t restored(void){JytValue *v=jyt_llvm_nil_value();jyt_llvm_release_value_ptr(v);return 0;}
int main(void){
  jyt_runtime_init();jyt_runtime_error_silence_push();
  for(int n=0;n<100;n++)for(map=0;map<2;map++)for(storage=0;storage<2;storage++)for(selected=1;selected<=3;selected++){
    input=jyt_llvm_box_value(jyt_string_from_range("caller\0owns a heap String across aggregate failure",49));JytValue *alias=jyt_llvm_value_clone_ptr(input);
    size_t refs=jyt_sds_refs(jyt_str_data(&input->as.str));JytFrameCleanup *before=jyt_thread_errors.frames;calls=continued=0;
    if(jyt_runtime_run_entry(exercise)!=70||continued||calls!=selected||jyt_thread_errors.frames!=before)abort();
    if(jyt_sds_refs(jyt_str_data(&input->as.str))!=refs||!jyt_value_equal_borrowed(*input,*alias))abort();
    if(storage){if(!strstr(jyt_runtime_last_error_message(),"compiler-node borrow cannot be stored"))abort();}
    else{JytValue reason=hey_runtime_last_error_value();const char expected[]="arithmetic: aggregate field failure\0tail";if(jyt_runtime_last_failure_kind()!=JYT_FAILURE_ARITHMETIC||jyt_string_length(&reason)!=sizeof expected-1||memcmp(jyt_string_value_data(&reason),expected,sizeof expected-1))abort();jyt_value_release(reason);}
    if(jyt_runtime_run_entry(restored)!=0)abort();jyt_runtime_clear_error();jyt_llvm_release_value_ptr(alias);jyt_llvm_release_value_ptr(input);
  }
  for(int n=0;n<100;n++)for(int kind=0;kind<5;kind++){
    input=jyt_llvm_box_value(jyt_string("caller owns the value across invalid computed key"));
    JytValue key=kind==0?jyt_bool(1):kind==1?jyt_nil():kind==2?jyt_float(1.5):kind==3?jyt_json_empty_array():jyt_json_empty_object();
    key_input=jyt_llvm_box_value(key);JytValue *alias=jyt_llvm_value_clone_ptr(input);size_t refs=jyt_sds_refs(jyt_str_data(&input->as.str));JytFrameCleanup *before=jyt_thread_errors.frames;
    selected=0;calls=continued=0;if(jyt_runtime_run_entry(computed_exercise)!=70||continued||calls!=2||jyt_thread_errors.frames!=before)abort();
    if(!strstr(jyt_runtime_last_error_message(),"a Map key must be a String or an Int")||jyt_sds_refs(jyt_str_data(&input->as.str))!=refs||!jyt_value_equal_borrowed(*input,*alias))abort();
    jyt_llvm_release_value_ptr(alias);jyt_llvm_release_value_ptr(key_input);jyt_llvm_release_value_ptr(input);jyt_runtime_clear_error();
  }
  jyt_runtime_error_silence_pop();jyt_runtime_shutdown();return 0;
}
