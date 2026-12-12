#include <stdio.h>
#include <stdlib.h>
#include "function_ref_records_runtime.c"
#include "function_ref_records_symbols.h"
extern JytValue *SELECTED_CALLBACK(void), *SELECTED_PICK(void), *SELECTED_ZERO(void), *SELECTED_BAD(void);
extern JytValue *INVOKE_REFERENCE(JytValue*,JytValue*), *INVOKE_PICK(JytValue*), *INVOKE_ORDERED_REFERENCE(JytValue*,JytValue*), *INVOKE_REFERENCE_FAILURE(JytValue*), *CONSTRUCT_LOOP(JytValue*,JytValue*);
static int failed;
static void check(int yes,const char *label){if(!yes){fprintf(stderr,"function reference: %s\n",label);failed=1;}}
static void fault(JytValue *callback,JytValue *value,int direct,int wrong){
 JytFrameCleanup *before=jyt_thread_errors.frames;unsigned long long s=ref_sds_born-ref_sds_dead,b=ref_big_born-ref_big_dead;
 JytRuntimeRecovery recovery;volatile int returned=0;jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
 if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){JytValue *args[]={value};JytValue *r=direct?INVOKE_REFERENCE_FAILURE(value):jyt_llvm_callable_invoke(callback,args,wrong?0:1);if(r)jyt_llvm_release_value_ptr(r);returned=1;}
 jyt_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&jyt_thread_errors.count==1,"one managed first failure");check(strstr(jyt_runtime_last_error_message(),wrong?"expects":"arithmetic: / by zero")!=NULL,"central diagnostic");check(jyt_thread_errors.frames==before,"frames restored");
 jyt_runtime_error_silence_pop();jyt_runtime_clear_error();check(ref_sds_born-ref_sds_dead==s&&ref_big_born-ref_big_dead==b,"backing recovery balance");
}
int main(void){
 jyt_runtime_init();
 JytValue *pick=SELECTED_PICK(),*add=SELECTED_CALLBACK(),*zero=SELECTED_ZERO(),*bad=SELECTED_BAD();
 check(pick&&pick->kind==JYT_CALLABLE&&pick->as.callable_value->entry!=NULL,"compiled callable entry");
 JytValue big=jyt_nil();check(jyt_bigint_parse_decimal("9223372036854775808",19,&big),"BigInt setup");
 JytValue values[]={jyt_nil(),jyt_bool(0),jyt_bool(1),jyt_int(7),big,jyt_float(2.5),jyt_string_from_range("a\0b",3),jyt_string("long payload survives its original and callable"),jyt_secret_new_builtin(jyt_string("long secret value does not get inspected"))};
 for(int round=0;round<20;round++)for(size_t i=0;i<sizeof values/sizeof values[0];i++){
  JytValue *args[]={&values[i]};JytValue *r=jyt_llvm_callable_invoke(pick,args,1);
  if(values[i].kind==JYT_SECRET)check(r&&r->kind==JYT_SECRET,"Secret transported without comparison");else check(r&&jyt_value_equal_borrowed(*r,values[i]),"original payload survives native argv bridge");
  jyt_llvm_release_value_ptr(r);r=INVOKE_PICK(&values[i]);check(r&&r->kind==values[i].kind,"source constructed invocation");jyt_llvm_release_value_ptr(r);
 }
 JytValue a=jyt_int(7),b=jyt_int(9),*args[]={&a,&b};JytValue *r=jyt_llvm_callable_invoke(add,args,2);check(r&&r->kind==JYT_INT&&r->as.int_value==16,"two arguments ordered");jyt_llvm_release_value_ptr(r);
 r=INVOKE_REFERENCE(&values[4],&a);check(r&&r->kind==JYT_BIGINT,"unbounded addition through real callback");jyt_llvm_release_value_ptr(r);
 r=jyt_llvm_callable_invoke(zero,NULL,0);check(r&&r->kind==JYT_ARRAY,"zero argument entry");jyt_llvm_release_value_ptr(r);
 JytValue original=jyt_string("original retired before owned callback result"),alias=jyt_value_clone(original);JytValue *one[]={&original};r=jyt_llvm_callable_invoke(pick,one,1);jyt_value_release(original);check(r&&jyt_value_equal_borrowed(*r,alias),"result outlives input");jyt_llvm_release_value_ptr(r);check(jyt_string_length(&alias)>12,"input alias outlives result");jyt_value_release(alias);
 JytValue bound=jyt_callable_bind(jyt_value_clone(*add),jyt_int(5));JytValue *last[]={&b};r=jyt_llvm_callable_invoke(&bound,last,1);jyt_value_release(bound);check(r&&r->kind==JYT_INT&&r->as.int_value==14,"central bound vector uses whole original arity");jyt_llvm_release_value_ptr(r);
 JytValue callable_alias=jyt_value_clone(*pick);jyt_llvm_release_value_ptr(pick);r=jyt_llvm_callable_invoke(&callable_alias,last,1);jyt_value_release(callable_alias);check(r&&r->kind==JYT_INT&&r->as.int_value==9,"result survives callable retirement");jyt_llvm_release_value_ptr(r);
 JytValue borrowed=hey_compiler_node_borrow_handle_create(jyt_nil(),&values[7]);r=INVOKE_PICK(&borrowed);jyt_value_release(borrowed);check(r&&jyt_value_equal_borrowed(*r,values[7]),"borrowed compiler payload returned owned");jyt_llvm_release_value_ptr(r);
 r=INVOKE_ORDERED_REFERENCE(&a,&b);jyt_llvm_release_value_ptr(r);
 fault(bad,&values[7],0,1);fault(bad,&values[7],0,0);fault(bad,&values[7],1,0);
 JytValue count=jyt_int(1000);r=CONSTRUCT_LOOP(&values[7],&count);check(r&&jyt_value_equal_borrowed(*r,values[7]),"loop callable construction and retirement");jyt_llvm_release_value_ptr(r);
 jyt_llvm_release_value_ptr(add);jyt_llvm_release_value_ptr(zero);jyt_llvm_release_value_ptr(bad);for(size_t i=0;i<sizeof values/sizeof values[0];i++)jyt_value_release(values[i]);
 jyt_runtime_shutdown();check(ref_sds_born==ref_sds_dead&&ref_big_born==ref_big_dead,"all backing credits balanced");
 check(ref_callable_born==ref_callable_dead,"all callable credits balanced");
 printf("function reference %s SDS=%llu/%llu BigInt=%llu/%llu Callable=%llu/%llu\n",failed?"FAIL":"PASS",ref_sds_born,ref_sds_dead,ref_big_born,ref_big_dead,ref_callable_born,ref_callable_dead);return failed?91:0;
}
