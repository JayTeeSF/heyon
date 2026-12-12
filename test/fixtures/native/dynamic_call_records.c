#include <stdlib.h>
#include <stdio.h>
static void *invoke_buffers[32];static unsigned invoke_live,invoke_born,invoke_dead;
static void invoke_watch(void *p){for(int i=0;i<32;i++)if(!invoke_buffers[i]){invoke_buffers[i]=p;invoke_live++;invoke_born++;return;}abort();}
static void invoke_free(void *p){for(int i=0;i<32;i++)if(p&&invoke_buffers[i]==p){invoke_buffers[i]=NULL;invoke_live--;invoke_dead++;break;}free(p);}
#define free invoke_free
#include "dynamic_call_records_runtime.c"
#undef free
#include "dynamic_call_records_symbols.h"
extern JytValue *CALL_ZERO(JytValue*),*CALL_ONE(JytValue*,JytValue*),*CALL_TWO(JytValue*,JytValue*,JytValue*),*CALL_TYPED(JytValue*,JytValue*,JytValue*,JytValue*,JytValue*),*CALL_ORDERED(JytValue*,JytValue*,JytValue*),*CALL_OPERAND_FAILURE(JytValue*,JytValue*,JytValue*),*CALL_LOOP(JytValue*,JytValue*);
static int failed,entries,remaining,print_entry;
static void check(int ok,const char *label){if(!ok){fprintf(stderr,"dynamic call: %s\n",label);failed=1;}}
static JytValue *pick(JytValue **argv,long argc){entries++;if(print_entry)puts("E");return argc?jyt_llvm_value_clone_ptr(argv[0]):jyt_llvm_nil_value();}
static JytValue *consume(JytValue **argv,long argc){entries++;check(argc==1,"consuming entry arity");return jyt_llvm_value_clone_ptr(argv[0]);}
static JytValue *consume_fail(JytValue **argv,long argc){(void)argv;entries++;check(argc==1,"failing entry arity");jyt_runtime_error("callable first failure");return jyt_llvm_nil_value();}
static JytValue *typed(JytValue **argv,long argc){entries++;check(argc==4&&argv[0]->kind==JYT_STRING&&jyt_string_length(argv[0])==3&&!memcmp(jyt_str_data(&argv[0]->as.str),"a\0b",3)&&argv[1]->kind==JYT_BIGINT&&argv[2]->kind==JYT_BOOL&&argv[2]->as.bool_value&&argv[3]->kind==JYT_FLOAT&&argv[3]->as.float_value==2.5,"original typed carriers");return jyt_llvm_value_clone_ptr(argv[1]);}
static JytValue *countdown(JytValue **argv,long argc){(void)argv;check(argc==1,"loop entry arity");entries++;return jyt_llvm_bool_value(remaining-->0);}
static void fault(JytValue *callable,JytValue *left,JytValue *right,int mode,const char *message,int expected_entries){
 JytFrameCleanup *frame=jyt_thread_errors.frames;unsigned live=invoke_live;unsigned long long s=invoke_sds_born-invoke_sds_dead,b=invoke_big_born-invoke_big_dead;int before=entries;JytRuntimeRecovery recovery;volatile int returned=0;
 jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){if(mode==1)(void)CALL_OPERAND_FAILURE(callable,left,right);else if(mode==2)(void)CALL_ZERO(callable);else(void)CALL_ONE(callable,left);returned=1;}jyt_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&jyt_thread_errors.count==1,"one first error");check(strstr(jyt_runtime_last_error_message(),message)!=NULL,"central error diagnostic");check(entries-before==expected_entries,"failure evaluation order");check(jyt_thread_errors.frames==frame,"frame restored");jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
 check(invoke_live==live,"callable vector/message cleanup");check(invoke_sds_born-invoke_sds_dead==s,"SDS failure balance");check(invoke_big_born-invoke_big_dead==b,"BigInt failure balance");
}
int main(int argc,char **argv){
 (void)argv;jyt_runtime_init();JytValue big=jyt_nil();check(jyt_bigint_parse_decimal("9223372036854775808",19,&big),"BigInt setup");JytJsonArray *array=jyt_json_array_new();jyt_json_array_append_take(array,jyt_int(7));JytJsonObject *map=jyt_json_object_new();jyt_json_object_set_take(map,"key",jyt_string("long counted returned payload"));
 JytValue values[]={jyt_nil(),jyt_bool(0),jyt_bool(1),jyt_int(7),big,jyt_float(2.5),jyt_string_from_range("a\0b",3),jyt_string("a sufficiently long owned String payload"),jyt_json_array_value_take(array),jyt_json_value_take(map),jyt_secret_new_builtin(jyt_string("a sufficiently long secret owned payload"))};
 JytValue zero=jyt_callable_direct("zero",0,pick),one=jyt_callable_direct("one",1,pick),two=jyt_callable_direct("two",2,pick),four=jyt_callable_direct("four",4,typed),taking=jyt_callable_direct("taking",1,consume),bad=jyt_callable_direct("bad",1,consume_fail),loop=jyt_callable_direct("loop",1,countdown);
 JytValue *result=CALL_ZERO(&zero);check(result&&result->kind==JYT_NIL,"zero arity");jyt_llvm_release_value_ptr(result);
 for(int round=0;round<20;round++)for(size_t i=0;i<sizeof values/sizeof values[0];i++){
  JytValue *value=&values[i];unsigned watched=invoke_born;result=CALL_ONE(&one,value);check(result&&jyt_value_equal_borrowed(*result,*value),"one borrowed argument/owned result");jyt_llvm_release_value_ptr(result);result=CALL_TWO(&two,value,&values[0]);check(result&&jyt_value_equal_borrowed(*result,*value),"two borrowed arguments");jyt_llvm_release_value_ptr(result);check(invoke_born==watched,"ordinary unbound invocation allocated argv");
  result=CALL_ONE(&taking,value);check(result&&jyt_value_equal_borrowed(*result,*value),"effect-owned argument clone/result");jyt_llvm_release_value_ptr(result);
  JytValue bound=jyt_callable_bind(jyt_value_clone(two),jyt_value_clone(*value));result=CALL_ONE(&bound,&values[0]);jyt_value_release(bound);check(result&&jyt_value_equal_borrowed(*result,*value),"bound capture result survives callable retirement");jyt_llvm_release_value_ptr(result);
 }
 result=CALL_TYPED(&four,&values[6],&values[4],&values[2],&values[5]);check(result&&jyt_value_equal_borrowed(*result,values[4]),"typed BigInt result");jyt_llvm_release_value_ptr(result);
 JytValue borrowed=hey_compiler_node_borrow_handle_create(jyt_nil(),&values[9]);result=CALL_ONE(&one,&borrowed);jyt_value_release(borrowed);check(result&&jyt_value_equal_borrowed(*result,values[9]),"borrowed compiler argument result");jyt_llvm_release_value_ptr(result);
 JytValue original=jyt_string("owned result outlives its original input"),alias=jyt_value_clone(original);result=CALL_ONE(&one,&original);jyt_value_release(original);check(result&&jyt_value_equal_borrowed(*result,alias),"input retirement preserves result");jyt_llvm_release_value_ptr(result);check(jyt_string_length(&alias)>12,"result retirement preserves alias");jyt_value_release(alias);
 for(int n=0;n<(argc>1?1:30);n++){fault(&values[3],&values[7],&values[0],0,"non-callable",0);fault(&values[10],&values[7],&values[0],0,"non-callable",0);fault(&two,&values[7],&values[0],0,"expects 2 arguments",0);fault(&bad,&values[7],&values[0],0,"callable first failure",1);JytValue bound_bad=jyt_callable_bind(jyt_value_clone(bad),jyt_value_clone(values[7]));fault(&bound_bad,&values[0],&values[0],2,"callable first failure",1);jyt_value_release(bound_bad);}
 print_entry=1;result=CALL_ORDERED(&two,&values[6],&values[4]);jyt_llvm_release_value_ptr(result);print_entry=0;fault(&two,&values[7],&values[0],1,"arithmetic: / by zero",0);
 remaining=50000;int before=entries;unsigned watched=invoke_born;result=CALL_LOOP(&loop,&values[7]);check(entries-before==50001&&jyt_value_equal_borrowed(*result,values[7]),"loop condition calls once with stable vector storage");check(invoke_born==watched,"loop allocated invocation vectors");jyt_llvm_release_value_ptr(result);
 JytValue callables[]={zero,one,two,four,taking,bad,loop};for(size_t i=0;i<sizeof callables/sizeof callables[0];i++)jyt_value_release(callables[i]);for(size_t i=0;i<sizeof values/sizeof values[0];i++)jyt_value_release(values[i]);jyt_runtime_shutdown();check(invoke_live==0&&invoke_born==invoke_dead,"all invocation buffers balanced");check(invoke_sds_born==invoke_sds_dead,"all String backings balanced");check(invoke_big_born==invoke_big_dead,"all BigInts balanced");printf("dynamic call %s SDS=%llu/%llu BigInt=%llu/%llu buffers=%u/%u live=%u\n",failed?"FAIL":"PASS",invoke_sds_born,invoke_sds_dead,invoke_big_born,invoke_big_dead,invoke_born,invoke_dead,invoke_live);return failed?91:0;
}
