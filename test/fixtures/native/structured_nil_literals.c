#include "../../../runtime/hey_runtime_bundle.c"
extern HeyValue *hey_fn_nil_only(void),*hey_fn_nil_alias(void),*hey_fn_nil_call(void);
/* The fixture writes no types, so every parameter is a borrowed boxed Value: the flag is a boxed Bool the caller owns. */
extern HeyValue *hey_fn_nil_body(HeyValue*),*hey_fn_dynamic(HeyValue*,HeyValue*);
static int64_t exercise(void){
  HeyValue *value=hey_llvm_box_value(hey_string("caller owns a long counted\0String"));
  HeyValue *flags[2]={hey_llvm_bool_value(0),hey_llvm_bool_value(1)};
  for(int n=0;n<500;n++){
    HeyValue *a=hey_fn_nil_only(),*b=hey_fn_nil_alias(),*c=hey_fn_nil_call();
    if(!a||!b||!c||a==b||a==c||b==c||a->kind!=HEY_NIL||b->kind!=HEY_NIL||c->kind!=HEY_NIL)abort();
    hey_llvm_release_value_ptr(a);hey_llvm_release_value_ptr(b);hey_llvm_release_value_ptr(c);
    for(int flag=0;flag<2;flag++){
      a=hey_fn_nil_body(flags[flag]);if(!a||a->kind!=HEY_NIL)abort();hey_llvm_release_value_ptr(a);
      a=hey_fn_dynamic(value,flags[flag]);if(!a||(flag?!hey_value_equal_borrowed(*a,*value):a->kind!=HEY_NIL))abort();hey_llvm_release_value_ptr(a);
    }
  }
  hey_llvm_release_value_ptr(flags[0]);hey_llvm_release_value_ptr(flags[1]);hey_llvm_release_value_ptr(value);return 0;
}
int main(void){hey_runtime_init();int status=(int)hey_runtime_run_entry(exercise);hey_runtime_shutdown();return status;}
