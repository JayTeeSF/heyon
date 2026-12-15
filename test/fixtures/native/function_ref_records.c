#include <stdio.h>
#include <stdlib.h>
#include "function_ref_records_runtime.c"
#include "function_ref_records_symbols.h"
extern HeyValue *SELECTED_CALLBACK(void), *SELECTED_PICK(void), *SELECTED_ZERO(void), *SELECTED_BAD(void);
extern HeyValue *INVOKE_REFERENCE(HeyValue*,HeyValue*), *INVOKE_PICK(HeyValue*), *INVOKE_ORDERED_REFERENCE(HeyValue*,HeyValue*), *INVOKE_REFERENCE_FAILURE(HeyValue*), *CONSTRUCT_LOOP(HeyValue*,HeyValue*);
static int failed;
static void check(int yes,const char *label){if(!yes){fprintf(stderr,"function reference: %s\n",label);failed=1;}}
static void fault(HeyValue *callback,HeyValue *value,int direct,int wrong){
 HeyFrameCleanup *before=hey_thread_errors.frames;unsigned long long s=ref_sds_born-ref_sds_dead,b=ref_big_born-ref_big_dead;
 HeyRuntimeRecovery recovery;volatile int returned=0;hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
 if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){HeyValue *args[]={value};HeyValue *r=direct?INVOKE_REFERENCE_FAILURE(value):hey_llvm_callable_invoke(callback,args,wrong?0:1);if(r)hey_llvm_release_value_ptr(r);returned=1;}
 hey_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&hey_thread_errors.count==1,"one managed first failure");check(strstr(hey_runtime_last_error_message(),wrong?"expects":"arithmetic: / by zero")!=NULL,"central diagnostic");check(hey_thread_errors.frames==before,"frames restored");
 hey_runtime_error_silence_pop();hey_runtime_clear_error();check(ref_sds_born-ref_sds_dead==s&&ref_big_born-ref_big_dead==b,"backing recovery balance");
}
int main(void){
 hey_runtime_init();
 HeyValue *pick=SELECTED_PICK(),*add=SELECTED_CALLBACK(),*zero=SELECTED_ZERO(),*bad=SELECTED_BAD();
 check(pick&&pick->kind==HEY_CALLABLE&&pick->as.callable_value->entry!=NULL,"compiled callable entry");
 HeyValue big=hey_nil();check(hey_bigint_parse_decimal("9223372036854775808",19,&big),"BigInt setup");
 HeyValue values[]={hey_nil(),hey_bool(0),hey_bool(1),hey_int(7),big,hey_float(2.5),hey_string_from_range("a\0b",3),hey_string("long payload survives its original and callable"),hey_secret_new_builtin(hey_string("long secret value does not get inspected"))};
 for(int round=0;round<20;round++)for(size_t i=0;i<sizeof values/sizeof values[0];i++){
  HeyValue *args[]={&values[i]};HeyValue *r=hey_llvm_callable_invoke(pick,args,1);
  if(values[i].kind==HEY_SECRET)check(r&&r->kind==HEY_SECRET,"Secret transported without comparison");else check(r&&hey_value_equal_borrowed(*r,values[i]),"original payload survives native argv bridge");
  hey_llvm_release_value_ptr(r);r=INVOKE_PICK(&values[i]);check(r&&r->kind==values[i].kind,"source constructed invocation");hey_llvm_release_value_ptr(r);
 }
 HeyValue a=hey_int(7),b=hey_int(9),*args[]={&a,&b};HeyValue *r=hey_llvm_callable_invoke(add,args,2);check(r&&r->kind==HEY_INT&&r->as.int_value==16,"two arguments ordered");hey_llvm_release_value_ptr(r);
 r=INVOKE_REFERENCE(&values[4],&a);check(r&&r->kind==HEY_BIGINT,"unbounded addition through real callback");hey_llvm_release_value_ptr(r);
 r=hey_llvm_callable_invoke(zero,NULL,0);check(r&&r->kind==HEY_ARRAY,"zero argument entry");hey_llvm_release_value_ptr(r);
 HeyValue original=hey_string("original retired before owned callback result"),alias=hey_value_clone(original);HeyValue *one[]={&original};r=hey_llvm_callable_invoke(pick,one,1);hey_value_release(original);check(r&&hey_value_equal_borrowed(*r,alias),"result outlives input");hey_llvm_release_value_ptr(r);check(hey_string_length(&alias)>12,"input alias outlives result");hey_value_release(alias);
 HeyValue bound=hey_callable_bind(hey_value_clone(*add),hey_int(5));HeyValue *last[]={&b};r=hey_llvm_callable_invoke(&bound,last,1);hey_value_release(bound);check(r&&r->kind==HEY_INT&&r->as.int_value==14,"central bound vector uses whole original arity");hey_llvm_release_value_ptr(r);
 HeyValue callable_alias=hey_value_clone(*pick);hey_llvm_release_value_ptr(pick);r=hey_llvm_callable_invoke(&callable_alias,last,1);hey_value_release(callable_alias);check(r&&r->kind==HEY_INT&&r->as.int_value==9,"result survives callable retirement");hey_llvm_release_value_ptr(r);
 HeyValue borrowed=hey_compiler_node_borrow_handle_create(hey_nil(),&values[7]);r=INVOKE_PICK(&borrowed);hey_value_release(borrowed);check(r&&hey_value_equal_borrowed(*r,values[7]),"borrowed compiler payload returned owned");hey_llvm_release_value_ptr(r);
 r=INVOKE_ORDERED_REFERENCE(&a,&b);hey_llvm_release_value_ptr(r);
 fault(bad,&values[7],0,1);fault(bad,&values[7],0,0);fault(bad,&values[7],1,0);
 HeyValue count=hey_int(1000);r=CONSTRUCT_LOOP(&values[7],&count);check(r&&hey_value_equal_borrowed(*r,values[7]),"loop callable construction and retirement");hey_llvm_release_value_ptr(r);
 hey_llvm_release_value_ptr(add);hey_llvm_release_value_ptr(zero);hey_llvm_release_value_ptr(bad);for(size_t i=0;i<sizeof values/sizeof values[0];i++)hey_value_release(values[i]);
 hey_runtime_shutdown();check(ref_sds_born==ref_sds_dead&&ref_big_born==ref_big_dead,"all backing credits balanced");
 check(ref_callable_born==ref_callable_dead,"all callable credits balanced");
 printf("function reference %s SDS=%llu/%llu BigInt=%llu/%llu Callable=%llu/%llu\n",failed?"FAIL":"PASS",ref_sds_born,ref_sds_dead,ref_big_born,ref_big_dead,ref_callable_born,ref_callable_dead);return failed?91:0;
}
