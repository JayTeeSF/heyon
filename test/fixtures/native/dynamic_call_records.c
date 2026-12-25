#include <stdlib.h>
#include <stdio.h>
static void *invoke_buffers[32];static unsigned invoke_live,invoke_born,invoke_dead;
static void invoke_watch(void *p){for(int i=0;i<32;i++)if(!invoke_buffers[i]){invoke_buffers[i]=p;invoke_live++;invoke_born++;return;}abort();}
static void invoke_free(void *p){for(int i=0;i<32;i++)if(p&&invoke_buffers[i]==p){invoke_buffers[i]=NULL;invoke_live--;invoke_dead++;break;}free(p);}
#define free invoke_free
#include "dynamic_call_records_runtime.c"
#undef free
#include "dynamic_call_records_symbols.h"
extern HeyValue *CALL_ZERO(HeyValue*),*CALL_ONE(HeyValue*,HeyValue*),*CALL_TWO(HeyValue*,HeyValue*,HeyValue*),*CALL_TYPED(HeyValue*,HeyValue*,HeyValue*,HeyValue*,HeyValue*),*CALL_ORDERED(HeyValue*,HeyValue*,HeyValue*),*CALL_OPERAND_FAILURE(HeyValue*,HeyValue*,HeyValue*),*CALL_LOOP(HeyValue*,HeyValue*);
static int failed,entries,remaining,print_entry;
static void check(int ok,const char *label){if(!ok){fprintf(stderr,"dynamic call: %s\n",label);failed=1;}}
static HeyValue *pick(HeyValue **argv,long argc){entries++;if(print_entry)puts("E");return argc?hey_llvm_value_clone_ptr(argv[0]):hey_llvm_nil_value();}
static HeyValue *consume(HeyValue **argv,long argc){entries++;check(argc==1,"consuming entry arity");return hey_llvm_value_clone_ptr(argv[0]);}
static HeyValue *consume_fail(HeyValue **argv,long argc){(void)argv;entries++;check(argc==1,"failing entry arity");hey_runtime_error("callable first failure");return hey_llvm_nil_value();}
static HeyValue *typed(HeyValue **argv,long argc){entries++;check(argc==4&&argv[0]->kind==HEY_STRING&&hey_string_length(argv[0])==3&&!memcmp(hey_str_data(&argv[0]->as.str),"a\0b",3)&&argv[1]->kind==HEY_BIGINT&&argv[2]->kind==HEY_BOOL&&argv[2]->as.bool_value&&argv[3]->kind==HEY_FLOAT&&argv[3]->as.float_value==2.5,"original typed carriers");return hey_llvm_value_clone_ptr(argv[1]);}
static HeyValue *countdown(HeyValue **argv,long argc){(void)argv;check(argc==1,"loop entry arity");entries++;return hey_llvm_bool_value(remaining-->0);}
static void fault(HeyValue *callable,HeyValue *left,HeyValue *right,int mode,const char *message,int expected_entries){
 HeyFrameCleanup *frame=hey_thread_errors.frames;unsigned live=invoke_live;unsigned long long s=invoke_sds_born-invoke_sds_dead,b=invoke_big_born-invoke_big_dead;int before=entries;HeyRuntimeRecovery recovery;volatile int returned=0;
 hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){if(mode==1)(void)CALL_OPERAND_FAILURE(callable,left,right);else if(mode==2)(void)CALL_ZERO(callable);else(void)CALL_ONE(callable,left);returned=1;}hey_runtime_recovery_pop(&recovery,returned?0:1);
 check(!returned&&hey_thread_errors.count==1,"one first error");check(strstr(hey_runtime_last_error_message(),message)!=NULL,"central error diagnostic");check(entries-before==expected_entries,"failure evaluation order");check(hey_thread_errors.frames==frame,"frame restored");hey_runtime_error_silence_pop();hey_runtime_clear_error();
 check(invoke_live==live,"callable vector/message cleanup");check(invoke_sds_born-invoke_sds_dead==s,"SDS failure balance");check(invoke_big_born-invoke_big_dead==b,"BigInt failure balance");
}
int main(int argc,char **argv){
 (void)argv;hey_runtime_init();HeyValue big=hey_nil();check(hey_bigint_parse_decimal("9223372036854775808",19,&big),"BigInt setup");HeyJsonArray *array=hey_json_array_new();hey_json_array_append_take(array,hey_int(7));HeyJsonObject *map=hey_json_object_new();hey_json_object_set_take(map,"key",hey_string("long counted returned payload"));
 HeyValue values[]={hey_nil(),hey_bool(0),hey_bool(1),hey_int(7),big,hey_float(2.5),hey_string_from_range("a\0b",3),hey_string("a sufficiently long owned String payload"),hey_json_array_value_take(array),hey_json_value_take(map),hey_secret_new_builtin(hey_string("a sufficiently long secret owned payload"))};
 HeyValue zero=hey_callable_direct("zero",0,pick),one=hey_callable_direct("one",1,pick),two=hey_callable_direct("two",2,pick),four=hey_callable_direct("four",4,typed),taking=hey_callable_direct("taking",1,consume),bad=hey_callable_direct("bad",1,consume_fail),loop=hey_callable_direct("loop",1,countdown);
 HeyValue *result=CALL_ZERO(&zero);check(result&&result->kind==HEY_NIL,"zero arity");hey_llvm_release_value_ptr(result);
 for(int round=0;round<20;round++)for(size_t i=0;i<sizeof values/sizeof values[0];i++){
  HeyValue *value=&values[i];unsigned watched=invoke_born;result=CALL_ONE(&one,value);check(result&&hey_value_equal_borrowed(*result,*value),"one borrowed argument/owned result");hey_llvm_release_value_ptr(result);result=CALL_TWO(&two,value,&values[0]);check(result&&hey_value_equal_borrowed(*result,*value),"two borrowed arguments");hey_llvm_release_value_ptr(result);check(invoke_born==watched,"ordinary unbound invocation allocated argv");
  result=CALL_ONE(&taking,value);check(result&&hey_value_equal_borrowed(*result,*value),"effect-owned argument clone/result");hey_llvm_release_value_ptr(result);
  HeyValue bound=hey_callable_bind(hey_value_clone(two),hey_value_clone(*value));result=CALL_ONE(&bound,&values[0]);hey_value_release(bound);check(result&&hey_value_equal_borrowed(*result,*value),"bound capture result survives callable retirement");hey_llvm_release_value_ptr(result);
 }
 result=CALL_TYPED(&four,&values[6],&values[4],&values[2],&values[5]);check(result&&hey_value_equal_borrowed(*result,values[4]),"typed BigInt result");hey_llvm_release_value_ptr(result);
 HeyValue borrowed=hey_compiler_node_borrow_handle_create(hey_nil(),&values[9]);result=CALL_ONE(&one,&borrowed);hey_value_release(borrowed);check(result&&hey_value_equal_borrowed(*result,values[9]),"borrowed compiler argument result");hey_llvm_release_value_ptr(result);
 HeyValue original=hey_string("owned result outlives its original input"),alias=hey_value_clone(original);result=CALL_ONE(&one,&original);hey_value_release(original);check(result&&hey_value_equal_borrowed(*result,alias),"input retirement preserves result");hey_llvm_release_value_ptr(result);check(hey_string_length(&alias)>12,"result retirement preserves alias");hey_value_release(alias);
 for(int n=0;n<(argc>1?1:30);n++){fault(&values[3],&values[7],&values[0],0,"non-callable",0);fault(&values[10],&values[7],&values[0],0,"non-callable",0);fault(&two,&values[7],&values[0],0,"expects 2 arguments",0);fault(&bad,&values[7],&values[0],0,"callable first failure",1);HeyValue bound_bad=hey_callable_bind(hey_value_clone(bad),hey_value_clone(values[7]));fault(&bound_bad,&values[0],&values[0],2,"callable first failure",1);hey_value_release(bound_bad);}
 print_entry=1;result=CALL_ORDERED(&two,&values[6],&values[4]);hey_llvm_release_value_ptr(result);print_entry=0;fault(&two,&values[7],&values[0],1,"arithmetic: / by zero",0);
 remaining=50000;int before=entries;unsigned watched=invoke_born;result=CALL_LOOP(&loop,&values[7]);check(entries-before==50001&&hey_value_equal_borrowed(*result,values[7]),"loop condition calls once with stable vector storage");check(invoke_born==watched,"loop allocated invocation vectors");hey_llvm_release_value_ptr(result);
 HeyValue callables[]={zero,one,two,four,taking,bad,loop};for(size_t i=0;i<sizeof callables/sizeof callables[0];i++)hey_value_release(callables[i]);for(size_t i=0;i<sizeof values/sizeof values[0];i++)hey_value_release(values[i]);hey_runtime_shutdown();check(invoke_live==0&&invoke_born==invoke_dead,"all invocation buffers balanced");check(invoke_sds_born==invoke_sds_dead,"all String backings balanced");check(invoke_big_born==invoke_big_dead,"all BigInts balanced");printf("dynamic call %s SDS=%llu/%llu BigInt=%llu/%llu buffers=%u/%u live=%u\n",failed?"FAIL":"PASS",invoke_sds_born,invoke_sds_dead,invoke_big_born,invoke_big_dead,invoke_born,invoke_dead,invoke_live);return failed?91:0;
}
