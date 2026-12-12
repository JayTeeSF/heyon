#include "../../../runtime/jyt_runtime_bundle.c"
extern JytValue *hey_fn_nil_only(void),*hey_fn_nil_alias(void),*hey_fn_nil_call(void);
/* The fixture writes no types, so every parameter is a borrowed boxed Value: the flag is a boxed Bool the caller owns. */
extern JytValue *hey_fn_nil_body(JytValue*),*hey_fn_dynamic(JytValue*,JytValue*);
static int64_t exercise(void){
  JytValue *value=jyt_llvm_box_value(jyt_string("caller owns a long counted\0String"));
  JytValue *flags[2]={jyt_llvm_bool_value(0),jyt_llvm_bool_value(1)};
  for(int n=0;n<500;n++){
    JytValue *a=hey_fn_nil_only(),*b=hey_fn_nil_alias(),*c=hey_fn_nil_call();
    if(!a||!b||!c||a==b||a==c||b==c||a->kind!=JYT_NIL||b->kind!=JYT_NIL||c->kind!=JYT_NIL)abort();
    jyt_llvm_release_value_ptr(a);jyt_llvm_release_value_ptr(b);jyt_llvm_release_value_ptr(c);
    for(int flag=0;flag<2;flag++){
      a=hey_fn_nil_body(flags[flag]);if(!a||a->kind!=JYT_NIL)abort();jyt_llvm_release_value_ptr(a);
      a=hey_fn_dynamic(value,flags[flag]);if(!a||(flag?!jyt_value_equal_borrowed(*a,*value):a->kind!=JYT_NIL))abort();jyt_llvm_release_value_ptr(a);
    }
  }
  jyt_llvm_release_value_ptr(flags[0]);jyt_llvm_release_value_ptr(flags[1]);jyt_llvm_release_value_ptr(value);return 0;
}
int main(void){jyt_runtime_init();int status=(int)jyt_runtime_run_entry(exercise);jyt_runtime_shutdown();return status;}
