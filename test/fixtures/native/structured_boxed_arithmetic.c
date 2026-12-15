#include "../../../runtime/hey_runtime_bundle.c"
#ifdef HEY_RUNTIME_NO_OPENSSL
#error "Explicit host OpenSSL headers required"
#endif
#include "boxed_arithmetic_symbols.h"
extern HeyValue *CALL_MULTIPLY(HeyValue *);
extern HeyValue *CALL_ADD(HeyValue *,HeyValue *);
extern HeyValue *CALL_SUBTRACT(HeyValue *,HeyValue *);
extern HeyValue *CALL_TWO_MULTIPLY(HeyValue *,HeyValue *);
extern HeyValue *CALL_DIVIDE(HeyValue *,HeyValue *);
extern HeyValue *CALL_MODULO(HeyValue *,HeyValue *);
extern HeyValue *CALL_BOOLEAN_OPERAND(HeyValue *);
extern HeyValue *CALL_STRING_OPERAND(HeyValue *);
extern HeyValue *CALL_HELD_FAILURE(HeyValue *,HeyValue *);
extern HeyValue *CALL_HELD_ZERO(HeyValue *,HeyValue *);
extern HeyValue *CALL_ORDER(HeyValue *,HeyValue *);
extern HeyValue *CALL_PROVEN(void);
static int failed;
static HeyValue *boolean_operand(HeyValue *left,HeyValue *ignored) {(void)ignored;return CALL_BOOLEAN_OPERAND(left);}
static HeyValue *string_operand(HeyValue *left,HeyValue *ignored) {(void)ignored;return CALL_STRING_OPERAND(left);}
static void expect(int ok,const char *message) {if(!ok){fprintf(stderr,"boxed arithmetic: %s\n",message);failed=1;}}
static void small(HeyValue *result,int64_t value) {
  int exact = result && result->kind==HEY_INT && result->as.int_value==value;
  if (value < LONG_MIN || value > LONG_MAX) {
    uint64_t magnitude=value<0?UINT64_C(0)-(uint64_t)value:(uint64_t)value;
    exact=result&&result->kind==HEY_BIGINT&&result->as.bigint_value->size==1&&
      result->as.bigint_value->limbs[0]==magnitude&&
      (result->as.bigint_value->negative!=0)==(value<0);
  }
  if(!exact&&result&&result->kind==HEY_INT)
    fprintf(stderr,"boxed arithmetic expected=%lld actual=%lld\n",(long long)value,(long long)result->as.int_value);
  expect(exact,"small exact answer differs");
  hey_llvm_release_value_ptr(result);
}
static void wide(HeyValue *result,uint64_t lo,uint64_t hi) {
  expect(result&&result->kind==HEY_BIGINT,"wide answer is not promoted");
  if(result&&result->kind==HEY_BIGINT) {
    HeyBigInt *b=result->as.bigint_value;
    expect(!b->negative&&b->size==(hi?2:1)&&b->limbs[0]==lo&&(!hi||b->limbs[1]==hi),"wide exact magnitude differs");
  }
  hey_llvm_release_value_ptr(result);
}
static void fault(HeyValue *(*call)(HeyValue *,HeyValue *),HeyValue *left,HeyValue *right,int observes_string,const char *reason) {
  size_t refs=observes_string?hey_sds_refs(hey_str_data(&left->as.str)):0;
  HeyFrameCleanup *before=hey_thread_errors.frames;
  volatile int continued=0;HeyRuntimeRecovery recovery;
  hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
  if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0) {HeyValue *r=call(left,right);continued=1;hey_llvm_release_value_ptr(r);}
  hey_runtime_recovery_pop(&recovery,continued?0:1);
  expect(!continued&&hey_thread_errors.count==1&&hey_runtime_last_failure_kind()==HEY_FAILURE_ARITHMETIC,"first arithmetic failure/continuation differs");
  expect(hey_thread_errors.frames==before,"compiled owner frame remains active");
  expect(strstr(hey_runtime_last_error_message(),reason)!=NULL,"first reason changed");
  if(observes_string)expect(hey_sds_refs(hey_str_data(&left->as.str))==refs,"borrowed String credit changed on failure");
  hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
int main(void) {
  hey_runtime_init();
  HeyValue *a=hey_llvm_int_value(21),*b=hey_llvm_int_value(2),*zero=hey_llvm_int_value(0);
  small(CALL_MULTIPLY(a),42);small(CALL_ADD(a,b),23);small(CALL_SUBTRACT(a,b),19);
  small(CALL_TWO_MULTIPLY(a,b),42);small(CALL_DIVIDE(a,b),10);small(CALL_MODULO(a,b),1);
  small(CALL_ORDER(a,b),42);small(CALL_PROVEN(),42);
  HeyValue *exact=hey_llvm_int_value(INT64_C(9007199254740993));small(CALL_MULTIPLY(exact),INT64_C(18014398509481986));
  HeyValue *max=hey_llvm_int_value(INT64_MAX);wide(CALL_MULTIPLY(max),UINT64_C(18446744073709551614),0);
  HeyValue *min=hey_llvm_int_value(INT64_MIN),*negative=hey_llvm_int_value(-1);
  wide(CALL_DIVIDE(min,negative),UINT64_C(9223372036854775808),0);small(CALL_MODULO(min,negative),0);
  uint64_t limbs[]={0,1};HeyValue *big=hey_llvm_box_value(hey_big_make(limbs,2,0));
  wide(CALL_TWO_MULTIPLY(big,b),0,2);wide(CALL_DIVIDE(big,b),UINT64_C(9223372036854775808),0);small(CALL_MODULO(big,b),0);
  HeyValue *floating=hey_llvm_box_value(hey_float(1.5));HeyValue *float_result=CALL_TWO_MULTIPLY(floating,b);
  expect(float_result->kind==HEY_FLOAT&&float_result->as.float_value==3.0,"Value Float dispatch truncated");hey_llvm_release_value_ptr(float_result);
  const char bytes[]="long\0counted String";size_t n=sizeof bytes-1;
  HeyValue *text=hey_llvm_box_value(hey_string_from_range(bytes,n));size_t refs=hey_sds_refs(hey_str_data(&text->as.str));
  HeyValue *repeated=CALL_MULTIPLY(text);
  expect(repeated->kind==HEY_STRING&&hey_string_value_length(repeated)==2*n&&!memcmp(hey_string_value_data(repeated),bytes,n)&&!memcmp(hey_string_value_data(repeated)+n,bytes,n),"dynamic String repeat lost counted bytes");hey_llvm_release_value_ptr(repeated);
  HeyValue *joined=CALL_ADD(text,text);expect(joined->kind==HEY_STRING&&hey_string_value_length(joined)==2*n&&!memcmp(hey_string_value_data(joined),bytes,n),"aliased borrowed add differs");hey_llvm_release_value_ptr(joined);
  expect(hey_sds_refs(hey_str_data(&text->as.str))==refs,"normal borrowed String credit changed");
  fault(CALL_HELD_FAILURE,text,floating,1,"expects two numbers");fault(CALL_HELD_ZERO,max,zero,0,"/ by zero");fault(CALL_MODULO,big,zero,0,"% by zero");
  fault(boolean_operand,text,zero,1,"integer count");fault(string_operand,text,zero,1,"integer count");
  HeyValue *all[]={a,b,zero,exact,max,min,negative,big,floating,text};
  for(size_t i=0;i<sizeof all/sizeof *all;i++)hey_llvm_release_value_ptr(all[i]);
  hey_runtime_shutdown();puts(failed?"boxed arithmetic native FAIL":"boxed arithmetic native PASS");return failed?91:0;
}
