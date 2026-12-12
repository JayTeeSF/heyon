#include "../../../runtime/jyt_runtime_bundle.c"
#ifdef JYT_RUNTIME_NO_OPENSSL
#error "Explicit host OpenSSL headers required"
#endif
#include "boxed_arithmetic_symbols.h"
extern JytValue *CALL_MULTIPLY(JytValue *);
extern JytValue *CALL_ADD(JytValue *,JytValue *);
extern JytValue *CALL_SUBTRACT(JytValue *,JytValue *);
extern JytValue *CALL_TWO_MULTIPLY(JytValue *,JytValue *);
extern JytValue *CALL_DIVIDE(JytValue *,JytValue *);
extern JytValue *CALL_MODULO(JytValue *,JytValue *);
extern JytValue *CALL_BOOLEAN_OPERAND(JytValue *);
extern JytValue *CALL_STRING_OPERAND(JytValue *);
extern JytValue *CALL_HELD_FAILURE(JytValue *,JytValue *);
extern JytValue *CALL_HELD_ZERO(JytValue *,JytValue *);
extern JytValue *CALL_ORDER(JytValue *,JytValue *);
extern JytValue *CALL_PROVEN(void);
static int failed;
static JytValue *boolean_operand(JytValue *left,JytValue *ignored) {(void)ignored;return CALL_BOOLEAN_OPERAND(left);}
static JytValue *string_operand(JytValue *left,JytValue *ignored) {(void)ignored;return CALL_STRING_OPERAND(left);}
static void expect(int ok,const char *message) {if(!ok){fprintf(stderr,"boxed arithmetic: %s\n",message);failed=1;}}
static void small(JytValue *result,int64_t value) {
  int exact = result && result->kind==JYT_INT && result->as.int_value==value;
  if (value < LONG_MIN || value > LONG_MAX) {
    uint64_t magnitude=value<0?UINT64_C(0)-(uint64_t)value:(uint64_t)value;
    exact=result&&result->kind==JYT_BIGINT&&result->as.bigint_value->size==1&&
      result->as.bigint_value->limbs[0]==magnitude&&
      (result->as.bigint_value->negative!=0)==(value<0);
  }
  if(!exact&&result&&result->kind==JYT_INT)
    fprintf(stderr,"boxed arithmetic expected=%lld actual=%lld\n",(long long)value,(long long)result->as.int_value);
  expect(exact,"small exact answer differs");
  jyt_llvm_release_value_ptr(result);
}
static void wide(JytValue *result,uint64_t lo,uint64_t hi) {
  expect(result&&result->kind==JYT_BIGINT,"wide answer is not promoted");
  if(result&&result->kind==JYT_BIGINT) {
    JytBigInt *b=result->as.bigint_value;
    expect(!b->negative&&b->size==(hi?2:1)&&b->limbs[0]==lo&&(!hi||b->limbs[1]==hi),"wide exact magnitude differs");
  }
  jyt_llvm_release_value_ptr(result);
}
static void fault(JytValue *(*call)(JytValue *,JytValue *),JytValue *left,JytValue *right,int observes_string,const char *reason) {
  size_t refs=observes_string?jyt_sds_refs(jyt_str_data(&left->as.str)):0;
  JytFrameCleanup *before=jyt_thread_errors.frames;
  volatile int continued=0;JytRuntimeRecovery recovery;
  jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
  if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0) {JytValue *r=call(left,right);continued=1;jyt_llvm_release_value_ptr(r);}
  jyt_runtime_recovery_pop(&recovery,continued?0:1);
  expect(!continued&&jyt_thread_errors.count==1&&jyt_runtime_last_failure_kind()==JYT_FAILURE_ARITHMETIC,"first arithmetic failure/continuation differs");
  expect(jyt_thread_errors.frames==before,"compiled owner frame remains active");
  expect(strstr(jyt_runtime_last_error_message(),reason)!=NULL,"first reason changed");
  if(observes_string)expect(jyt_sds_refs(jyt_str_data(&left->as.str))==refs,"borrowed String credit changed on failure");
  jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
}
int main(void) {
  jyt_runtime_init();
  JytValue *a=jyt_llvm_int_value(21),*b=jyt_llvm_int_value(2),*zero=jyt_llvm_int_value(0);
  small(CALL_MULTIPLY(a),42);small(CALL_ADD(a,b),23);small(CALL_SUBTRACT(a,b),19);
  small(CALL_TWO_MULTIPLY(a,b),42);small(CALL_DIVIDE(a,b),10);small(CALL_MODULO(a,b),1);
  small(CALL_ORDER(a,b),42);small(CALL_PROVEN(),42);
  JytValue *exact=jyt_llvm_int_value(INT64_C(9007199254740993));small(CALL_MULTIPLY(exact),INT64_C(18014398509481986));
  JytValue *max=jyt_llvm_int_value(INT64_MAX);wide(CALL_MULTIPLY(max),UINT64_C(18446744073709551614),0);
  JytValue *min=jyt_llvm_int_value(INT64_MIN),*negative=jyt_llvm_int_value(-1);
  wide(CALL_DIVIDE(min,negative),UINT64_C(9223372036854775808),0);small(CALL_MODULO(min,negative),0);
  uint64_t limbs[]={0,1};JytValue *big=jyt_llvm_box_value(jyt_big_make(limbs,2,0));
  wide(CALL_TWO_MULTIPLY(big,b),0,2);wide(CALL_DIVIDE(big,b),UINT64_C(9223372036854775808),0);small(CALL_MODULO(big,b),0);
  JytValue *floating=jyt_llvm_box_value(jyt_float(1.5));JytValue *float_result=CALL_TWO_MULTIPLY(floating,b);
  expect(float_result->kind==JYT_FLOAT&&float_result->as.float_value==3.0,"Value Float dispatch truncated");jyt_llvm_release_value_ptr(float_result);
  const char bytes[]="long\0counted String";size_t n=sizeof bytes-1;
  JytValue *text=jyt_llvm_box_value(jyt_string_from_range(bytes,n));size_t refs=jyt_sds_refs(jyt_str_data(&text->as.str));
  JytValue *repeated=CALL_MULTIPLY(text);
  expect(repeated->kind==JYT_STRING&&jyt_string_value_length(repeated)==2*n&&!memcmp(jyt_string_value_data(repeated),bytes,n)&&!memcmp(jyt_string_value_data(repeated)+n,bytes,n),"dynamic String repeat lost counted bytes");jyt_llvm_release_value_ptr(repeated);
  JytValue *joined=CALL_ADD(text,text);expect(joined->kind==JYT_STRING&&jyt_string_value_length(joined)==2*n&&!memcmp(jyt_string_value_data(joined),bytes,n),"aliased borrowed add differs");jyt_llvm_release_value_ptr(joined);
  expect(jyt_sds_refs(jyt_str_data(&text->as.str))==refs,"normal borrowed String credit changed");
  fault(CALL_HELD_FAILURE,text,floating,1,"expects two numbers");fault(CALL_HELD_ZERO,max,zero,0,"/ by zero");fault(CALL_MODULO,big,zero,0,"% by zero");
  fault(boolean_operand,text,zero,1,"integer count");fault(string_operand,text,zero,1,"integer count");
  JytValue *all[]={a,b,zero,exact,max,min,negative,big,floating,text};
  for(size_t i=0;i<sizeof all/sizeof *all;i++)jyt_llvm_release_value_ptr(all[i]);
  jyt_runtime_shutdown();puts(failed?"boxed arithmetic native FAIL":"boxed arithmetic native PASS");return failed?91:0;
}
