#include "short_circuit_runtime.c"
#include "short_circuit_symbols.h"
/* The fixture writes no types, so every parameter is a borrowed boxed Value and every result an owned boxed Value.
 * T() reads a result by the language truth rule (nil and false are false) and releases it. */
extern HeyValue *CALL_AND(HeyValue *, HeyValue *), *CALL_OR(HeyValue *, HeyValue *);
extern HeyValue *CALL_NESTED(HeyValue *, HeyValue *, HeyValue *), *CALL_LOOP(HeyValue *);
extern HeyValue *CALL_EFFECT_AND(HeyValue *, HeyValue *), *CALL_EFFECT_OR(HeyValue *, HeyValue *);
extern HeyValue *CALL_SKIP_AND(void), *CALL_SKIP_OR(void), *CALL_FAIL_AND(void), *CALL_FAIL_OR(void), *CALL_REPEAT(void);
extern HeyValue *CALL_OWNED(HeyValue *), *CALL_GUARDED(HeyValue *), *CALL_NESTED_GUARD(HeyValue *);
static int64_t T(HeyValue *result) {
  if (!result) abort();
  int64_t truth = !(result->kind == HEY_NIL || (result->kind == HEY_BOOL && !result->as.bool_value));
  hey_llvm_release_value_ptr(result);
  return truth;
}
static int failed;
static void expect(int ok, const char *label) { if (!ok) { fprintf(stderr,"short: %s\n",label); failed=1; } }
static void fault(int is_or) {
  HeyFrameCleanup *before=hey_thread_errors.frames;
  unsigned long long live=short_backings_created-short_backings_retired;
  HeyRuntimeRecovery recovery; volatile int continued=0;
  hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery)==0) { if(is_or)(void)CALL_FAIL_OR();else(void)CALL_FAIL_AND();continued=1; }
  hey_runtime_recovery_pop(&recovery,continued?0:1);
  expect(!continued&&hey_thread_errors.count==1,"first singular error");
  expect(strstr(hey_runtime_last_error_message(),"arithmetic: / by zero")!=NULL,"first error diagnostic");
  expect(hey_thread_errors.frames==before,"frame restoration");
  expect(short_backings_created-short_backings_retired==live,"fault backing leak");
  hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
int main(void) {
  hey_runtime_init();HeyValue big=hey_nil();
  expect(hey_bigint_parse_decimal("9223372036854775808",19,&big),"BigInt setup");
  HeyValue values[]={hey_nil(),hey_bool(0),hey_bool(1),hey_int(0),big,hey_float(0.0),hey_string(""),hey_string("long borrowed String original with independent owner"),hey_string_from_range("a\0b",3),hey_secret_new_builtin(hey_string("secret"))};
  expect(T(CALL_GUARDED(&values[1]))==1&&T(CALL_GUARDED(&values[2]))==1,"guarded RHS");
  expect(T(CALL_NESTED_GUARD(&values[1]))==1,"nested guarded RHS");
  expect(T(CALL_EFFECT_AND(&values[1],&values[2]))==0&&T(CALL_EFFECT_OR(&values[2],&values[1]))==1,"skip effect");
  expect(T(CALL_EFFECT_AND(&values[2],&values[2]))==1&&T(CALL_EFFECT_OR(&values[1],&values[1]))==0,"run effect once");
  expect(T(CALL_SKIP_AND())==0&&T(CALL_SKIP_OR())==1,"skip failing RHS");
  fault(0);fault(1);
  for(unsigned round=0;round<20;round++) {
    expect(T(CALL_REPEAT())==1,"repeated loop-header SSA merge");
    for(size_t i=0;i<sizeof values/sizeof values[0];i++) {
      expect(T(CALL_LOOP(&values[i]))==(i>1),"loop merge polarity");
      for(size_t j=0;j<sizeof values/sizeof values[0];j++) {
        expect(T(CALL_AND(&values[i],&values[j]))==((i>1)&&(j>1)),"AND Bool result");
        expect(T(CALL_OR(&values[i],&values[j]))==((i>1)||(j>1)),"OR Bool result");
        expect(T(CALL_NESTED(&values[i],&values[j],&values[1]))==((i>1)&&(j>1)),"nested merge");
        HeyValue borrowed=hey_compiler_node_borrow_handle_create(hey_nil(),&values[j]);
        expect(T(CALL_OR(&values[1],&borrowed))==(j>1),"borrowed RHS");
        expect(hey_compiler_node_borrow_handle_value(&borrowed)==&values[j],"borrow survives");hey_value_release(borrowed);
      }
    }
    size_t refs=hey_sds_refs(hey_str_data(&values[7].as.str));
    expect(T(CALL_OWNED(&values[7]))==1,"owned condition and nested skip");
    expect(hey_sds_refs(hey_str_data(&values[7].as.str))==refs,"borrowed String owner changed");
    expect(hey_thread_errors.count==0,"unexpected Secret/truthiness error");
  }
  for(size_t i=0;i<sizeof values/sizeof values[0];i++)hey_value_release(values[i]);
  hey_runtime_shutdown();expect(short_backings_created==short_backings_retired,"backing imbalance");
  printf("short %s backings=%llu retired=%llu live=%llu\n",failed?"FAIL":"PASS",short_backings_created,short_backings_retired,short_backings_created-short_backings_retired);return failed?91:0;
}
