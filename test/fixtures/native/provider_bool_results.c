#include "provider_bool_runtime.c"
#include <stdio.h>
#include <string.h>
/* A public export with no typed caller publishes its boxed instance: each result is an owned JytValue. */
extern JytValue *hey_fn_BoolConsumer__matches(JytValue *),*hey_fn_BoolConsumer__ordered(JytValue *),*hey_fn_BoolConsumer__label(JytValue *);
static void check(int ok,const char *message){if(!ok){fprintf(stderr,"provider Bool: %s\n",message);exit(91);}}
#ifdef BAD_PROVIDER
/* Deliberately violate the semantic result at the actual native object edge.
 * The machine ABI is still exactly the published owned JytValue pointer ABI. */
JytValue *hey_fn_BoolProvider__matches(JytValue *value){(void)value;return jyt_llvm_int_value(7);}
#endif
/* Takes the owned result: it must be exactly the expected value, of the expected kind. */
static int same(JytValue *result,JytValue expected){int ok=result!=NULL&&result->kind==expected.kind&&jyt_value_equal_borrowed(*result,expected);if(result)jyt_llvm_release_value_ptr(result);jyt_value_release(expected);return ok;}
static void fault(JytValue *value,const char *message){
 JytFrameCleanup *frame=jyt_thread_errors.frames;JytRuntimeRecovery recovery;volatile int returned=0;
 jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
 if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){JytValue *result=hey_fn_BoolConsumer__matches(value);if(result)jyt_llvm_release_value_ptr(result);returned=1;}
 jyt_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned && jyt_thread_errors.count==1,"one checked first failure");
 check(strstr(jyt_runtime_last_error_message(),message)!=NULL,"original failure diagnostic");
 check(jyt_thread_errors.frames==frame,"caller/provider owned frames restored");
 jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
}
int main(void){jyt_runtime_init();
#ifdef BAD_PROVIDER
 JytValue input=jyt_int(7);fault(&input,"expected Bool payload");
#else
 uint64_t limbs[]={1,1};JytValue values[]={jyt_int(7),jyt_int(0),jyt_bool(0),jyt_float(7.0),jyt_string_from_range("seven\0tail",10),jyt_big_make(limbs,2,0),jyt_nil()};
 for(int i=0;i<100;i++){
  JytValue *v=&values[i%7];int expected=jyt_value_equal_borrowed(*v,jyt_int(7));
  check(same(hey_fn_BoolConsumer__matches(v),jyt_bool(expected)),"boxed provider checked Bool result");
  check(same(hey_fn_BoolConsumer__label(v),jyt_string(expected?"matched":"different")),"Bool provider branch condition");
 }
 JytValue seven=jyt_int(7);check(same(hey_fn_BoolConsumer__ordered(&seven),jyt_bool(1)),"once ordered provider calls");
 JytValue secret=jyt_secret_new_builtin(jyt_string("long borrowed secret payload"));fault(&secret,"Secret");jyt_value_release(secret);
 for(int i=0;i<7;i++)jyt_value_release(values[i]);
#endif
 jyt_runtime_shutdown();puts("provider Bool native PASS");return 0;}
