#include <float.h>
#include "float_contracts_runtime.c"
#include "float_contracts_symbols.h"
extern JytValue *CALL_IDENTITY(JytValue *), *CALL_FORWARD(JytValue *, JytValue *);
extern JytValue *CALL_ADD(JytValue *,JytValue *), *CALL_SUBTRACT(JytValue *,JytValue *), *CALL_MULTIPLY(JytValue *,JytValue *), *CALL_DIVIDE(JytValue *,JytValue *), *CALL_MODULO(JytValue *,JytValue *);
extern JytValue *CALL_NEGATE(JytValue *), *CALL_LOOP(JytValue *,JytValue *), *CALL_ALIAS(JytValue *);
extern JytValue *CALL_CHECKED(JytValue *), *CALL_OWNED_CHECKED(JytValue *), *CALL_CHOOSE(JytValue *,long), *CALL_CONVERT(JytValue *);
extern long CALL_EQUAL(JytValue *,JytValue *), CALL_NOT_EQUAL(JytValue *,JytValue *), CALL_LESS(JytValue *,JytValue *), CALL_LESS_EQUAL(JytValue *,JytValue *), CALL_GREATER(JytValue *,JytValue *), CALL_GREATER_EQUAL(JytValue *,JytValue *), CALL_MIXED_LESS(JytValue *,JytValue *), CALL_MIXED_GREATER(JytValue *,JytValue *);
static int failed;
static unsigned recoveries;
static void expect(int ok,const char *s) { if(!ok){fprintf(stderr,"Float: %s\n",s);failed=1;} }
static JytValue *number(const char *s) { JytValue v=jyt_nil();expect(jyt_bigint_parse_decimal(s,strlen(s),&v),"integer oracle invalid");return jyt_llvm_box_value(v); }
static void result(JytValue *v,double expected) {
 expect(v&&v->kind==JYT_FLOAT&&isfinite(v->as.float_value),"result not finite Float");
 expect(v&&v->kind==JYT_FLOAT&&memcmp(&v->as.float_value,&expected,sizeof expected)==0,"Float bit pattern differs");
 jyt_llvm_release_value_ptr(v);
}
static void fault(JytValue *v,JytValue *other,int which,const char *kind) {
 JytFrameCleanup *before=jyt_thread_errors.frames;
 size_t string_refs=v&&v->kind==JYT_STRING&&jyt_str_class(&v->as.str)==JYT_STR_OWNED?jyt_sds_refs(jyt_str_data(&v->as.str)):0;
 unsigned long long live=int_backings_created-int_backings_retired;
 JytRuntimeRecovery recovery;volatile int continued=0;
 jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
 if(JYT_RUNTIME_RECOVERY_MARK(&recovery)==0){
  JytValue *r=which==0?CALL_CHECKED(v):which==1?CALL_OWNED_CHECKED(v):which==2?CALL_CONVERT(v):which==3?CALL_MULTIPLY(v,other):which==4?CALL_DIVIDE(v,other):CALL_MODULO(v,other);
  jyt_llvm_release_value_ptr(r);continued=1;
 }
 jyt_runtime_recovery_pop(&recovery,continued?0:1);
 expect(!continued&&jyt_thread_errors.count==1,"fault continued or emitted repeated diagnostics");
 expect(strstr(jyt_runtime_last_error_message(),kind)!=NULL,"wrong failure category");
 expect(jyt_thread_errors.frames==before,"frame survived unwind");
 if(string_refs)expect(jyt_sds_refs(jyt_str_data(&v->as.str))==string_refs,"failure changed borrowed String reference credit");
 expect(int_backings_created-int_backings_retired==live,"failure leaked BigInt payload");
 jyt_runtime_error_silence_pop();jyt_runtime_clear_error();recoveries++;
}
int main(void) {
 jyt_runtime_init();
 const double numbers[]={0.0,-0.0,0.5,-0.5,1.5,2.0,DBL_TRUE_MIN,DBL_MIN,DBL_MAX,-DBL_MAX};
 JytValue *values[sizeof numbers/sizeof numbers[0]];
 for(size_t i=0;i<sizeof values/sizeof values[0];i++)values[i]=jyt_llvm_box_value(jyt_float(numbers[i]));
 JytValue *small=number("7"),*big=number("9223372036854775809"),*exact=jyt_llvm_box_value(jyt_float(9223372036854775808.0));
 char digits[402];memset(digits,'9',400);digits[400]=0;JytValue *huge=number(digits);
 JytValue *goodtext=jyt_llvm_box_value(jyt_string("12.5"));
 const char embedded[]={'1','2',0,'3'};
 JytValue *bad[]={jyt_llvm_box_value(jyt_bool(1)),jyt_llvm_box_value(jyt_string("7")),jyt_llvm_box_value(jyt_nil())};
 JytValue *badtext[]={jyt_llvm_box_value(jyt_string("12abc")),jyt_llvm_box_value(jyt_string("Inf")),jyt_llvm_box_value(jyt_string("NaN")),jyt_llvm_box_value(jyt_string("1e9999")),jyt_llvm_box_value(jyt_string_from_range(embedded,sizeof embedded)),jyt_llvm_box_value(jyt_string("123456789012345678901234567890123456789012345678901234567890bad"))};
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
 JytValue forged=jyt_nil();forged.kind=JYT_FLOAT;forged.as.float_value=INFINITY;fault(&forged,NULL,0,"arithmetic:");forged.as.float_value=NAN;fault(&forged,NULL,1,"arithmetic:");
 JytValue malformed=jyt_nil();malformed.kind=JYT_BIGINT;malformed.as.bigint_value=NULL;fault(&malformed,NULL,0,"return type mismatch");
 for(size_t i=0;i<sizeof values/sizeof values[0];i++)jyt_llvm_release_value_ptr(values[i]);
 for(size_t i=0;i<sizeof bad/sizeof bad[0];i++)jyt_llvm_release_value_ptr(bad[i]);
 for(size_t i=0;i<sizeof badtext/sizeof badtext[0];i++)jyt_llvm_release_value_ptr(badtext[i]);
 jyt_llvm_release_value_ptr(small);jyt_llvm_release_value_ptr(big);jyt_llvm_release_value_ptr(exact);jyt_llvm_release_value_ptr(huge);jyt_llvm_release_value_ptr(goodtext);
 jyt_runtime_shutdown();expect(int_backings_created==int_backings_retired,"BigInt census differs");
 printf("Float %s recoveries=%u backings=%llu retired=%llu live=%llu\n",failed?"FAIL":"PASS",recoveries,int_backings_created,int_backings_retired,int_backings_created-int_backings_retired);return failed?91:0;
}
