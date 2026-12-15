#include "provider_bool_runtime.c"
#include <stdio.h>
#include <string.h>
/* A public export with no typed caller publishes its boxed instance: each result is an owned HeyValue. */
extern HeyValue *hey_fn_BoolConsumer__matches(HeyValue *),*hey_fn_BoolConsumer__ordered(HeyValue *),*hey_fn_BoolConsumer__label(HeyValue *);
static void check(int ok,const char *message){if(!ok){fprintf(stderr,"provider Bool: %s\n",message);exit(91);}}
#ifdef BAD_PROVIDER
/* Deliberately violate the semantic result at the actual native object edge.
 * The machine ABI is still exactly the published owned HeyValue pointer ABI. */
HeyValue *hey_fn_BoolProvider__matches(HeyValue *value){(void)value;return hey_llvm_int_value(7);}
#endif
/* Takes the owned result: it must be exactly the expected value, of the expected kind. */
static int same(HeyValue *result,HeyValue expected){int ok=result!=NULL&&result->kind==expected.kind&&hey_value_equal_borrowed(*result,expected);if(result)hey_llvm_release_value_ptr(result);hey_value_release(expected);return ok;}
static void fault(HeyValue *value,const char *message){
 HeyFrameCleanup *frame=hey_thread_errors.frames;HeyRuntimeRecovery recovery;volatile int returned=0;
 hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
 if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){HeyValue *result=hey_fn_BoolConsumer__matches(value);if(result)hey_llvm_release_value_ptr(result);returned=1;}
 hey_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned && hey_thread_errors.count==1,"one checked first failure");
 check(strstr(hey_runtime_last_error_message(),message)!=NULL,"original failure diagnostic");
 check(hey_thread_errors.frames==frame,"caller/provider owned frames restored");
 hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
int main(void){hey_runtime_init();
#ifdef BAD_PROVIDER
 HeyValue input=hey_int(7);fault(&input,"expected Bool payload");
#else
 uint64_t limbs[]={1,1};HeyValue values[]={hey_int(7),hey_int(0),hey_bool(0),hey_float(7.0),hey_string_from_range("seven\0tail",10),hey_big_make(limbs,2,0),hey_nil()};
 for(int i=0;i<100;i++){
  HeyValue *v=&values[i%7];int expected=hey_value_equal_borrowed(*v,hey_int(7));
  check(same(hey_fn_BoolConsumer__matches(v),hey_bool(expected)),"boxed provider checked Bool result");
  check(same(hey_fn_BoolConsumer__label(v),hey_string(expected?"matched":"different")),"Bool provider branch condition");
 }
 HeyValue seven=hey_int(7);check(same(hey_fn_BoolConsumer__ordered(&seven),hey_bool(1)),"once ordered provider calls");
 HeyValue secret=hey_secret_new_builtin(hey_string("long borrowed secret payload"));fault(&secret,"Secret");hey_value_release(secret);
 for(int i=0;i<7;i++)hey_value_release(values[i]);
#endif
 hey_runtime_shutdown();puts("provider Bool native PASS");return 0;}
