#include "dynamic_float_runtime.c"
#include "dynamic_float_symbols.h"
#define DECLARE(OP) extern HeyValue *CALL_##OP##_LEFT(HeyValue *, HeyValue *), *CALL_##OP##_RIGHT(HeyValue *, HeyValue *)
DECLARE(ADD); DECLARE(SUBTRACT); DECLARE(MULTIPLY); DECLARE(DIVIDE); DECLARE(MODULO);
extern HeyValue *CALL_EFFECT(HeyValue *, HeyValue *);
extern HeyValue *CALL_EFFECT_REVERSE(HeyValue *, HeyValue *), *CALL_FIRST_FAILURE(HeyValue *);
typedef HeyValue *(*Compiled)(HeyValue *, HeyValue *);
typedef HeyValue (*Semantic)(HeyValue, HeyValue);
static Compiled compiled[5][2] = {{CALL_ADD_LEFT,CALL_ADD_RIGHT},{CALL_SUBTRACT_LEFT,CALL_SUBTRACT_RIGHT},{CALL_MULTIPLY_LEFT,CALL_MULTIPLY_RIGHT},{CALL_DIVIDE_LEFT,CALL_DIVIDE_RIGHT},{CALL_MODULO_LEFT,CALL_MODULO_RIGHT}};
static Semantic semantic[5] = {hey_add,hey_sub,hey_mul,hey_div_op,hey_mod};
static int failed;
static unsigned checks, recoveries;
static void expect(int ok,const char *label) { if(!ok) { fprintf(stderr,"mixed Float: %s\n",label); failed=1; } }
/* The existing semantic owner is the oracle for dynamic tags. Explicit numeric
 * and text goldens below also prevent common producer/runtime errors passing. */
static void compare(int operation,int reverse,HeyValue *value,HeyValue *number) {
  HeyFrameCleanup *before=hey_thread_errors.frames;
  unsigned long long live=dynamic_backings_created-dynamic_backings_retired;
  size_t refs=value->kind==HEY_STRING&&hey_str_class(&value->as.str)==HEY_STR_OWNED?hey_sds_refs(hey_str_data(&value->as.str)):0;
  HeyValue expected=hey_nil(); char message[1024]={0}; volatile int oracle_ok=0, actual_ok=0;
  HeyRuntimeRecovery recovery;
  hey_runtime_error_silence_push(); hey_runtime_recovery_push(&recovery);
  if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0) {
    HeyValue a=hey_value_clone(reverse?*number:*value),b=hey_value_clone(reverse?*value:*number);
    expected=semantic[operation](a,b);oracle_ok=1;
  }
  hey_runtime_recovery_pop(&recovery,oracle_ok?0:1);
  if(!oracle_ok) { expect(hey_thread_errors.count==1,"semantic diagnostic count");snprintf(message,sizeof message,"%s",hey_runtime_last_error_message()); }
  hey_runtime_clear_error();hey_runtime_recovery_push(&recovery);
  if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0) {
    HeyValue *actual=compiled[operation][reverse](value,number);
    expect(oracle_ok,"compiled call unexpectedly returned");
    if(oracle_ok) { expect(actual&&actual->kind==expected.kind&&hey_value_equal_borrowed(*actual,expected),"compiled result differs from central semantics"); if(operation>0&&operation<4)expect(actual&&actual->kind==HEY_FLOAT,"numeric-only result lost Float"); }
    hey_llvm_release_value_ptr(actual);actual_ok=1;
  }
  hey_runtime_recovery_pop(&recovery,actual_ok?0:1);
  if(!actual_ok) { expect(!oracle_ok&&hey_thread_errors.count==1,"compiled failure contract differs");expect(strcmp(message,hey_runtime_last_error_message())==0,"first failure diagnostic differs");recoveries++; }
  if(oracle_ok)hey_value_release(expected);
  expect(hey_thread_errors.frames==before,"failure left owner frame");
  expect(dynamic_backings_created-dynamic_backings_retired==live,"success/failure leaked BigInt backing");
  if(refs)expect(hey_sds_refs(hey_str_data(&value->as.str))==refs,"borrowed String credit changed");
  hey_runtime_clear_error();hey_runtime_error_silence_pop();checks++;
}
static void number(HeyValue *result,double wanted) { expect(result&&result->kind==HEY_FLOAT&&memcmp(&result->as.float_value,&wanted,sizeof wanted)==0,"explicit Float result bits");hey_llvm_release_value_ptr(result); }
static void text(HeyValue *result,const char *wanted) { expect(result&&result->kind==HEY_STRING&&hey_string_value_length(result)==strlen(wanted)&&memcmp(hey_string_value_data(result),wanted,strlen(wanted))==0,"explicit text addition result");hey_llvm_release_value_ptr(result); }
static void required_fault(Compiled call,HeyValue *value,HeyValue *number,const char *message) {
  HeyFrameCleanup *before=hey_thread_errors.frames;unsigned long long live=dynamic_backings_created-dynamic_backings_retired;
  HeyRuntimeRecovery recovery;volatile int continued=0;hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
  if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){HeyValue *r=call(value,number);hey_llvm_release_value_ptr(r);continued=1;}
  hey_runtime_recovery_pop(&recovery,continued?0:1);expect(!continued&&hey_thread_errors.count==1,"required numeric error became a value");expect(strstr(hey_runtime_last_error_message(),message)!=NULL,"required numeric first diagnostic");expect(hey_thread_errors.frames==before&&dynamic_backings_created-dynamic_backings_retired==live,"required numeric failure owner cleanup");hey_runtime_clear_error();hey_runtime_error_silence_pop();
}
static void effect_fault(HeyValue *value,HeyValue *number,int first) {
  HeyFrameCleanup *before=hey_thread_errors.frames;HeyRuntimeRecovery recovery;volatile int continued=0;
  hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
  if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){HeyValue *r=first?CALL_FIRST_FAILURE(number):CALL_EFFECT(value,number);hey_llvm_release_value_ptr(r);continued=1;}
  hey_runtime_recovery_pop(&recovery,continued?0:1);expect(!continued&&hey_thread_errors.count==1,"effect failure continued");expect(strstr(hey_runtime_last_error_message(),first?"arithmetic: / by zero":"`*` expects two numbers")!=NULL,"effect first diagnostic");expect(hey_thread_errors.frames==before,"effect failure frame");hey_runtime_clear_error();hey_runtime_error_silence_pop();
}
int main(void) {
  hey_runtime_init();HeyValue big=hey_nil(),huge=hey_nil();char digits[401];memset(digits,'9',400);digits[400]=0;
  expect(hey_bigint_parse_decimal("9223372036854775809",19,&big),"big Int setup");expect(hey_bigint_parse_decimal(digits,400,&huge),"huge Int setup");
  HeyValue values[]={hey_int(0),hey_int(3),big,huge,hey_float(1.5),hey_float(-0.0),hey_bool(0),hey_nil(),hey_string("x"),hey_string("long original string retained across numeric failure"),hey_secret_new_builtin(hey_string("secret"))};
  HeyValue floats[]={hey_float(2.0),hey_float(0.0),hey_float(1.0e308)};
  for(int round=0;round<3;round++)for(size_t i=0;i<sizeof values/sizeof values[0];i++)for(size_t j=0;j<sizeof floats/sizeof floats[0];j++)for(int op=0;op<5;op++)for(int reverse=0;reverse<2;reverse++)compare(op,reverse,&values[i],&floats[j]);
  number(CALL_MULTIPLY_LEFT(&values[4],&floats[0]),3.0);number(CALL_DIVIDE_RIGHT(&values[4],&floats[0]),2.0/1.5);number(CALL_SUBTRACT_RIGHT(&values[4],&floats[0]),0.5);number(CALL_MULTIPLY_LEFT(&values[2],&floats[0]),18446744073709551616.0);
  text(CALL_ADD_LEFT(&values[8],&floats[0]),"x2.0");text(CALL_ADD_RIGHT(&values[8],&floats[0]),"2.0x");text(CALL_ADD_LEFT(&values[6],&floats[0]),"false2.0");text(CALL_ADD_LEFT(&values[10],&floats[0]),"[secret]2.0");
  required_fault(CALL_MULTIPLY_LEFT,&values[3],&floats[0],"Int is too large to convert to Float");
  required_fault(CALL_MULTIPLY_LEFT,&values[2],&floats[2],"a Float operation produced infinity or NaN");
  required_fault(CALL_DIVIDE_LEFT,&values[1],&floats[1],"arithmetic: / by zero");
  number(CALL_MODULO_RIGHT(&values[4],&floats[0]),0.5);
  required_fault(CALL_MODULO_RIGHT,&values[8],&floats[0],"`%` expects two numbers");
  number(CALL_EFFECT(&values[4],&floats[0]),3.0);
  number(CALL_EFFECT_REVERSE(&values[4],&floats[0]),3.0);effect_fault(&values[7],&floats[0],0);effect_fault(&values[7],&floats[0],1);
  HeyValue borrow=hey_compiler_node_borrow_handle_create(hey_nil(),&values[2]);compare(2,0,&borrow,&floats[0]);expect(hey_compiler_node_borrow_handle_value(&borrow)==&values[2],"borrow handle consumed");hey_value_release(borrow);
  for(size_t i=0;i<sizeof values/sizeof values[0];i++)hey_value_release(values[i]);
  hey_runtime_shutdown();expect(dynamic_backings_created>0&&dynamic_backings_created==dynamic_backings_retired,"final BigInt backing imbalance");
  printf("mixed Float %s checks=%u recoveries=%u backings=%llu retired=%llu live=%llu\n",failed?"FAIL":"PASS",checks,recoveries,dynamic_backings_created,dynamic_backings_retired,dynamic_backings_created-dynamic_backings_retired);return failed?91:0;
}
