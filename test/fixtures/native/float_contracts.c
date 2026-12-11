#include <float.h>
#include "float_contracts_runtime.c"
#include "float_contracts_symbols.h"
extern HeyValue *CALL_IDENTITY(HeyValue *), *CALL_FORWARD(HeyValue *, HeyValue *);
extern HeyValue *CALL_ADD(HeyValue *,HeyValue *), *CALL_SUBTRACT(HeyValue *,HeyValue *), *CALL_MULTIPLY(HeyValue *,HeyValue *), *CALL_DIVIDE(HeyValue *,HeyValue *), *CALL_MODULO(HeyValue *,HeyValue *);
extern HeyValue *CALL_NEGATE(HeyValue *), *CALL_LOOP(HeyValue *,HeyValue *), *CALL_ALIAS(HeyValue *);
extern HeyValue *CALL_CHECKED(HeyValue *), *CALL_OWNED_CHECKED(HeyValue *), *CALL_CHOOSE(HeyValue *,long), *CALL_CONVERT(HeyValue *);
extern long CALL_EQUAL(HeyValue *,HeyValue *), CALL_NOT_EQUAL(HeyValue *,HeyValue *), CALL_LESS(HeyValue *,HeyValue *), CALL_LESS_EQUAL(HeyValue *,HeyValue *), CALL_GREATER(HeyValue *,HeyValue *), CALL_GREATER_EQUAL(HeyValue *,HeyValue *), CALL_MIXED_LESS(HeyValue *,HeyValue *), CALL_MIXED_GREATER(HeyValue *,HeyValue *);
static int failed;
static unsigned recoveries;
static void expect(int ok,const char *s) { if(!ok){fprintf(stderr,"Float: %s\n",s);failed=1;} }
static HeyValue *number(const char *s) { HeyValue v=hey_nil();expect(hey_bigint_parse_decimal(s,strlen(s),&v),"integer oracle invalid");return hey_llvm_box_value(v); }
static void result(HeyValue *v,double expected) {
 expect(v&&v->kind==HEY_FLOAT&&isfinite(v->as.float_value),"result not finite Float");
 expect(v&&v->kind==HEY_FLOAT&&memcmp(&v->as.float_value,&expected,sizeof expected)==0,"Float bit pattern differs");
 hey_llvm_release_value_ptr(v);
}
static void fault(HeyValue *v,HeyValue *other,int which,const char *kind) {
 HeyFrameCleanup *before=hey_thread_errors.frames;
 size_t string_refs=v&&v->kind==HEY_STRING&&hey_str_class(&v->as.str)==HEY_STR_OWNED?hey_sds_refs(hey_str_data(&v->as.str)):0;
 unsigned long long live=int_backings_created-int_backings_retired;
 HeyRuntimeRecovery recovery;volatile int continued=0;
 hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
 if(HEY_RUNTIME_RECOVERY_MARK(&recovery)==0){
  HeyValue *r=which==0?CALL_CHECKED(v):which==1?CALL_OWNED_CHECKED(v):which==2?CALL_CONVERT(v):which==3?CALL_MULTIPLY(v,other):which==4?CALL_DIVIDE(v,other):CALL_MODULO(v,other);
  hey_llvm_release_value_ptr(r);continued=1;
 }
 hey_runtime_recovery_pop(&recovery,continued?0:1);
 expect(!continued&&hey_thread_errors.count==1,"fault continued or emitted repeated diagnostics");
 expect(strstr(hey_runtime_last_error_message(),kind)!=NULL,"wrong failure category");
 expect(hey_thread_errors.frames==before,"frame survived unwind");
 if(string_refs)expect(hey_sds_refs(hey_str_data(&v->as.str))==string_refs,"failure changed borrowed String reference credit");
 expect(int_backings_created-int_backings_retired==live,"failure leaked BigInt payload");
 hey_runtime_error_silence_pop();hey_runtime_clear_error();recoveries++;
}
int main(void) {
 hey_runtime_init();
 const double numbers[]={0.0,-0.0,0.5,-0.5,1.5,2.0,DBL_TRUE_MIN,DBL_MIN,DBL_MAX,-DBL_MAX};
 HeyValue *values[sizeof numbers/sizeof numbers[0]];
 for(size_t i=0;i<sizeof values/sizeof values[0];i++)values[i]=hey_llvm_box_value(hey_float(numbers[i]));
 HeyValue *small=number("7"),*big=number("9223372036854775809"),*exact=hey_llvm_box_value(hey_float(9223372036854775808.0));
 char digits[402];memset(digits,'9',400);digits[400]=0;HeyValue *huge=number(digits);
 HeyValue *goodtext=hey_llvm_box_value(hey_string("12.5"));
 const char embedded[]={'1','2',0,'3'};
 HeyValue *bad[]={hey_llvm_box_value(hey_bool(1)),hey_llvm_box_value(hey_string("7")),hey_llvm_box_value(hey_nil())};
 HeyValue *badtext[]={hey_llvm_box_value(hey_string("12abc")),hey_llvm_box_value(hey_string("Inf")),hey_llvm_box_value(hey_string("NaN")),hey_llvm_box_value(hey_string("1e9999")),hey_llvm_box_value(hey_string_from_range(embedded,sizeof embedded)),hey_llvm_box_value(hey_string("123456789012345678901234567890123456789012345678901234567890bad"))};
 unsigned long long live=int_backings_created-int_backings_retired;
 for(int round=0;round<60;round++) {
  for(size_t i=0;i<sizeof values/sizeof values[0];i++) {
   result(CALL_IDENTITY(values[i]),numbers[i]);result(CALL_FORWARD(values[i],bad[0]),numbers[i]);
   result(CALL_ALIAS(values[i]),numbers[i]);result(CALL_CHECKED(values[i]),numbers[i]);result(CALL_OWNED_CHECKED(values[i]),numbers[i]);result(CALL_CHOOSE(values[i],1),numbers[i]);result(CALL_NEGATE(values[i]),-numbers[i]);
   for(size_t j=0;j<sizeof values/sizeof values[0];j++) {
    double a=numbers[i],b=numbers[j];
    expect(CALL_EQUAL(values[i],values[j])==(a==b),"equal differs");expect(CALL_NOT_EQUAL(values[i],values[j])==(a!=b),"not equal differs");expect(CALL_LESS(values[i],values[j])==(a<b),"less differs");expect(CALL_LESS_EQUAL(values[i],values[j])==(a<=b),"less equal differs");expect(CALL_GREATER(values[i],values[j])==(a>b),"greater differs");expect(CALL_GREATER_EQUAL(values[i],values[j])==(a>=b),"greater equal differs");
   }
  }
  result(CALL_ADD(values[4],values[5]),3.5);result(CALL_SUBTRACT(values[4],values[5]),-0.5);result(CALL_MULTIPLY(values[4],values[5]),3.0);result(CALL_DIVIDE(values[4],values[5]),0.75);fault(values[5],values[4],5,"arithmetic:");
  result(CALL_LOOP(values[0],values[5]),2.0);result(CALL_CHOOSE(bad[0],0),0.25);
  result(CALL_CHECKED(small),7.0);result(CALL_OWNED_CHECKED(big),9223372036854775808.0);result(CALL_CONVERT(big),9223372036854775808.0);result(CALL_CONVERT(goodtext),12.5);
  expect(!CALL_MIXED_LESS(big,exact)&&CALL_MIXED_GREATER(big,exact),"BigInt comparison rounded before comparing");
  for(size_t i=0;i<sizeof bad/sizeof bad[0];i++){fault(bad[i],NULL,0,"return type mismatch");fault(bad[i],NULL,1,"return type mismatch");}
  for(size_t i=0;i<sizeof badtext/sizeof badtext[0];i++)fault(badtext[i],NULL,2,"conversion:");
  fault(huge,NULL,0,"Int is too large to convert to Float");fault(huge,NULL,1,"Int is too large to convert to Float");fault(huge,NULL,2,"Int is too large to convert to Float");fault(values[8],values[5],3,"arithmetic:");fault(values[4],values[0],4,"arithmetic:");
  expect(int_backings_created-int_backings_retired==live,"iteration leaked BigInt payload");
 }
 HeyValue forged=hey_nil();forged.kind=HEY_FLOAT;forged.as.float_value=INFINITY;fault(&forged,NULL,0,"arithmetic:");forged.as.float_value=NAN;fault(&forged,NULL,1,"arithmetic:");
 HeyValue malformed=hey_nil();malformed.kind=HEY_BIGINT;malformed.as.bigint_value=NULL;fault(&malformed,NULL,0,"return type mismatch");
 for(size_t i=0;i<sizeof values/sizeof values[0];i++)hey_llvm_release_value_ptr(values[i]);
 for(size_t i=0;i<sizeof bad/sizeof bad[0];i++)hey_llvm_release_value_ptr(bad[i]);
 for(size_t i=0;i<sizeof badtext/sizeof badtext[0];i++)hey_llvm_release_value_ptr(badtext[i]);
 hey_llvm_release_value_ptr(small);hey_llvm_release_value_ptr(big);hey_llvm_release_value_ptr(exact);hey_llvm_release_value_ptr(huge);hey_llvm_release_value_ptr(goodtext);
 hey_runtime_shutdown();expect(int_backings_created==int_backings_retired,"BigInt census differs");
 printf("Float %s recoveries=%u backings=%llu retired=%llu live=%llu\n",failed?"FAIL":"PASS",recoveries,int_backings_created,int_backings_retired,int_backings_created-int_backings_retired);return failed?91:0;
}
