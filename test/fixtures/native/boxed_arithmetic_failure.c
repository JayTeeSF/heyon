#include "../../../runtime/jyt_runtime_bundle.c"
#ifdef JYT_RUNTIME_NO_OPENSSL
#error "The arithmetic cohort requires the configured host OpenSSL headers"
#endif

static int failures;
static size_t credits(JytValue *box) {
  if (box->kind == JYT_STRING) return jyt_sds_refs(jyt_str_data(&box->as.str));
  if (box->kind == JYT_BIGINT) return atomic_load(&box->as.bigint_value->refs);
  if (box->kind == JYT_ARRAY) return box->as.array_value->refs;
  return 0;
}
static JytValue big(void) {
  uint64_t limbs[] = {0,1};
  return jyt_big_make(limbs, 2, 0);
}
static void normal(JytValue *text, JytValue *wide) {
  JytValue *left = jyt_llvm_int_value(21), *right = jyt_llvm_int_value(2);
  JytValue *(*operations[])(JytValue *, JytValue *) = {
    jyt_llvm_add_value,jyt_llvm_sub_value,jyt_llvm_mul_value,jyt_llvm_div_value,jyt_llvm_mod_value};
  const long expected[] = {23,19,42,10,1};
  for (size_t i=0;i<5;i++) {
    JytValue *result=operations[i](left,right);
    failures += !result || result->kind!=JYT_INT || result->as.int_value!=expected[i];
    jyt_llvm_release_value_ptr(result);
  }
  size_t before=credits(text);
  JytValue *repeated=jyt_llvm_mul_value(text,right);
  size_t n=jyt_string_value_length(text);
  failures += repeated->kind!=JYT_STRING || jyt_string_value_length(repeated)!=2*n ||
    memcmp(jyt_string_value_data(repeated),jyt_string_value_data(text),n) ||
    memcmp(jyt_string_value_data(repeated)+n,jyt_string_value_data(text),n) || credits(text)!=before;
  jyt_llvm_release_value_ptr(repeated);
  JytValue joined=jyt_add(jyt_value_clone(*text),jyt_value_clone(*text));
  failures += joined.kind!=JYT_STRING || jyt_string_value_length(&joined)!=2*n || credits(text)!=before;
  jyt_value_release(joined);
  JytValue *product=jyt_llvm_mul_value(wide,right);
  failures += product->kind!=JYT_BIGINT || product->as.bigint_value->size!=2 ||
    product->as.bigint_value->limbs[0]!=0 || product->as.bigint_value->limbs[1]!=2 || credits(wide)!=1;
  jyt_llvm_release_value_ptr(product);jyt_llvm_release_value_ptr(left);jyt_llvm_release_value_ptr(right);
  printf("normal-cells=%s\n",failures?"FAIL":"PASS");
}
static void failure(const char *name, JytValue *left, JytValue *right,
                    JytValue *(*borrowed)(JytValue *, JytValue *),
                    JytValue (*consuming)(JytValue, JytValue)) {
  size_t l = credits(left), r = credits(right);
  JytValue a = jyt_nil(), b = jyt_nil();
  if (consuming) { a = jyt_value_clone(*left); b = jyt_value_clone(*right); }
  JytFrameCleanup *before = jyt_thread_errors.frames;
  volatile int returned = 0;
  JytRuntimeRecovery recovery;
  jyt_runtime_error_silence_push(); jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) == 0) {
    if (borrowed) {
      JytValue *result = borrowed(left, right); jyt_llvm_release_value_ptr(result);
    } else { JytValue result = consuming(a,b); jyt_value_release(result); }
    returned = 1;
  }
  jyt_runtime_recovery_pop(&recovery, returned ? 0 : 1);
  int ok = !returned && l == credits(left) && r == credits(right) &&
    jyt_runtime_last_failure_kind() == JYT_FAILURE_ARITHMETIC &&
    jyt_thread_errors.count == 1 && jyt_thread_errors.frames == before;
  printf("%s=%s credits=%zu/%zu->%zu/%zu reason=%d count=%d\n", name, ok?"PASS":"FAIL",l,r,credits(left),credits(right),jyt_runtime_last_failure_kind(),jyt_thread_errors.count);
  failures += !ok;
  jyt_runtime_error_silence_pop(); jyt_runtime_clear_error();
}
int main(void) {
  jyt_runtime_init();
  JytValue *text = jyt_llvm_box_value(jyt_string("long borrowed String owner"));
  JytValue *floating = jyt_llvm_box_value(jyt_float(1.5));
  JytValue *zero = jyt_llvm_int_value(0);
  JytValue *wide = jyt_llvm_box_value(big());
  JytValue *array = jyt_llvm_box_value(jyt_json_empty_array());
  JytValue *nil = jyt_llvm_nil_value();
  normal(text,wide);
  failure("borrow-multiply",text,floating,jyt_llvm_mul_value,NULL);
  failure("borrow-subtract",text,floating,jyt_llvm_sub_value,NULL);
  failure("borrow-divide",text,floating,jyt_llvm_div_value,NULL);
  failure("borrow-modulo",text,floating,jyt_llvm_mod_value,NULL);
  failure("borrow-add",nil,array,jyt_llvm_add_value,NULL);
  failure("alias-multiply",text,text,jyt_llvm_mul_value,NULL);
  failure("big-divide-zero",wide,zero,jyt_llvm_div_value,NULL);
  failure("big-modulo-zero",wide,zero,jyt_llvm_mod_value,NULL);
  failure("consume-multiply",text,floating,NULL,jyt_mul);
  failure("consume-subtract",text,floating,NULL,jyt_sub);
  failure("consume-divide",text,floating,NULL,jyt_div_op);
  failure("consume-modulo",text,floating,NULL,jyt_mod);
  failure("consume-add",nil,array,NULL,jyt_add);
  failure("consume-big-divide",wide,zero,NULL,jyt_int_div_any);
  failure("consume-big-modulo",wide,zero,NULL,jyt_int_mod_any);
  /* Deliberately malformed C ingress: cloning the second Float must refuse
   * nonfinite data after the first long String clone has succeeded. */
  JytValue invalid = jyt_nil(); invalid.kind=JYT_FLOAT; invalid.as.float_value=NAN;
  JytValue *poison=jyt_llvm_box_value(invalid);
  failure("second-clone",text,poison,jyt_llvm_mul_value,NULL);
  jyt_llvm_release_value_ptr(poison);
  /* Count-and-return is a separate native probe contract: keep the existing
   * logical Nil answer and one reason, without abandoning a recovery frame. */
  size_t before = credits(text);
  JytFrameCleanup *frame_before = jyt_thread_errors.frames;
  jyt_runtime_error_silence_push(); hey_runtime_set_count_errors(1);
  JytValue *answer = jyt_llvm_mul_value(text,floating);
  int counted = answer && answer->kind==JYT_NIL && credits(text)==before &&
    jyt_thread_errors.frames==frame_before && jyt_thread_errors.count==1 &&
    jyt_runtime_last_failure_kind()==JYT_FAILURE_ARITHMETIC;
  failures += !counted;
  printf("count-return=%s\n",counted?"PASS":"FAIL");
  jyt_llvm_release_value_ptr(answer);
  hey_runtime_set_count_errors(0); jyt_runtime_error_silence_pop(); jyt_runtime_clear_error();
  jyt_llvm_release_value_ptr(text); jyt_llvm_release_value_ptr(floating);
  jyt_llvm_release_value_ptr(zero); jyt_llvm_release_value_ptr(wide);
  jyt_llvm_release_value_ptr(array); jyt_llvm_release_value_ptr(nil);
  jyt_runtime_shutdown();
  return failures ? 91 : 0;
}
