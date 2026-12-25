#include "unbounded_int_runtime.c"
#include "unbounded_int_symbols.h"
extern HeyValue *CALL_IDENTITY(HeyValue *);
extern HeyValue *CALL_FORWARD(HeyValue *, HeyValue *);
extern HeyValue *CALL_ADD(HeyValue *, HeyValue *);
extern HeyValue *CALL_SUBTRACT(HeyValue *, HeyValue *);
extern HeyValue *CALL_MULTIPLY(HeyValue *, HeyValue *);
extern HeyValue *CALL_NEGATE(HeyValue *);
extern HeyValue *CALL_LOOP(HeyValue *, HeyValue *);
extern HeyValue *CALL_ALIAS(HeyValue *);
extern HeyValue *CALL_CHECKED(HeyValue *);
extern HeyValue *CALL_OWNED_CHECKED(HeyValue *);
extern HeyValue *CALL_CHOOSE(HeyValue *, long);
extern HeyValue *CALL_FAULT(HeyValue *, HeyValue *);
extern long CALL_EQUAL(HeyValue *, HeyValue *);
extern long CALL_NOT_EQUAL(HeyValue *, HeyValue *);
extern long CALL_LESS(HeyValue *, HeyValue *);
extern long CALL_LESS_EQUAL(HeyValue *, HeyValue *);
extern long CALL_GREATER(HeyValue *, HeyValue *);
extern long CALL_GREATER_EQUAL(HeyValue *, HeyValue *);
static int failed;
static void expect(int ok, const char *message) {
  if (!ok) { fprintf(stderr, "unbounded Int: %s\n", message); failed = 1; }
}
static HeyValue *number(const char *digits) {
  HeyValue value = hey_nil();
  expect(hey_bigint_parse_decimal(digits, strlen(digits), &value), "oracle decimal rejected");
  return hey_llvm_box_value(value);
}
static void result(HeyValue *actual, const char *digits) {
  HeyValue *expected = number(digits);
  expect(actual && hey_int_is_canonical(*actual), "result not canonical Int");
  expect(actual && actual->kind == expected->kind && hey_int_compare_any(*actual, *expected) == 0, "integer value or canonical form differs");
  hey_llvm_release_value_ptr(actual); hey_llvm_release_value_ptr(expected);
}
static void fault(HeyValue *value, HeyValue *zero, int which) {
  HeyFrameCleanup *before = hey_thread_errors.frames;
  unsigned long long live = int_backings_created - int_backings_retired;
  HeyRuntimeRecovery recovery;
  volatile int continued = 0;
  hey_runtime_error_silence_push(); hey_runtime_recovery_push(&recovery);
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery) == 0) {
    HeyValue *out = which == 0 ? CALL_CHECKED(value) : which == 1 ? CALL_OWNED_CHECKED(value) : CALL_FAULT(value, zero);
    hey_llvm_release_value_ptr(out); continued = 1;
  }
  hey_runtime_recovery_pop(&recovery, continued ? 0 : 1);
  expect(!continued && hey_thread_errors.count == 1, "fault continued or duplicated diagnostic");
  expect(strstr(hey_runtime_last_error_message(), which == 2 ? "zero" : "return type mismatch") != NULL, "wrong fault diagnostic");
  expect(hey_thread_errors.frames == before, "frame survived unwind");
  expect(int_backings_created - int_backings_retired == live, "fault leaked BigInt payload");
  hey_runtime_error_silence_pop(); hey_runtime_clear_error();
}
int main(void) {
  hey_runtime_init();
  HeyValue *maximum=number("9223372036854775807"), *minimum=number("-9223372036854775808");
  HeyValue *big=number("9223372036854775808"), *negative=number("-9223372036854775809");
  HeyValue *one=number("1"), *two=number("2"), *zero=number("0");
  HeyValue *limit=number("9223372036854775811");
  HeyValue *huge=number("12345678901234567890123456789012345678901234567890");
  HeyValue *bad[]={hey_llvm_box_value(hey_bool(1)),hey_llvm_box_value(hey_float(7.0)),hey_llvm_box_value(hey_string("7")),hey_llvm_box_value(hey_nil())};
  HeyValue *valid[]={maximum,minimum,big,negative,one,two,zero,limit,huge};
  const char *digits[]={"9223372036854775807","-9223372036854775808","9223372036854775808","-9223372036854775809","1","2","0","9223372036854775811","12345678901234567890123456789012345678901234567890"};
  unsigned long long live=int_backings_created-int_backings_retired;
  for (int iteration=0;iteration<100;++iteration) {
    for (size_t i=0;i<sizeof valid/sizeof valid[0];++i) {
      unsigned refs=valid[i]->kind==HEY_BIGINT ? atomic_load(&valid[i]->as.bigint_value->refs) : 0;
      result(CALL_IDENTITY(valid[i]),digits[i]); result(CALL_ALIAS(valid[i]),digits[i]);
      result(CALL_FORWARD(valid[i],bad[0]),digits[i]);
      result(CALL_CHECKED(valid[i]),digits[i]); result(CALL_OWNED_CHECKED(valid[i]),digits[i]);
      result(CALL_CHOOSE(valid[i],1),digits[i]);
      expect(valid[i]->kind!=HEY_BIGINT || atomic_load(&valid[i]->as.bigint_value->refs)==refs,"borrowed BigInt reference changed");
    }
    result(CALL_ADD(maximum,one),"9223372036854775808");
    result(CALL_SUBTRACT(minimum,one),"-9223372036854775809");
    result(CALL_MULTIPLY(maximum,two),"18446744073709551614");
    result(CALL_SUBTRACT(big,one),"9223372036854775807");
    result(CALL_ADD(negative,one),"-9223372036854775808");
    result(CALL_MULTIPLY(huge,zero),"0");
    result(CALL_NEGATE(minimum),"9223372036854775808");
    result(CALL_NEGATE(big),"-9223372036854775808");
    result(CALL_LOOP(maximum,limit),"9223372036854775811");
    result(CALL_CHOOSE(bad[0],0),"12345678901234567890123456789012345678901234567890");
    for (size_t a=0;a<sizeof valid/sizeof valid[0];++a) for (size_t b=0;b<sizeof valid/sizeof valid[0];++b) {
      int compare=hey_int_compare_any(*valid[a],*valid[b]);
      expect(CALL_EQUAL(valid[a],valid[b])==(compare==0),"equal differs");
      expect(CALL_NOT_EQUAL(valid[a],valid[b])==(compare!=0),"not equal differs");
      expect(CALL_LESS(valid[a],valid[b])==(compare<0),"less differs");
      expect(CALL_LESS_EQUAL(valid[a],valid[b])==(compare<=0),"less equal differs");
      expect(CALL_GREATER(valid[a],valid[b])==(compare>0),"greater differs");
      expect(CALL_GREATER_EQUAL(valid[a],valid[b])==(compare>=0),"greater equal differs");
    }
    for (size_t b=0;b<sizeof bad/sizeof bad[0];++b) { fault(bad[b],zero,0); fault(bad[b],zero,1); }
    fault(huge,zero,2);
    expect(int_backings_created-int_backings_retired==live,"iteration leaked BigInt payload");
  }
  /* Invalid tagged payload must fail the canonical check, without dereference. */
  HeyValue malformed=hey_nil(); malformed.kind=HEY_BIGINT; malformed.as.bigint_value=NULL;
  fault(&malformed,zero,0); fault(&malformed,zero,1);
  for (size_t i=0;i<sizeof valid/sizeof valid[0];++i) hey_llvm_release_value_ptr(valid[i]);
  for (size_t i=0;i<sizeof bad/sizeof bad[0];++i) hey_llvm_release_value_ptr(bad[i]);
  hey_runtime_shutdown();
  expect(int_backings_created>0 && int_backings_created==int_backings_retired,"BigInt census disagrees");
  printf("unbounded Int %s backings=%llu retired=%llu live=%llu\n",failed?"FAIL":"PASS",int_backings_created,int_backings_retired,int_backings_created-int_backings_retired);
  return failed?91:0;
}
