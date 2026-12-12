#include "short_circuit_runtime.c"
#include "short_circuit_symbols.h"
/* The fixture writes no types, so every parameter is a borrowed boxed Value and every result an owned boxed Value.
 * T() reads a result by the language truth rule (nil and false are false) and releases it. */
extern JytValue *CALL_AND(JytValue *, JytValue *), *CALL_OR(JytValue *, JytValue *);
extern JytValue *CALL_NESTED(JytValue *, JytValue *, JytValue *), *CALL_LOOP(JytValue *);
extern JytValue *CALL_EFFECT_AND(JytValue *, JytValue *), *CALL_EFFECT_OR(JytValue *, JytValue *);
extern JytValue *CALL_SKIP_AND(void), *CALL_SKIP_OR(void), *CALL_FAIL_AND(void), *CALL_FAIL_OR(void), *CALL_REPEAT(void);
extern JytValue *CALL_OWNED(JytValue *), *CALL_GUARDED(JytValue *), *CALL_NESTED_GUARD(JytValue *);
static int64_t T(JytValue *result) {
  if (!result) abort();
  int64_t truth = !(result->kind == JYT_NIL || (result->kind == JYT_BOOL && !result->as.bool_value));
  jyt_llvm_release_value_ptr(result);
  return truth;
}
static int failed;
static void expect(int ok, const char *label) { if (!ok) { fprintf(stderr,"short: %s\n",label); failed=1; } }
static void fault(int is_or) {
  JytFrameCleanup *before=jyt_thread_errors.frames;
  unsigned long long live=short_backings_created-short_backings_retired;
  JytRuntimeRecovery recovery; volatile int continued=0;
  jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery)==0) { if(is_or)(void)CALL_FAIL_OR();else(void)CALL_FAIL_AND();continued=1; }
  jyt_runtime_recovery_pop(&recovery,continued?0:1);
  expect(!continued&&jyt_thread_errors.count==1,"first singular error");
  expect(strstr(jyt_runtime_last_error_message(),"arithmetic: / by zero")!=NULL,"first error diagnostic");
  expect(jyt_thread_errors.frames==before,"frame restoration");
  expect(short_backings_created-short_backings_retired==live,"fault backing leak");
  jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
}
int main(void) {
  jyt_runtime_init();JytValue big=jyt_nil();
  expect(jyt_bigint_parse_decimal("9223372036854775808",19,&big),"BigInt setup");
  JytValue values[]={jyt_nil(),jyt_bool(0),jyt_bool(1),jyt_int(0),big,jyt_float(0.0),jyt_string(""),jyt_string("long borrowed String original with independent owner"),jyt_string_from_range("a\0b",3),jyt_secret_new_builtin(jyt_string("secret"))};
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
        JytValue borrowed=hey_compiler_node_borrow_handle_create(jyt_nil(),&values[j]);
        expect(T(CALL_OR(&values[1],&borrowed))==(j>1),"borrowed RHS");
        expect(hey_compiler_node_borrow_handle_value(&borrowed)==&values[j],"borrow survives");jyt_value_release(borrowed);
      }
    }
    size_t refs=jyt_sds_refs(jyt_str_data(&values[7].as.str));
    expect(T(CALL_OWNED(&values[7]))==1,"owned condition and nested skip");
    expect(jyt_sds_refs(jyt_str_data(&values[7].as.str))==refs,"borrowed String owner changed");
    expect(jyt_thread_errors.count==0,"unexpected Secret/truthiness error");
  }
  for(size_t i=0;i<sizeof values/sizeof values[0];i++)jyt_value_release(values[i]);
  jyt_runtime_shutdown();expect(short_backings_created==short_backings_retired,"backing imbalance");
  printf("short %s backings=%llu retired=%llu live=%llu\n",failed?"FAIL":"PASS",short_backings_created,short_backings_retired,short_backings_created-short_backings_retired);return failed?91:0;
}
